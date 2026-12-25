// Finds a second PC through Windows' real mDNS service, and sees it leave.

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>

#include <sodium.h>

#include "discovery.h"

using namespace beam;

int main() {
    if (sodium_init() < 0) return 1;
    Key searcher, other;
    randombytes_buf(searcher.data(), searcher.size());
    randombytes_buf(other.data(), other.size());

    std::mutex mutex;
    std::condition_variable changed;
    std::vector<Peer> found;
    std::string error;
    const auto search = Discovery::start(searcher, true, [&](std::vector<Peer> peers) {
        std::lock_guard lock(mutex);
        found = std::move(peers);
        changed.notify_all();
    }, error);
    auto advertised = Discovery::start(other, true, [](std::vector<Peer>) {}, error);
    if (!search || !advertised) {
        std::printf("FAILED: %s\n", error.c_str());
        return 1;
    }
    const auto wait = [&](const char* what, bool present) {
        const auto begin = std::chrono::steady_clock::now();
        std::unique_lock lock(mutex);
        const bool ok = changed.wait_for(lock, std::chrono::seconds(15), [&] {
            for (const Peer& peer : found)
                if (peer.key == other) return present && peer.name == pc_name();
            return !present;
        });
        std::printf("%s: %s, %.1f s\n", ok ? "passed" : "FAILED", what,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count());
        return ok;
    };
    bool ok = wait("the other PC appears with its name", true);
    advertised.reset();
    ok = wait("it disappears when beam quits there", false) && ok;
    std::lock_guard lock(mutex);
    for (const Peer& peer : found)
        if (peer.key == searcher) std::printf("FAILED: it found itself\n"), ok = false;
    return ok ? 0 : 1;
}
