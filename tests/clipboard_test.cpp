// The shared clipboard: pictures, the connection over the public DHT, PCs that misbehave, and Windows' clipboard.
//
//   beam-clipboard-test
//   beam-clipboard-test far        on another PC: sends everything back, for a minute
//   beam-clipboard-test near       and on this one: measures the way there and back
//   beam-clipboard-test windows    started by the test in a window station of its own, whose clipboard is not the owner's

#include <uv.h>

#include <windows.h>

#include <hyperdht/hyperdht.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "app/clipboard.h"
#include "clip_image.h"
#include "node.h"
#include "wire.h"

using namespace beam;
using Bytes = std::vector<uint8_t>;

namespace {

std::atomic<int> failures = 0;

bool check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok    " : "FAILED", what.c_str());
    std::fflush(stdout);
    if (!ok) ++failures;
    return ok;
}

template <class Test>
bool wait_for(Test test, int seconds) {
    const uint64_t end = GetTickCount64() + uint64_t(seconds) * 1000;
    while (!test()) {
        if (GetTickCount64() > end) return false;
        Sleep(20);
    }
    return true;
}

Clip text(const std::string& value) { return {Clip::Kind::Text, {value.begin(), value.end()}}; }
std::string text_of(const Clip& clip) { return {clip.bytes.begin(), clip.bytes.end()}; }

Bytes picture(int width, int height, int bits, DWORD compression = BI_RGB, DWORD header_size = sizeof(BITMAPINFOHEADER)) {
    BITMAPINFOHEADER header{header_size, width, height, 1, WORD(bits), compression, 0, 0, 0, 0, 0};
    const size_t masks = header_size == sizeof header && compression == BI_BITFIELDS ? 12 : 0;
    const size_t pixels = (size_t(width) * size_t(bits) + 31) / 32 * 4 * size_t(std::abs(height));
    Bytes dib(header_size + masks + pixels);
    std::memcpy(dib.data(), &header, sizeof header);
    for (size_t i = sizeof header; i < dib.size(); ++i) dib[i] = uint8_t(i / 7 * 31);
    return dib;
}

void pictures() {
    const Bytes plain = picture(31, 20, 24), top_down = picture(30, -20, 32), masked = picture(8, 8, 32, BI_BITFIELDS),
                later = picture(8, 8, 32, BI_BITFIELDS, sizeof(BITMAPV5HEADER));
    check(clean_image(plain).size() == plain.size() && !clean_image(top_down).empty(), "24 and 32 bits, both ways up");
    const Bytes clean = clean_image(later);
    check(clean.size() == masked.size() && std::equal(clean.end() - 256, clean.end(), later.end() - 256), "a later header becomes the first one");
    check(unpack_image(pack_image(plain)) == clean_image(plain), "packed and unpacked");
    Bytes longer = plain;
    longer.resize(longer.size() + 100);
    check(clean_image(longer) == clean_image(plain), "what is behind the pixels stays here");
    Bytes cut = plain;
    cut.pop_back();
    check(clean_image(cut).empty() && clean_image(std::span(plain).first(39)).empty() && clean_image({}).empty(), "cut short");
    Bytes huge = plain;
    const LONG side = 32767;
    std::memcpy(huge.data() + 4, &side, 4), std::memcpy(huge.data() + 8, &side, 4);
    check(clean_image(huge).empty() && clean_image(picture(8, 8, 8)).empty(), "too large, or with a palette");
    Bytes packed = pack_image(plain);
    int crashed = 0;
    for (size_t i = 0; i < packed.size(); ++i) {
        Bytes broken = packed;
        broken[i] ^= 0xff;
        const Bytes result = unpack_image(broken);
        crashed += !result.empty() && result.size() > 128 * 1024 * 1024 + 52;
    }
    check(crashed == 0 && unpack_image(std::span(packed).first(packed.size() / 2)).empty(), "broken packed pictures");
}

struct Pc {
    Key seed{}, key{};
    std::mutex mutex;
    std::map<Key, ClipState> states;
    std::vector<Clip> clips;
    std::atomic<bool> online = false;
    std::unique_ptr<Node> node;

    Pc() {
        for (uint8_t& byte : seed) byte = uint8_t(rand_byte());
        hyperdht_keypair_t keys;
        hyperdht_keypair_from_seed(&keys, seed.data());
        std::memcpy(key.data(), keys.public_key, key.size());
    }
    void start() {
        NodeOptions options;
        options.seed = seed;
        options.receive = true;
        options.is_paired = [](const Key&) { return true; };
        options.on_event = [this](const Event& event) { if (event.kind == Event::Kind::Listening) online = true; };
        options.on_clip = [this](const Key&, Clip clip) {
            std::lock_guard lock(mutex);
            clips.push_back(std::move(clip));
        };
        options.on_clip_state = [this](const Key& peer, ClipState state) {
            std::lock_guard lock(mutex);
            states[peer] = state;
        };
        std::string error;
        node = Node::start(std::move(options), error);
        wait_for([&] { return online.load(); }, 40);
    }
    void stop() {
        node.reset();
        online = false;
    }
    bool is(const Pc& other, ClipState state, int seconds = 30) {
        return wait_for([&] {
            std::lock_guard lock(mutex);
            const auto it = states.find(other.key);
            return it != states.end() && it->second == state;
        }, seconds);
    }
    size_t count() {
        std::lock_guard lock(mutex);
        return clips.size();
    }
    bool got(size_t number, const Clip& clip, int seconds = 30) {
        return wait_for([&] {
            std::lock_guard lock(mutex);
            return clips.size() >= number && clips.back().kind == clip.kind && clips.back().bytes == clip.bytes;
        }, seconds);
    }
    static int rand_byte() {
        static uint32_t state = uint32_t(GetTickCount64()) ^ GetCurrentProcessId();
        return int((state = state * 1664525 + 1013904223) >> 24);
    }
};

void connections() {
    Pc a, b;
    std::thread one([&] { a.start(); });
    b.start();
    one.join();
    if (!check(a.online && b.online, "both PCs are online")) return;

    a.node->set_clip_peers({b.key});
    check(a.is(b, ClipState::OffThere), "only one side is on: the other PC says so");
    a.node->send_clip(text("not for you"));
    Sleep(4000);
    check(b.count() == 0, "and gets nothing");

    b.node->set_clip_peers({a.key});
    check(a.is(b, ClipState::Shared) && b.is(a, ClipState::Shared), "both sides are on");
    check(b.count() == 0, "what was copied before stays where it was");
    uint64_t start = GetTickCount64();
    a.node->send_clip(text("h\xc3\xa9llo"));
    bool arrived = b.got(1, text("h\xc3\xa9llo"));
    check(arrived, "text there (" + std::to_string(GetTickCount64() - start) + " ms)");
    b.node->send_clip(text("back"));
    check(a.got(1, text("back")), "and back");

    Clip big{Clip::Kind::Image, Bytes(20'000'000)};
    for (uint8_t& byte : big.bytes) byte = uint8_t(Pc::rand_byte());
    start = GetTickCount64();
    a.node->send_clip(big);
    arrived = b.got(2, big, 60);
    check(arrived, "20 MB (" + std::to_string(GetTickCount64() - start) + " ms)");
    a.node->send_clip(big);
    Sleep(30);
    a.node->send_clip(text("newer"));
    check(b.got(3, text("newer"), 5), "a newer copy does not wait for a large one");
    Sleep(1000);
    check(b.count() <= 4, "which is not finished after it");
    const size_t before = b.count();
    a.node->send_clip({Clip::Kind::Image, Bytes(kMaxClip + 1)});
    a.node->send_clip(text(""));
    Sleep(1000);
    check(b.count() == before && b.is(a, ClipState::Shared), "too large, or nothing: not sent");

    b.node->set_clip_peers({});
    check(a.is(b, ClipState::OffThere), "one side switches it off");
    a.node->send_clip(text("secret"));
    Sleep(4000);
    check(b.count() == before, "and gets nothing more");
    b.node->set_clip_peers({a.key});
    check(a.is(b, ClipState::Shared), "and on again");

    b.stop();
    check(a.is(b, ClipState::Offline, 60), "the other PC is gone");
    a.node->send_clip(text("into the void"));
    Sleep(3000);
    check(a.is(b, ClipState::Offline), "a copy looks for it once");
    {
        std::lock_guard lock(b.mutex);
        b.clips.clear();
        b.states.clear();
    }
    b.start();
    b.node->set_clip_peers({a.key});
    check(a.is(b, ClipState::Shared) && b.is(a, ClipState::Shared), "it is back");
    a.node->send_clip(text("welcome"));
    check(b.got(1, text("welcome")) && b.count() == 1, "and gets only what is copied now");
}

// Two real PCs. The identities are of this test only.
int far_apart(bool measure) {
    Pc here, there;
    const auto name = [](Pc& pc, uint8_t number) {
        pc.seed.fill(number);
        hyperdht_keypair_t keys;
        hyperdht_keypair_from_seed(&keys, pc.seed.data());
        std::memcpy(pc.key.data(), keys.public_key, pc.key.size());
    };
    name(here, measure ? 201 : 202);
    name(there, measure ? 202 : 201);
    here.start();
    here.node->set_clip_peers({there.key});
    if (!measure) {
        const uint64_t end = GetTickCount64() + 60000;
        for (size_t seen = 0; GetTickCount64() < end; Sleep(1)) {
            if (here.count() == seen) continue;
            std::unique_lock lock(here.mutex);
            Clip clip = here.clips.back();
            seen = here.clips.size();
            lock.unlock();
            here.node->send_clip(std::move(clip));
        }
        return 0;
    }
    if (!check(here.is(there, ClipState::Shared, 40), "connected")) return 1;
    size_t number = 0;
    for (const size_t size : {20, 20, 20, 1'000'000, 10'000'000}) {
        Clip clip{Clip::Kind::Image, Bytes(size)};
        for (uint8_t& byte : clip.bytes) byte = uint8_t(Pc::rand_byte());
        const uint64_t start = GetTickCount64();
        here.node->send_clip(clip);
        const bool back = here.got(++number, clip);
        check(back, std::to_string(size) + " bytes there and back (" + std::to_string(GetTickCount64() - start) + " ms)");
    }
    return failures ? 1 : 0;
}

// A paired PC that sends what it likes.
struct Rogue {
    std::vector<Bytes> script;
    std::atomic<int> opened = 0, closed = 0;
    std::atomic<bool> stop = false;
    Key seed{};
    std::thread thread;
    hyperdht_t* dht = nullptr;
    hyperdht_stream_t* stream = nullptr;

    void run(const Key& to) {
        thread = std::thread([this, to] {
            uv_loop_t loop;
            uv_loop_init(&loop);
            hyperdht_opts_t options;
            hyperdht_opts_default(&options);
            options.use_public_bootstrap = 1;
            options.ephemeral = 2;
            std::memcpy(options.seed, seed.data(), seed.size());
            options.seed_is_set = 1;
            dht = hyperdht_create(&loop, &options);
            hyperdht_bind(dht, 0);
            hyperdht_connect(dht, to.data(), [](int error, const hyperdht_connection_t* connection, void* data) {
                if (error) return;
                auto* self = static_cast<Rogue*>(data);
                self->stream = hyperdht_stream_open(self->dht, connection, [](void* data) {
                    auto* self = static_cast<Rogue*>(data);
                    ++self->opened;
                    for (const Bytes& one : self->script) hyperdht_stream_write(self->stream, one.data(), one.size());
                }, [](const uint8_t*, size_t, void*) {}, [](void* data) { ++static_cast<Rogue*>(data)->closed; }, self);
            }, this);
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

void rogues() {
    const Bytes open = Writer(ClipType::Open).u8(kClipVersion).data();
    const auto copied = [](uint64_t size, uint8_t kind = 1) { return Writer(ClipType::Copied).u64(1).u8(kind).u64(size).data(); };
    const auto data = [](const std::string& bytes) { return Writer(ClipType::Data).text(bytes).data(); };
    struct Trick {
        const char* name;
        std::vector<Bytes> script;
        bool on = true, dropped = true;
    };
    const std::vector<Trick> tricks = {
        {"no greeting", {copied(3), data("abc")}},
        {"another version", {Writer(ClipType::Open).u8(9).data(), copied(3), data("abc")}},
        {"it is off here", {open, copied(3), data("abc")}, false},
        {"larger than allowed", {open, copied(kMaxClip + 1), data("abc")}},
        {"an endless size", {open, copied(UINT64_MAX), data("abc")}},
        {"of no size", {open, copied(0)}},
        {"an unknown kind", {open, copied(3, 7), data("abc")}},
        {"more than announced", {open, copied(3), data("abcd")}},
        {"data nobody announced", {open, data("abc")}},
        {"a message cut short", {open, Bytes{uint8_t(ClipType::Copied), 1, 2}}},
        {"an unknown message", {open, Bytes{200, 1}}},
        {"a file in between", {open, Writer(uint8_t(1)).u8(1).u64(3).u64(3).text("a.txt").data()}},
        {"opened twice", {open, open}},
        {"announced and never sent", {open, copied(kMaxClip)}, true, false},
    };
    Pc victim;
    std::vector<std::unique_ptr<Rogue>> rogues;
    std::vector<Key> on;
    for (const Trick& trick : tricks) {
        Pc identity;
        rogues.push_back(std::make_unique<Rogue>());
        rogues.back()->seed = identity.seed;
        rogues.back()->script = trick.script;
        if (trick.on) on.push_back(identity.key);
    }
    victim.start();
    victim.node->set_clip_peers(on);
    for (const auto& rogue : rogues) rogue->run(victim.key);
    for (size_t i = 0; i < tricks.size(); ++i) {
        const std::string name = tricks[i].name;
        if (!check(wait_for([&] { return rogues[i]->opened > 0; }, 40), name + ": connected")) continue;
        if (tricks[i].dropped) check(wait_for([&] { return rogues[i]->closed > 0; }, 15), name + ": hung up");
    }
    Sleep(1000);
    check(rogues.back()->closed == 0, "announced and never sent: harmless");
    check(victim.count() == 0, "nothing of it reached the clipboard");
}

// Windows' clipboard

void put(std::vector<std::pair<UINT, Bytes>> formats) {
    while (!OpenClipboard(nullptr)) Sleep(5);
    EmptyClipboard();
    for (const auto& [format, bytes] : formats) {
        const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
        std::memcpy(GlobalLock(memory), bytes.data(), bytes.size());
        GlobalUnlock(memory);
        SetClipboardData(format, memory);
    }
    CloseClipboard();
}

Bytes get(UINT format) {
    while (!OpenClipboard(nullptr)) Sleep(5);
    Bytes bytes;
    if (const HANDLE memory = GetClipboardData(format)) {
        const auto* data = static_cast<const uint8_t*>(GlobalLock(memory));
        bytes.assign(data, data + GlobalSize(memory));
        GlobalUnlock(memory);
    }
    CloseClipboard();
    return bytes;
}

Bytes wide(const std::wstring& value) {
    const auto* data = reinterpret_cast<const uint8_t*>(value.c_str());
    return {data, data + (value.size() + 1) * sizeof(wchar_t)};
}

int windows() {
    wchar_t station[100] = L"";
    GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, station, sizeof station, nullptr);
    if (std::wstring(station) == L"WinSta0" || !*station) {
        check(false, "a window station of its own");
        return 1;
    }
    std::mutex mutex;
    std::vector<Clip> copied;
    const auto count = [&] {
        std::lock_guard lock(mutex);
        return copied.size();
    };
    put({{CF_UNICODETEXT, wide(L"from before")}});
    auto clipboard = std::make_unique<Clipboard>([&](Clip clip) {
        std::lock_guard lock(mutex);
        copied.push_back(std::move(clip));
    });
    Sleep(500);
    check(count() == 0, "what is there already is not sent");
    put({{CF_UNICODETEXT, wide(L"h\u00e9llo\r\nyou")}});
    check(wait_for([&] { return count() == 1; }, 5) && text_of(copied[0]) == "h\xc3\xa9llo\r\nyou", "text");
    const Bytes image = picture(300, 200, 32);
    put({{CF_DIB, image}});
    check(wait_for([&] { return count() == 2; }, 5) && copied[1].kind == Clip::Kind::Image && unpack_image(copied[1].bytes) == clean_image(image), "a picture");

    const UINT secret = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"), cloud = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
    put({{CF_UNICODETEXT, wide(L"password")}, {secret, {0}}});
    Sleep(300);
    put({{CF_UNICODETEXT, wide(L"password")}, {cloud, {0, 0, 0, 0}}});
    Sleep(300);
    put({{CF_UNICODETEXT, wide(L"a name")}, {CF_HDROP, Bytes(40)}});
    Sleep(300);
    check(count() == 2, "passwords and files stay here");
    put({{CF_UNICODETEXT, wide(L"open")}, {cloud, {1, 0, 0, 0}}});
    check(wait_for([&] { return count() == 3; }, 5), "but not what may be shared");

    clipboard->put(text("from the other PC"));
    check(wait_for([&] { return get(CF_UNICODETEXT) == wide(L"from the other PC"); }, 5), "text from another PC");
    Sleep(500);
    put({{CF_UNICODETEXT, wide(L"from the other PC")}});  // As some clipboard tools do
    Sleep(500);
    check(count() == 3, "does not go back");
    clipboard->put({Clip::Kind::Image, pack_image(image)});
    check(wait_for([&] { return clean_image(get(CF_DIB)) == clean_image(image); }, 5), "a picture from another PC");
    clipboard->put({Clip::Kind::Image, {1, 2, 3}});
    clipboard->put(text("\xff\xfe"));
    Sleep(500);
    check(clean_image(get(CF_DIB)) == clean_image(image) && count() == 3, "broken ones change nothing");
    put({{CF_UNICODETEXT, wide(L"from the other PC")}});
    check(wait_for([&] { return count() == 4; }, 5), "the same text, copied here later, is sent");
    clipboard.reset();
    put({{CF_UNICODETEXT, wide(L"after")}});
    Sleep(300);
    check(count() == 4, "switched off");
    return failures ? 1 : 0;
}

void in_own_station(const wchar_t* self) {
    const HWINSTA before = GetProcessWindowStation(), station = CreateWindowStationW(nullptr, 0, GENERIC_ALL, nullptr);
    if (!check(station != nullptr, "a window station")) return;
    SetProcessWindowStation(station);
    const HDESK desktop = CreateDesktopW(L"beam-test", nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    wchar_t name[100] = L"";
    GetUserObjectInformationW(station, UOI_NAME, name, sizeof name, nullptr);
    SetProcessWindowStation(before);
    std::wstring place = std::wstring(name) + L"\\beam-test", line = L"\"" + std::wstring(self) + L"\" windows";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    startup.lpDesktop = place.data();
    PROCESS_INFORMATION started{};
    DWORD code = 99;
    if (CreateProcessW(self, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &started)) {
        if (WaitForSingleObject(started.hProcess, 60000) != WAIT_OBJECT_0) TerminateProcess(started.hProcess, 98);
        GetExitCodeProcess(started.hProcess, &code);
    }
    check(code == 0, "Windows' clipboard (" + std::to_string(code) + ")");
    CloseDesktop(desktop);
    CloseWindowStation(station);
}

}  // namespace

int main(int count, char** arguments) {
    if (count == 2 && std::string(arguments[1]) == "windows") {
        const int result = windows();
        std::fflush(stdout);
        ExitProcess(UINT(result));
    }
    if (count == 2) ExitProcess(UINT(far_apart(std::string(arguments[1]) == "near")));
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    pictures();
    std::thread station([&] { in_own_station(self); }), rogue(rogues);
    connections();
    station.join();
    rogue.join();
    std::printf("%s\n", failures ? "clipboard: FAILED" : "clipboard: passed");
    std::fflush(stdout);
    ExitProcess(failures ? 1 : 0);
}
