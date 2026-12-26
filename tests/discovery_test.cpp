// Finds a second PC through Windows' real mDNS service, and sees it leave. Then it must be quiet: lookups
// that are never ended took a thread each and kept the network busy.

#include <windows.h>

#include <tlhelp32.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>

#include <sodium.h>

#include "discovery.h"

using namespace beam;

static int threads() {
    const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry{};
    entry.dwSize = sizeof entry;
    int count = 0;
    for (BOOL more = Thread32First(list, &entry); more; more = Thread32Next(list, &entry)) count += entry.th32OwnerProcessID == GetCurrentProcessId();
    CloseHandle(list);
    return count;
}

int main() {
    if (sodium_init() < 0) return 1;
    Key searcher, other;
    randombytes_buf(searcher.data(), searcher.size());
    randombytes_buf(other.data(), other.size());

    std::mutex mutex;
    std::condition_variable changed;
    std::vector<Peer> found;
    std::string error;
    const auto search = Discovery::start(searcher, "searcher", [&](std::vector<Peer> peers) {
        std::lock_guard lock(mutex);
        found = std::move(peers);
        changed.notify_all();
    }, error);
    auto advertised = Discovery::start(other, "the other", [](std::vector<Peer>) {}, error);
    if (!search || !advertised) {
        std::printf("FAILED: %s\n", error.c_str());
        return 1;
    }
    const auto wait = [&](const char* what, bool present, const std::string& name = "the other") {
        const auto begin = std::chrono::steady_clock::now();
        std::unique_lock lock(mutex);
        const bool ok = changed.wait_for(lock, std::chrono::seconds(15), [&] {
            for (const Peer& peer : found)
                if (peer.key == other) return present && peer.name == name;
            return !present;
        });
        std::printf("%s: %s, %.1f s\n", ok ? "passed" : "FAILED", what,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count());
        return ok;
    };
    bool ok = wait("the other PC appears with its name", true);
    advertised.reset();
    advertised = Discovery::start(other, "renamed", [](std::vector<Peer>) {}, error);
    ok = wait("it has its new name after a change", true, "renamed") && ok;
    advertised.reset();
    ok = wait("it disappears when beam quits there", false) && ok;
    // Stopping right after starting must still wait for registration and deregister cleanly.
    Key brief;
    randombytes_buf(brief.data(), brief.size());
    if (auto fleeting = Discovery::start(brief, "fleeting", [](std::vector<Peer>) {}, error)) fleeting.reset();
    else std::printf("FAILED: %s\n", error.c_str()), ok = false;
    // A fresh browser must not see either stopped PC left behind in Windows' mDNS service.
    Key checker;
    randombytes_buf(checker.data(), checker.size());
    bool leaked = false;
    {
        const auto check = Discovery::start(checker, "", [&](std::vector<Peer> peers) {
            std::lock_guard lock(mutex);
            for (const Peer& peer : peers)
                if (peer.key == other || peer.key == brief) leaked = true;
        }, error);
        if (!check) std::printf("FAILED: %s\n", error.c_str()), ok = false;
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    std::printf("%s: stopped PCs do not remain registered\n", !leaked ? "passed" : "FAILED");
    ok = !leaked && ok;
    std::vector<std::unique_ptr<Discovery>> others;
    for (int i = 0; i < 4; ++i) {
        Key key;
        randombytes_buf(key.data(), key.size());
        others.push_back(Discovery::start(key, "number " + std::to_string(i), [](std::vector<Peer>) {}, error));
    }
    std::this_thread::sleep_for(std::chrono::seconds(12));
    const int count = threads();
    std::printf("%s: %d threads with five PCs on the network\n", count <= 40 ? "passed" : "FAILED", count);
    ok = count <= 40 && ok;
    std::lock_guard lock(mutex);
    for (const Peer& peer : found)
        if (peer.key == searcher) std::printf("FAILED: it found itself\n"), ok = false;
    return ok ? 0 : 1;
}
