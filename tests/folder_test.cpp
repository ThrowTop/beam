// Shared folders between nodes in this process, over the public DHT, and against others that break the rules.
//
//   beam-folder-test <empty work folder> [normal | owners | readers]

#include <uv.h>

#include <hyperdht/hyperdht.h>

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>

#include "folder_files.h"
#include "node.h"
#include "wire.h"

using namespace beam;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

namespace {

std::atomic<int> failures = 0;

bool check(bool ok, const std::string& what) {
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    std::printf("%s %s\n", ok ? "ok    " : "FAILED", what.c_str());
    std::fflush(stdout);
    if (!ok) ++failures;
    return ok;
}

template <class Test>
bool wait_for(Test test, int seconds = 40) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!test()) {
        if (std::chrono::steady_clock::now() > end) return false;
        Sleep(20);
    }
    return true;
}

void put(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}
std::string get(const fs::path& path) { return read_all(path).value_or("(nothing)"); }

std::string big(size_t size, uint32_t seed) {
    std::string text(size, '\0');
    for (char& c : text) c = char((seed = seed * 1664525 + 1013904223) >> 24);
    return text;
}

struct Pc {
    std::unique_ptr<Node> node;
    std::mutex mutex;
    FolderState state;
    std::vector<fs::path> recycled;

    Pc(uint8_t seed, FolderSpec spec, fs::path bin) {
        NodeOptions options;
        options.seed = {seed, uint8_t(GetCurrentProcessId()), uint8_t(GetCurrentProcessId() >> 8), 99};
        options.on_folder = [this](const FolderState& now) {
            std::lock_guard lock(mutex);
            state = now;
        };
        // Not the owner's real Recycle Bin.
        options.recycle = [this, bin](const std::vector<fs::path>& paths) {
            std::lock_guard lock(mutex);
            fs::create_directories(bin);
            for (const fs::path& path : paths) {
                recycled.push_back(path);
                MoveFileExW(path.c_str(), (bin / std::to_wstring(recycled.size())).c_str(), 0);
            }
            return true;
        };
        std::string error;
        node = Node::start(std::move(options), error);
        if (check(node != nullptr, "node " + error)) node->set_folders({spec});
    }
    ~Pc() { node.reset(); }  // Before what its callbacks use.
    FolderState now() {
        std::lock_guard lock(mutex);
        return state;
    }
    bool ready() { return now().status == FolderState::Status::Ready && now().left == 0; }
};

FolderSpec share_of(const fs::path& path, uint8_t number) {
    FolderSpec spec{true, {}, {number, uint8_t(GetCurrentProcessId()), uint8_t(GetCurrentProcessId() >> 8), uint8_t(GetTickCount64() >> 4), 7}, path};
    hyperdht_keypair_t keys;
    hyperdht_keypair_from_seed(&keys, spec.seed.data());
    std::memcpy(spec.code.key.data(), keys.public_key, 32);
    spec.code.secret = {number, 1, 2, 3};
    spec.code.name = "shared";
    return spec;
}
FolderSpec copy_of(const FolderSpec& share, const fs::path& path) { return {false, share.code, {}, path}; }

void normal(const fs::path& work) {
    const fs::path from = work / L"from \u00e9", to = work / L"to", second = work / L"second";
    const std::string large = big(30 << 20, 1);
    put(from / L"a.txt", "one");
    put(from / L"empty.txt", "");
    put(from / L"sub/deep/\u65e5\u672c.txt", "deep");
    put(from / L"large.bin", large);
    put(from / L"doomed/gone.txt", "bye");
    for (int i = 0; i < 500; ++i) put(from / L"many" / (std::to_wstring(i) + L".txt"), std::to_string(i));
    put(work / L"outside/secret.txt", "secret");
    // A junction out of the folder must not be followed.
    std::system(("cmd /c mklink /J \"" + (from / L"door").string() + "\" \"" + (work / L"outside").string() + "\" >nul").c_str());
    put(to / L"a.txt", "mine from before");

    const FolderSpec share = share_of(from, 1);
    auto owner = std::make_unique<Pc>(uint8_t(1), share, work / L"bin");
    check(wait_for([&] { return owner->ready(); }), "the owner lists the folder");
    check(owner->now().files == 505, "505 files, without the junction: " + std::to_string(owner->now().files));
    const auto start = GetTickCount64();
    Pc reader(2, copy_of(share, to), work / L"bin");
    check(wait_for([&] { return reader.ready(); }, 90), "a reader has everything");
    std::printf("       first copy: %.1f s with connecting\n", double(GetTickCount64() - start) / 1000);
    check(get(to / L"large.bin") == large && get(to / L"sub/deep/\u65e5\u672c.txt") == "deep" && get(to / L"empty.txt").empty() &&
              get(to / L"many/499.txt") == "499", "the contents are the same");
    check(get(to / L"a.txt") == "one" && get(to / L"a (my copy).txt") == "mine from before", "a file that was there is kept under another name");
    check(!fs::exists(to / L"door"), "nothing through the junction");
    check(fs::last_write_time(from / L"large.bin") == fs::last_write_time(to / L"large.bin"), "the time is the same");
    check(get(to / L"a.txt:Zone.Identifier").contains("ZoneId=3"), "marked as from the internet");
    check(owner->now().readers == 1, "the owner sees one reader");

    put(from / L"a.txt", "two");
    check(wait_for([&] { return get(to / L"a.txt") == "two"; }, 10), "a change arrives");
    check(!fs::exists(to / L"a (my copy) (2).txt"), "without another copy of the old one");
    put(work / L"moved/x/y.txt", "moved in");
    fs::rename(work / L"moved", from / L"moved");
    check(wait_for([&] { return get(to / L"moved/x/y.txt") == "moved in"; }, 10), "a folder moved in arrives");
    fs::rename(from / L"moved", from / L"renamed");
    check(wait_for([&] { return get(to / L"renamed/x/y.txt") == "moved in" && !fs::exists(to / L"moved"); }, 10), "a renamed folder follows");
    fs::remove_all(from / L"doomed");
    check(wait_for([&] { return !fs::exists(to / L"doomed"); }, 10), "a deleted folder goes");
    check(wait_for([&] { std::lock_guard lock(reader.mutex); return reader.recycled.size() == 2; }, 5), "through the Recycle Bin");

    put(to / L"many/1.txt", "edited here");
    put(to / L"own.txt", "only here");
    fs::remove(to / L"many/2.txt");
    put(from / L"many/1.txt", "new version");
    check(wait_for([&] { return get(to / L"many/1.txt") == "new version"; }, 10) && get(to / L"many/1 (my copy).txt") == "edited here", "an edited file is kept");
    reader.node->sync_folder(share.code.key);
    check(wait_for([&] { return get(to / L"many/2.txt") == "2"; }, 10), "Sync brings back a deleted file");
    put(to / L"many/3.txt", "edited, then deleted there");
    fs::remove(from / L"many/3.txt");
    Sleep(2500);
    check(get(to / L"many/3.txt") == "edited, then deleted there" && get(to / L"own.txt") == "only here", "the reader's own files stay");
    check(get(from / L"many/2.txt") == "2" && !fs::exists(from / L"own.txt"), "nothing went back to the owner");

    {
        const HANDLE locked = CreateFileW((from / L"many/4.txt").c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        const HANDLE locked_here = CreateFileW((to / L"many/5.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        put(from / L"many/5.txt", "new five");
        DWORD count;
        WriteFile(locked, "locked", 6, &count, nullptr);
        FlushFileBuffers(locked);
        check(wait_for([&] { return reader.ready() && reader.now().failed >= 1; }, 15), "a file in use is reported");
        CloseHandle(locked);
        CloseHandle(locked_here);
        reader.node->sync_folder(share.code.key);
        owner->node->sync_folder(share.code.key);
        check(wait_for([&] { return get(to / L"many/5.txt") == "new five" && get(to / L"many/4.txt") == "locked" && reader.now().failed == 0; }, 15), "and copied after it is free");
    }

    Pc other(3, copy_of(share, second), work / L"bin");
    check(wait_for([&] { return other.ready() && get(second / L"large.bin") == large; }, 60), "a second reader at the same time");
    check(wait_for([&] { return owner->now().readers == 2; }, 5), "the owner sees two readers");
    FolderSpec wrong = copy_of(share, work / L"stranger");
    wrong.code.secret[5] ^= 1;
    Pc stranger(4, wrong, work / L"bin");
    Sleep(8000);
    check(!stranger.ready() && owner->now().readers == 2 && fs::is_empty(work / L"stranger/.beam"), "without the right secret nobody gets in");

    {
        // A copy that stops in the middle of a large file, and starts anew.
        const std::string huge = big(700 << 20, 5);
        put(from / L"huge.bin", huge);
        const fs::path third = work / L"third";
        Pc stops(5, copy_of(share, third), work / L"bin");
        const auto parts = [&] {
            std::vector<fs::path> found;
            std::error_code error;
            for (const auto& entry : fs::directory_iterator(third / L".beam", error))
                if (entry.path().extension() == L".safe") found.push_back(entry.path());
            return found;
        };
        check(wait_for([&] { return !parts().empty() && std::stoull(get(parts()[0])) >= 128 << 20; }, 60), "a note says how much is safe");
        stops.node->set_folders({});
        Sleep(500);
        const uint64_t safe = std::stoull("0" + (parts().empty() ? "" : get(parts()[0])));
        check(safe >= 128 << 20 && !fs::exists(third / L"huge.bin"), "it stopped in the middle, " + std::to_string(safe >> 20) + " MiB safe");
        // Whatever is after that may be broken after a power cut.
        const fs::path part = parts().empty() ? third : fs::path(parts()[0]).replace_extension(L".part");
        const uint64_t size = file_info(part).value_or(FileInfo{}).size;
        if (File file = File::open_write(part); check(size > safe && file && file.seek(safe), "more than that arrived")) {
            const std::string zeros(size_t(size - safe), '\0');
            file.write(zeros.data(), zeros.size());
        }
        std::atomic<uint64_t> most = 0;
        double copied = 0;
        FolderState::Sending sent;
        std::atomic<bool> stop = false;
        std::thread look([&] {
            for (; !stop; Sleep(1)) {
                if (const FolderState now = stops.now(); now.status == FolderState::Status::Copying) {
                    most = std::max<uint64_t>(most, now.left_size);
                    copied = std::max(copied, now.speed);
                }
                for (const auto& now : owner->now().sending)
                    if (now.name == "huge.bin" && now.done >= sent.done) sent = now;
            }
        });
        stops.node->set_folders({copy_of(share, third)});
        check(wait_for([&] { return stops.ready() && fs::exists(third / L"huge.bin"); }, 60), "it goes on");
        stop = true;
        look.join();
        check(get(third / L"huge.bin") == huge, "with the right contents");
        check(copied > 0 && sent.speed > 0 && sent.size == huge.size() && sent.done > safe && sent.done <= sent.size, "both sides show how it goes");
        check(sent.place > 0 && sent.place <= owner->now().files, "and which file it is");
        check(stops.now().speed == 0, "the copy's speed ends with it");
        // The other readers get the file too.
        check(wait_for([&] { return owner->now().sending.empty(); }, 60), "the owner's side ends too, " + std::to_string(owner->now().sending.size()) + " left");
        check(most > 0 && most < (735 << 20) - safe, "without what was safe, " + std::to_string(most >> 20) + " MiB were left");
        std::error_code error;
        check(parts().empty() && !fs::exists(part, error), "nothing is left behind");
    }

    owner->node->set_folders({});
    check(wait_for([&] { return reader.now().status == FolderState::Status::Waiting; }, 20), "readers wait while it is off");
    fs::remove(from / L"many/6.txt");
    put(from / L"many/7.txt", "changed while off");
    fs::remove_all(to / L"many/8.txt");
    owner->node->set_folders({share});
    Sleep(1000);
    reader.node->sync_folder(share.code.key);
    check(wait_for([&] { return get(to / L"many/7.txt") == "changed while off" && !fs::exists(to / L"many/6.txt") && get(to / L"many/8.txt") == "8"; }, 60),
          "what changed while it was off");
    owner.reset();
    check(wait_for([&] { return reader.now().status == FolderState::Status::Waiting; }, 30), "readers wait when the owner quits");
    check(get(to / L"large.bin") == large, "and keep their files");
}

// A PC that sends what it likes. It runs its own network loop.
struct Rogue {
    std::vector<Bytes> script;
    bool answer_gets = false;  // As an owner: `answers` follow the first request
    std::vector<Bytes> answers;
    std::atomic<int> opened = 0, closed = 0, received = 0;
    std::atomic<bool> stop = false;
    std::thread thread;
    hyperdht_t* dht = nullptr;

    struct Link {
        Rogue* self;
        hyperdht_stream_t* stream = nullptr;
        bool answered = false;
    };
    void open(const hyperdht_connection_t* connection) {
        auto* link = new Link{this};
        link->stream = hyperdht_stream_open(dht, connection, [](void* data) {
            auto* link = static_cast<Link*>(data);
            ++link->self->opened;
            for (const Bytes& one : link->self->script) hyperdht_stream_write(link->stream, one.data(), one.size());
        }, [](const uint8_t* bytes, size_t size, void* data) {
            auto* link = static_cast<Link*>(data);
            if (size) ++link->self->received;
            if (size && bytes[0] == 16 && !std::exchange(link->answered, true))
                for (const Bytes& one : link->self->answers) hyperdht_stream_write(link->stream, one.data(), one.size());
        }, [](void* data) { ++static_cast<Link*>(data)->self->closed; }, link);
    }
    void run(FolderSpec spec, bool as_owner) {
        thread = std::thread([this, spec, as_owner] {
            uv_loop_t loop;
            uv_loop_init(&loop);
            hyperdht_opts_t options;
            hyperdht_opts_default(&options);
            options.use_public_bootstrap = 1;
            options.ephemeral = 2;
            dht = hyperdht_create(&loop, &options);
            hyperdht_bind(dht, 0);
            hyperdht_keypair_t keys;
            const Key seed = as_owner ? spec.seed : reader_seed(spec.code.secret);
            hyperdht_keypair_from_seed(&keys, seed.data());
            if (as_owner) {
                hyperdht_server_listen(hyperdht_server_create(dht), &keys, [](const hyperdht_connection_t* c, void* self) { static_cast<Rogue*>(self)->open(c); }, this);
            } else {
                hyperdht_connect_opts_t connect;
                hyperdht_connect_opts_default(&connect);
                connect.keypair = &keys;
                hyperdht_connect_ex(dht, spec.code.key.data(), &connect, [](int error, const hyperdht_connection_t* c, void* self) {
                    if (!error) static_cast<Rogue*>(self)->open(c);
                    else std::printf("       rogue: %s\n", hyperdht_connect_strerror(error));
                }, this);
            }
            while (!stop) {
                uv_run(&loop, UV_RUN_NOWAIT);
                Sleep(2);
            }
        });
    }
    ~Rogue() {
        stop = true;
        if (thread.joinable()) thread.join();  // The loop and the DHT are left to the end of the process.
    }
};

Bytes hello(uint8_t version = 1) { return Writer(uint8_t(1)).u8(version).data(); }
Bytes file(uint64_t number, const std::string& name, uint64_t size) {
    return Writer(uint8_t(2)).u64(number).u64(size).u64(133'000'000'000'000'000).u16(uint16_t(name.size())).text(name).data();
}
Bytes ready(uint8_t whole = 1) { return Writer(uint8_t(4)).u8(whole).data(); }
Bytes data(const std::string& text) { return Writer(uint8_t(5)).text(text).data(); }
Bytes end() { return {6}; }

struct Trick {
    const char* name;
    std::vector<Bytes> script, answers;
    bool dropped;  // The other side must hang up.
};

void rogue_owners(const fs::path& work) {
    std::vector<Bytes> escape = {hello()};
    uint64_t number = 0;
    for (const char* name : {"../out.txt", "..\\out.txt", "a/../../out.txt", "/out.txt", "C:/out.txt", "C:out.txt", "\\\\?\\C:\\out.txt", "x:stream", "NUL", "a/con.txt", ".beam/copy.txt",
                             ".BEAM/x", "trailing.", "trailing ", "\xff\xfe", ""})
        escape.push_back(file(++number, name, 3));
    escape.push_back(file(99, "good.txt", 3));
    escape.push_back(ready());
    Bytes cut = file(1, "cut.txt", 3);
    cut.resize(cut.size() - 2);
    Bytes long_name = Writer(uint8_t(2)).u64(1).u64(1).u64(1).u16(65535).text("short").data();
    const std::vector<Trick> tricks = {
        {"names that lead outside", escape, {data("abc"), end()}, false},
        {"a message cut short", {hello(), cut}, {}, true},
        {"a name longer than its message", {hello(), long_name}, {}, true},
        {"the same number twice", {hello(), file(1, "a", 1), file(1, "b", 1)}, {}, true},
        {"another version", {hello(9)}, {}, true},
        {"no greeting", {file(1, "a", 1), ready()}, {}, true},
        {"data nobody asked for", {hello(), ready(), data("abc")}, {}, true},
        {"more data than announced", {hello(), file(1, "a.txt", 3), ready()}, {data("abcd"), end()}, true},
        {"an end too early", {hello(), file(1, "a.txt", 3), ready()}, {data("ab"), end()}, true},
        {"an unknown message", {hello(), Bytes{200, 1, 2, 3}}, {}, true},
        {"a file larger than the disk", {hello(), file(1, "huge.bin", UINT64_MAX), file(2, "huge2.bin", UINT64_MAX), ready()}, {}, false},
        {"a file where a folder is", {hello(), file(1, "x", 3), file(2, "x/y", 3), ready()}, {data("abc"), end(), data("abc"), end()}, false},
    };
    std::vector<std::thread> threads;
    for (size_t i = 0; i < tricks.size(); ++i) {
        threads.emplace_back([&, i] {
            const Trick& trick = tricks[i];
            const fs::path to = work / ("rogue" + std::to_string(i)) / L"to";
            const FolderSpec share = share_of("", uint8_t(50 + i));
            Rogue rogue;
            rogue.script = trick.script;
            rogue.answers = trick.answers;
            rogue.run(share, true);
            Sleep(3000);
            Pc reader(uint8_t(100 + i), copy_of(share, to), work / L"bin");
            const std::string name = trick.name;
            if (!check(wait_for([&] {
                    if (!rogue.opened) reader.node->sync_folder(share.code.key);
                    Sleep(1000);
                    return rogue.opened > 0;
                }, 60), name + ": connected")) return;
            if (trick.dropped) check(wait_for([&] { return rogue.closed > 0; }, 15), name + ": hung up");
            Sleep(2000);
            if (!trick.dropped) check(rogue.closed == 0, name + ": still connected");
            std::vector<std::wstring> found;
            for (const auto& entry : fs::recursive_directory_iterator(work / ("rogue" + std::to_string(i))))
                if (entry.is_regular_file() && !entry.path().native().contains(L".beam")) found.push_back(entry.path().filename().native());
            if (i == 0) check(found == std::vector<std::wstring>{L"good.txt"} && get(to / L"good.txt") == "abc", name + ": only the good one is there");
            else if (i == 11) check(found == std::vector<std::wstring>{L"x"}, name + ": the first one is there");
            else check(found.empty(), name + ": no file");
            if (i == 10) check(reader.now().status == FolderState::Status::Problem && reader.now().problem == "Not enough disk space", name + ": says so");
        });
    }
    for (auto& thread : threads) thread.join();
}

void rogue_readers(const fs::path& work) {
    put(work / L"shared/a.txt", "abc");
    const FolderSpec share = share_of(work / L"shared", 90);
    Pc owner(90, share, work / L"bin");
    check(wait_for([&] { return owner.ready(); }), "owner for rogue readers");
    Sleep(4000);
    const auto ask = [](uint64_t number, uint64_t offset) { return Writer(uint8_t(16)).u64(number).u64(offset).data(); };
    std::vector<Bytes> flood(5000, ask(1, 0));
    const std::vector<Trick> tricks = {
        {"a request cut short", {Bytes{16, 1, 2}}, {}, true},
        {"a request with more behind it", {[&] { Bytes b = ask(1, 0); b.push_back(1); return b; }()}, {}, true},
        {"an owner's message", {file(1, "evil.txt", 3)}, {}, true},
        {"an unknown message to the owner", {Bytes{250}}, {}, true},
        {"thousands of requests", flood, {}, false},
        {"numbers and places that do not exist", {ask(777, 0), ask(1, UINT64_MAX), ask(1, 4), ask(0, 0)}, {}, false},
    };
    std::vector<std::thread> threads;
    for (const Trick& trick : tricks) threads.emplace_back([&] {
        Rogue rogue;
        // The list comes right after the connection; requests before it are against the rules too.
        rogue.script = {};
        rogue.script = trick.script;
        rogue.run(share, false);
        const std::string name = trick.name;
        if (!check(wait_for([&] { return rogue.opened > 0; }, 40), name + ": connected")) return;
        if (trick.dropped) check(wait_for([&] { return rogue.closed > 0; }, 20), name + ": hung up");
        else check(wait_for([&] { return rogue.received >= int(trick.script.size()) || rogue.closed > 0; }, 10), name + ": answered or hung up");
    });
    for (auto& thread : threads) thread.join();
    std::vector<fs::path> left;
    for (const auto& entry : fs::recursive_directory_iterator(work / L"shared")) left.push_back(entry.path());
    check(left.size() == 1 && get(work / L"shared/a.txt") == "abc", "the shared folder is untouched");
    check(wait_for([&] { return owner.now().readers <= 1; }, 20) && owner.ready(), "the owner still works");
    Pc honest(91, copy_of(share, work / L"honest"), work / L"bin");
    check(wait_for([&] { return get(work / L"honest/a.txt") == "abc"; }, 40), "and serves an honest reader");
}

}  // namespace

int main(int count, char** arguments) {
    if (count < 2) return 2;
    const std::string only = count > 2 ? arguments[2] : "";  // One part of it: normal, owners or readers
    const fs::path work = fs::absolute(arguments[1]);
    std::thread first([&] { if (only.empty() || only == "normal") normal(work / L"normal"); });
    std::thread second([&] { if (only.empty() || only == "owners") rogue_owners(work / L"owners"); });
    std::thread third([&] { if (only.empty() || only == "readers") rogue_readers(work / L"readers"); });
    first.join();
    second.join();
    third.join();
    std::printf("%s\n", failures ? "FAILED" : "All passed.");
    std::fflush(stdout);
    _exit(failures ? 1 : 0);  // The rogues leave their loops behind.
}
