// A paired PC that breaks the rules of a transfer, or runs an older beam, against a real node over the public DHT.
//
//   beam-rogue-test

#include <uv.h>

#include <hyperdht/hyperdht.h>

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <thread>

#include "node.h"
#include "wire.h"

using namespace beam;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

namespace {

int failures = 0;

bool check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok    " : "FAILED", what.c_str());
    std::fflush(stdout);
    if (!ok) ++failures;
    return ok;
}

enum : uint8_t { Offer = 1, Accept, Have, Refuse, Begin, Data, End, Stored, Cancel, Full = 11, Verify, Checking, Sum };
constexpr uint64_t kTime = 133'000'000'000'000'000;

Bytes offer(uint8_t type, const std::string& name, uint64_t size) { return Writer(type).u8(1).u64(size).u64(kTime).text(name).data(); }
Bytes plan(uint8_t last, uint64_t total, const std::vector<std::pair<std::string, uint64_t>>& files) {
    Writer message(uint8_t(Begin + 0));
    message.u8(last).u64(total);
    for (const auto& [name, size] : files) message.u64(size).u64(kTime).u16(uint16_t(name.size())).text(name);
    return message.data();
}
Bytes cut(Bytes message, size_t bytes) {
    message.resize(message.size() - bytes);
    return message;
}

// One connection: says all of `script` at once and keeps what comes back.
struct Rogue {
    std::vector<Bytes> script, answers;
    std::atomic<bool> opened = false, closed = false;
    std::mutex mutex;
    hyperdht_stream_t* stream = nullptr;

    std::string types() {
        std::lock_guard lock(mutex);
        std::string text;
        for (const Bytes& one : answers) text += (text.empty() ? "" : " ") + std::to_string(one[0]);
        return text;
    }
};

// The other way round: this beam sends two files to a PC that answers as it likes.
void answers_of_receivers(hyperdht_t* dht, const std::function<void(std::function<bool()>, int)>& run) {
    const Bytes accept = Writer(uint8_t(Accept)).u64(0).bytes(Hash{}.data(), sizeof(Hash)).data(), stored{Stored}, refuse = Writer(uint8_t(Refuse)).text("no").data();
    const auto checking = [](uint64_t size) { return Writer(uint8_t(Checking)).u64(size).data(); };
    struct Host {
        const char* name;
        std::map<std::string, std::vector<Bytes>> answers;  // To the first and second Offer and End: "o1", "e1", "o2", "e2"
        int done, refused;  // Files
        bool finished;      // Otherwise the sender must give up at once.
        uint64_t transfer = 0;
        int got_done = 0, got_refused = 0, offers = 0, ends = 0;
        std::string end;
        hyperdht_stream_t* stream = nullptr;
        bool listening = false;
    };
    static std::vector<Host> hosts;
    hosts = {
        {"honest", {{"o1", {accept}}, {"e1", {stored}}, {"o2", {accept}}, {"e2", {stored}}}, 2, 0, true},
        {"the second Accept right after Stored", {{"o1", {accept}}, {"o2", {stored, accept}}, {"e2", {stored}}}, 2, 0, true},
        {"both refused", {{"o1", {refuse}}, {"o2", {refuse}}}, 0, 2, true},
        {"refused after the end", {{"o1", {accept}}, {"e1", {refuse}}, {"o2", {accept}}, {"e2", {stored}}}, 1, 1, true},
        {"Stored twice", {{"o1", {accept}}, {"e1", {stored, stored}}}, 1, 0, false},
        {"Accept twice", {{"o1", {accept, accept}}}, 0, 0, false},
        {"Accept before the answer to the first file", {{"o1", {accept}}, {"o2", {accept}}}, 0, 0, false},
        {"Have before the answer to the first file", {{"o1", {accept}}, {"o2", {Bytes{Have}}}}, 0, 0, false},
        {"Stored before the end", {{"o1", {stored}}}, 0, 0, false},
        {"Accept behind the end of the file", {{"o1", {Writer(uint8_t(Accept)).u64(99).bytes(Hash{}.data(), sizeof(Hash)).data()}}}, 0, 0, false},
        {"Accept cut short", {{"o1", {cut(accept, 1)}}}, 0, 0, false},
        {"Checking more than there is", {{"o1", {checking(99)}}}, 0, 0, false},
        {"Checking twice", {{"o1", {checking(3), checking(3)}}}, 0, 0, false},
        {"another place than it checked", {{"o1", {checking(3), Writer(uint8_t(Accept)).u64(2).bytes(Hash{}.data(), sizeof(Hash)).data()}}}, 0, 0, false},
        {"a Sum that nobody asked for", {{"o1", {checking(3), Writer(uint8_t(Sum)).bytes(Hash{}.data(), sizeof(Hash)).data()}}}, 0, 0, false},
        {"a sender's message", {{"o1", {Bytes{End}}}}, 0, 0, false},
    };
    const fs::path work = fs::temp_directory_path() / ("beam-rogue-send-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(work);
    std::vector<SourceFile> files;
    for (const char* name : {"1", "2"}) {
        check(write_all(work / name, "abc"), "a file for the test");
        files.push_back({work / name, name, 3, 0});
    }
    std::mutex mutex;
    NodeOptions options;
    options.seed = {78, uint8_t(GetCurrentProcessId()), uint8_t(GetCurrentProcessId() >> 8), uint8_t(GetTickCount64() >> 4)};
    options.on_event = [&](const Event& event) {
        std::lock_guard lock(mutex);
        for (Host& host : hosts) {
            if (host.transfer != event.transfer) continue;
            if (event.kind == Event::Kind::FileDone) ++host.got_done;
            if (event.kind == Event::Kind::FileFailed) ++host.got_refused;
            if (event.kind == Event::Kind::SendFinished) host.end = "finished";
            if (event.kind == Event::Kind::SendFailed) host.end = event.text;
        }
    };
    std::vector<hyperdht_keypair_t> keys(hosts.size());
    for (size_t i = 0; i < hosts.size(); ++i) {
        uint8_t seed[32] = {79, uint8_t(i), uint8_t(GetCurrentProcessId()), uint8_t(GetCurrentProcessId() >> 8), uint8_t(GetTickCount64() >> 4)};
        hyperdht_keypair_from_seed(&keys[i], seed);
        hyperdht_server_t* server = hyperdht_server_create(dht);
        hyperdht_server_on_listening(server, [](void* data) { static_cast<Host*>(data)->listening = true; }, &hosts[i]);
        static hyperdht_t* node;
        node = dht;
        hyperdht_server_listen(server, &keys[i], [](const hyperdht_connection_t* connection, void* data) {
            auto* host = static_cast<Host*>(data);
            host->offers = host->ends = 0;
            host->stream = hyperdht_stream_open(node, connection, nullptr, [](const uint8_t* bytes, size_t size, void* data) {
                auto* host = static_cast<Host*>(data);
                if (size == 0 || (bytes[0] != Offer && bytes[0] != End)) return;
                const std::string when = bytes[0] == Offer ? "o" + std::to_string(++host->offers) : "e" + std::to_string(++host->ends);
                for (const Bytes& one : host->answers[when])
                    if (host->stream) hyperdht_stream_write(host->stream, one.data(), one.size());
            }, [](void* data) { static_cast<Host*>(data)->stream = nullptr; }, host);
        }, &hosts[i]);
    }
    run([&] { return std::ranges::all_of(hosts, &Host::listening); }, 40);
    std::string error;
    auto sender = Node::start(std::move(options), error);
    if (!check(sender != nullptr, "sender " + error)) return;
    for (size_t i = 0; i < hosts.size(); ++i) {
        Key key;
        std::memcpy(key.data(), keys[i].public_key, key.size());
        std::lock_guard lock(mutex);
        hosts[i].transfer = sender->send(key, files);
    }
    run([&] { std::lock_guard lock(mutex); return std::ranges::none_of(hosts, [](const Host& host) { return host.end.empty(); }); }, 40);
    for (const Host& host : hosts) {
        std::lock_guard lock(mutex);
        const std::string name = "receiver, " + std::string(host.name) + ": ";
        check(host.end == "finished" ? host.finished : !host.finished && host.end.starts_with("unexpected message"), name + host.end);
        check(host.got_done == host.done && host.got_refused == host.refused, name + std::to_string(host.got_done) + " done, " + std::to_string(host.got_refused) + " refused");
    }
    sender.reset();
    std::error_code code;
    fs::remove_all(work, code);
}

}  // namespace

int main() {
    const fs::path work = fs::temp_directory_path() / ("beam-rogue-test-" + std::to_string(GetCurrentProcessId()));
    const fs::path inbox = work / L"inbox";
    fs::create_directories(inbox);
    const auto put = [&](const fs::path& path, const std::string& text) {
        fs::create_directories(path.parent_path());
        File file = File::open_write(long_path(path));
        check(file && file.write(text.data(), text.size()) && file.set_modified(kTime), "a file for the test");
    };
    put(work / L"secret.txt", "secret");
    put(inbox / L"there.txt", "abc");
    std::system(("cmd /c mklink /J \"" + (inbox / L"door").string() + "\" \"" + work.string() + "\" >nul").c_str());

    std::atomic<bool> ready = false;
    std::mutex mutex;
    std::vector<std::string> failed;
    std::map<std::string, std::vector<uint64_t>> starts;  // Transfers, by file
    std::map<std::string, uint64_t> arrived;
    NodeOptions options;
    options.seed = {77, uint8_t(GetCurrentProcessId()), uint8_t(GetCurrentProcessId() >> 8), uint8_t(GetTickCount64() >> 4)};
    options.receive = true;
    options.is_paired = [](const Key&) { return true; };
    options.folder = [&](const Key&) { return inbox; };
    options.on_event = [&](const Event& event) {
        if (event.kind == Event::Kind::Listening) ready = true;
        std::lock_guard lock(mutex);
        if (event.kind == Event::Kind::FileFailed) failed.push_back(event.text);
        if (event.kind == Event::Kind::FileStarted) starts[event.file].push_back(event.transfer);
        if (event.kind == Event::Kind::FileProgress) arrived[event.file] = event.done;
    };
    hyperdht_keypair_t keys;
    hyperdht_keypair_from_seed(&keys, options.seed.data());
    std::string error;
    auto node = Node::start(std::move(options), error);
    if (!check(node != nullptr, "node " + error)) return 1;
    for (int i = 0; i < 400 && !ready; ++i) Sleep(100);
    check(ready, "it is online");

    uv_loop_t loop;
    uv_loop_init(&loop);
    hyperdht_opts_t dht_options;
    hyperdht_opts_default(&dht_options);
    dht_options.use_public_bootstrap = 1;
    dht_options.ephemeral = 2;
    static hyperdht_t* dht = hyperdht_create(&loop, &dht_options);
    hyperdht_bind(dht, 0);

    constexpr uint64_t kMax = UINT64_MAX;
    struct Trick {
        const char* name;
        std::vector<Bytes> script;
        std::string answers;  // Types, in order
        bool dropped;         // It must hang up.
    };
    const std::vector<Trick> tricks = {
        {"an older beam, without a plan", {offer(Offer, "old.txt", 3)}, "2", false},
        {"a plan that fits", {plan(1, 3, {{"new.txt", 3}}), offer(Offer, "new.txt", 3)}, "2", false},
        {"a plan that does not fit", {plan(0, kMax, {{"a", kMax}}), plan(1, kMax, {{"b", kMax}}), offer(Offer, "b", 3)}, "11", true},
        {"a large total, but it is all there", {plan(1, kMax, {{"there.txt", 3}}), offer(Offer, "there.txt", 3)}, "3", false},
        {"a large total, and names that lead outside", {plan(1, kMax, {{"../secret.txt", kMax}, {"C:/x", kMax}, {"\xff", kMax}, {"", kMax}})}, "", false},
        {"an empty plan", {plan(1, 0, {}), offer(Verify, "there.txt", 3)}, "13 14", false},
        {"a plan cut short", {cut(plan(1, 3, {{"new.txt", 3}}), 2)}, "", true},
        {"a plan of one byte", {Bytes{Begin}}, "", true},
        {"a plan after a file was refused is ignored", {offer(Offer, "../x", 3), plan(1, kMax, {{"a", kMax}}), Bytes{Begin}, offer(Offer, "there.txt", 3)}, "4 3", false},
        {"verify: names that lead outside", {offer(Verify, "../secret.txt", 6)}, "4", false},
        {"verify: through a link in the folder", {offer(Verify, "door/secret.txt", 6)}, "4", false},
        {"verify: beam's own folder", {offer(Verify, ".beam/x", 6)}, "4", false},
        {"verify: another size", {offer(Verify, "there.txt", 4)}, "4", false},
        {"verify: cut short", {Bytes{Verify, 1, 2}}, "", true},
        {"verify: another version", {Bytes{Verify, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 'a'}}, "", true},
        {"verify: two at once", {offer(Verify, "there.txt", 3), offer(Verify, "there.txt", 3)}, "13", true},
        {"a receiver's message", {Bytes{Sum}}, "", true},
    };
    const auto dial = [&](Rogue& rogue) {
        hyperdht_connect(dht, keys.public_key, [](int code, const hyperdht_connection_t* connection, void* data) {
            if (code) return void(std::printf("       %s\n", hyperdht_connect_strerror(code)));
            auto* self = static_cast<Rogue*>(data);
            self->stream = hyperdht_stream_open(dht, connection, [](void* data) {
                auto* self = static_cast<Rogue*>(data);
                self->opened = true;
                for (const Bytes& one : self->script) hyperdht_stream_write(self->stream, one.data(), one.size());
            }, [](const uint8_t* bytes, size_t size, void* data) {
                auto* self = static_cast<Rogue*>(data);
                std::lock_guard lock(self->mutex);
                if (size) self->answers.emplace_back(bytes, bytes + size);
            }, [](void* data) { static_cast<Rogue*>(data)->closed = true; }, data);
        }, &rogue);
    };
    const auto run = [&](std::function<bool()> until, int seconds) {
        for (const uint64_t end = GetTickCount64() + uint64_t(seconds) * 1000; !until() && GetTickCount64() < end; Sleep(1)) uv_run(&loop, UV_RUN_NOWAIT);
    };
    std::vector<std::unique_ptr<Rogue>> rogues;
    for (const Trick& trick : tricks) {
        auto& rogue = *rogues.emplace_back(std::make_unique<Rogue>());
        rogue.script = trick.script;
        dial(rogue);
    }
    run([&] {
        for (size_t i = 0; i < tricks.size(); ++i)
            if (!rogues[i]->opened || rogues[i]->types() != tricks[i].answers || rogues[i]->closed != tricks[i].dropped) return false;
        return true;
    }, 40);
    run([] { return false; }, 2);  // Nothing more may come.
    for (size_t i = 0; i < tricks.size(); ++i) {
        const std::string name = tricks[i].name, got = rogues[i]->types();
        check(rogues[i]->opened, name + ": connected");
        check(got == tricks[i].answers, name + ": answers " + got);
        check(rogues[i]->closed == tricks[i].dropped, name + (tricks[i].dropped ? ": hung up" : ": still connected"));
    }
    // A connection that is lost in the middle of a file: what arrived needs no second look, and the owner sees one transfer.
    {
        const std::string name = "lost.bin";
        constexpr uint64_t kSize = 300'000, kSent = 120'000;
        Bytes data(kSent / 2 + 1, 'x');
        data[0] = Data;
        Rogue first, second;
        first.script = {plan(1, kSize, {{name, kSize}}), offer(Offer, name, kSize), Writer(uint8_t(Begin)).u64(0).data(), data, data};
        second.script = {plan(1, kSize, {{name, kSize}}), offer(Offer, name, kSize)};
        dial(first);
        run([&] { std::lock_guard lock(mutex); return arrived[name] == kSent; }, 30);
        if (first.stream) hyperdht_stream_destroy(first.stream);
        dial(second);
        run([&] { return !second.types().empty(); }, 30);
        check(second.types() == "2", "lost: answers " + second.types());
        if (second.types() == "2") {
            Reader reader({second.answers[0].data() + 1, second.answers[0].size() - 1});
            check(reader.u64() == kSent, "lost: goes on where it stopped");
        }
        if (second.stream) hyperdht_stream_write(second.stream, Writer(uint8_t(Begin)).u64(kSent).data().data(), 9);
        run([&] { std::lock_guard lock(mutex); return starts[name].size() == 2; }, 20);
        std::lock_guard lock(mutex);
        check(starts[name].size() == 2 && starts[name][0] == starts[name][1], "lost: one transfer");
    }
    answers_of_receivers(dht, run);
    {
        std::lock_guard lock(mutex);
        check(std::ranges::any_of(failed, [](const std::string& text) { return text.starts_with("not enough disk space: "); }), "its owner sees why");
    }
    node.reset();  // It has files open.
    std::error_code code;
    RemoveDirectoryW((inbox / L"door").c_str());  // Only the link
    check(!fs::exists(inbox / L"a") && !fs::exists(inbox / L"b") && fs::exists(work / L"secret.txt"), "nothing arrived that must not");
    fs::remove_all(work, code);
    std::printf("%s\n", failures ? "rogue senders: FAILED" : "rogue senders: passed");
    std::fflush(stdout);
    ExitProcess(failures ? 1 : 0);  // The loop is left behind.
}
