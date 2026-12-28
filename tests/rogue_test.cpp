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
    NodeOptions options;
    options.seed = {77, uint8_t(GetCurrentProcessId()), uint8_t(GetCurrentProcessId() >> 8), uint8_t(GetTickCount64() >> 4)};
    options.receive = true;
    options.is_paired = [](const Key&) { return true; };
    options.folder = [&](const Key&) { return inbox; };
    options.on_event = [&](const Event& event) {
        if (event.kind == Event::Kind::Listening) ready = true;
        std::lock_guard lock(mutex);
        if (event.kind == Event::Kind::FileFailed) failed.push_back(event.text);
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
    std::vector<std::unique_ptr<Rogue>> rogues;
    for (const Trick& trick : tricks) {
        auto& rogue = *rogues.emplace_back(std::make_unique<Rogue>());
        rogue.script = trick.script;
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
    }
    const auto run = [&](std::function<bool()> until, int seconds) {
        for (const uint64_t end = GetTickCount64() + uint64_t(seconds) * 1000; !until() && GetTickCount64() < end; Sleep(1)) uv_run(&loop, UV_RUN_NOWAIT);
    };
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
