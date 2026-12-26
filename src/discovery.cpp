#include "discovery.h"

#include <windows.h>

#include <windns.h>

#include <sodium.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>

#include "files.h"

namespace beam {

namespace {

constexpr wchar_t kService[] = L"_beam._udp.local";
constexpr uint64_t kAnnouncing = 2000;  // Milliseconds after registration for the second of Windows' two announcements
constexpr uint64_t kLookAgain = 5 * 60 * 1000;  // Milliseconds. A PC that changes its name says goodbye first.

std::wstring computer_name(COMPUTER_NAME_FORMAT format) {
    wchar_t name[256];
    DWORD size = 256;
    return GetComputerNameExW(format, name, &size) ? std::wstring(name, size) : std::wstring();
}

std::string property(const DNS_SERVICE_INSTANCE& instance, std::wstring_view key) {
    for (DWORD i = 0; i < instance.dwPropertyCount; ++i)
        if (instance.keys[i] && instance.values[i] && key == instance.keys[i]) return to_utf8(instance.values[i]);
    return {};
}

}  // namespace

std::string pc_name() {
    const std::string name = to_utf8(computer_name(ComputerNamePhysicalDnsHostname));
    return name.empty() ? "PC" : name;
}

bool usable_name(const std::string& name) {
    const auto file = safe_relative_path(name);
    return file && !file->has_parent_path() && name.size() <= 63;
}

std::string pair_number(const Key& a, const Key& b) {
    std::array<uint8_t, 64> keys;
    std::ranges::copy(std::min(a, b), keys.begin());
    std::ranges::copy(std::max(a, b), keys.begin() + 32);
    static constexpr unsigned char salt[crypto_pwhash_SALTBYTES + 1] = "beam pair number";
    std::array<uint8_t, crypto_pwhash_BYTES_MIN> hash;
    if (crypto_pwhash(hash.data(), hash.size(), reinterpret_cast<const char*>(keys.data()), keys.size(),
                      salt, crypto_pwhash_OPSLIMIT_INTERACTIVE, crypto_pwhash_MEMLIMIT_INTERACTIVE, crypto_pwhash_ALG_ARGON2ID13) != 0)
        return {};
    uint64_t value;
    std::memcpy(&value, hash.data(), sizeof value);
    std::string digits;
    for (int i = 0; i < 12; ++i, value /= 10) {
        if (i == 4 || i == 8) digits += ' ';
        digits += char('0' + value % 10);
    }
    return digits;
}

// Never freed: Windows does not say when its last callback has returned. There is one per process.
struct Discovery::State {
    std::mutex mutex;  // Also held during on_change, so the destructor can end the calls.
    Key own{};
    std::function<void(std::vector<Peer>)> on_change;
    std::map<std::wstring, Peer> found;  // By service instance

    // Windows goes on asking the network, on threads of its own, until a lookup is cancelled.
    struct Lookup {
        State* state;
        std::wstring name;
        DNS_SERVICE_CANCEL cancel{};
        bool running = false;
        bool answered = false;
        bool outdated = false;  // The PC said goodbye since: what comes now is old.
        bool again = false;     // It came back meanwhile.
        uint64_t started = 0;
    };
    std::map<std::wstring, Lookup> lookups;  // By service instance; entries stay where they are.

    std::wstring instance_name;
    PDNS_SERVICE_INSTANCE instance = nullptr;
    PDNS_SERVICE_INSTANCE registered_instance = nullptr;  // What Windows actually registered, e.g. with "(1)" after a conflict
    DNS_SERVICE_REGISTER_REQUEST registration{};
    DNS_SERVICE_CANCEL browsing{};
    uint64_t announced = 0;
    bool stopping = false;
    HANDLE registered = nullptr;
    HANDLE deregistered = nullptr;

    void changed() {
        if (!on_change) return;
        std::vector<Peer> peers;
        for (const auto& [name, peer] : found)
            if (!std::ranges::contains(peers, peer.key, &Peer::key)) peers.push_back(peer);
        std::ranges::sort(peers, {}, &Peer::name);
        on_change(std::move(peers));
    }

    static void WINAPI on_browse(DWORD, void* context, PDNS_RECORD records) {
        auto* self = static_cast<State*>(context);
        for (const DNS_RECORD* record = records; record; record = record->pNext) {
            if (record->wType != DNS_TYPE_PTR || !record->Data.PTR.pNameHost) continue;
            const std::wstring name = record->Data.PTR.pNameHost;
            if (record->dwTtl == 0) {  // It said goodbye.
                std::lock_guard lock(self->mutex);
                if (const auto it = self->lookups.find(name); it != self->lookups.end()) it->second.outdated = true, it->second.again = false;
                if (self->found.erase(name)) self->changed();
            } else {
                self->resolve(name);
            }
        }
        if (records) DnsRecordListFree(records, DnsFreeRecordList);
    }

    void resolve(std::wstring name) {
        std::lock_guard lock(mutex);  // Its callback comes on another thread, and waits for `cancel`.
        if (_wcsicmp(name.c_str(), instance_name.c_str()) == 0) return;
        Lookup& lookup = lookups.try_emplace(name, this, name).first->second;
        const uint64_t now = GetTickCount64();
        if (lookup.running && lookup.outdated) lookup.again = true;
        if (!on_change || lookup.running || (found.contains(name) && now - lookup.started < kLookAgain)) return;
        lookup.cancel = {};
        lookup.answered = lookup.outdated = lookup.again = false;
        lookup.started = now;
        DNS_SERVICE_RESOLVE_REQUEST request{};
        request.Version = DNS_QUERY_REQUEST_VERSION1;
        request.QueryName = name.data();
        request.pResolveCompletionCallback = on_resolve;
        request.pQueryContext = &lookup;
        lookup.running = DnsServiceResolve(&request, &lookup.cancel) == DNS_REQUEST_PENDING;
    }

    static void WINAPI on_resolve(DWORD status, void* context, PDNS_SERVICE_INSTANCE instance) {
        auto& lookup = *static_cast<Lookup*>(context);
        State& self = *lookup.state;
        std::lock_guard lock(self.mutex);
        if (status == ERROR_SUCCESS && !lookup.outdated && instance && instance->pszInstanceName) {
            const std::optional<Key> key = from_code(property(*instance, L"key"));
            std::string name = property(*instance, L"name");
            if (!usable_name(name)) name = "PC";
            if (key && *key != self.own) {
                const Peer peer{*key, name};
                bool updated = false;
                for (auto it = self.found.begin(); it != self.found.end();)
                    if (it->second.key == *key && it->first != instance->pszInstanceName) it = self.found.erase(it), updated = true;
                    else ++it;
                Peer& known = self.found[instance->pszInstanceName];
                if (known != peer) known = peer, updated = true;
                if (updated) self.changed();
            }
        }
        if (instance) DnsServiceFreeInstance(instance);
        // Not from here: ending a lookup may wait for this very call.
        if (status != ERROR_CANCELLED && lookup.running && !std::exchange(lookup.answered, true) &&
            !TrySubmitThreadpoolCallback([](PTP_CALLBACK_INSTANCE, void* ended) { end(*static_cast<Lookup*>(ended)); }, &lookup, nullptr))
            lookup.answered = false;
    }

    static void end(Lookup& lookup) {
        DNS_SERVICE_CANCEL cancel;
        {
            std::lock_guard lock(lookup.state->mutex);
            if (!lookup.running) return;
            cancel = lookup.cancel;
        }
        DnsServiceResolveCancel(&cancel);
        {
            std::lock_guard lock(lookup.state->mutex);
            lookup.running = false;
            if (!lookup.again) return;
        }
        lookup.state->resolve(lookup.name);
    }

    static void WINAPI on_registered(DWORD status, void* context, PDNS_SERVICE_INSTANCE instance) {
        auto* self = static_cast<State*>(context);
        bool late = false;
        {
            std::lock_guard lock(self->mutex);
            if (status == ERROR_SUCCESS && instance) {
                self->registered_instance = instance;
                if (instance->pszInstanceName) self->instance_name = instance->pszInstanceName;
                self->announced = GetTickCount64();
                late = self->stopping;
            } else if (instance) {
                DnsServiceFreeInstance(instance);
            }
        }
        SetEvent(self->registered);
        if (late) {
            self->registration.pServiceInstance = instance;
            self->registration.pRegisterCompletionCallback = on_deregistered_late;
            DnsServiceDeRegister(&self->registration, nullptr);
        }
    }
    static void WINAPI on_deregistered(DWORD, void* context, PDNS_SERVICE_INSTANCE instance) {
        if (instance) DnsServiceFreeInstance(instance);
        SetEvent(static_cast<State*>(context)->deregistered);
    }
    static void WINAPI on_deregistered_late(DWORD, void*, PDNS_SERVICE_INSTANCE instance) {
        if (instance) DnsServiceFreeInstance(instance);
    }

    bool advertise(const std::string& shown_name) {
        const std::wstring host = computer_name(ComputerNamePhysicalDnsHostname) + L".local";
        const std::wstring key = to_wide(to_code(own)), name = to_wide(shown_name);
        const wchar_t* keys[] = {L"key", L"name"};
        const wchar_t* values[] = {key.c_str(), name.c_str()};
        // The port is unused: connections go by key through the DHT.
        instance = DnsServiceConstructInstance(instance_name.c_str(), host.c_str(), nullptr, nullptr, 9, 0, 0, 2, keys, values);
        if (!instance) return false;
        registered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        registration.Version = DNS_QUERY_REQUEST_VERSION1;
        registration.pServiceInstance = instance;
        registration.pRegisterCompletionCallback = on_registered;
        registration.pQueryContext = this;
        announced = GetTickCount64();
        if (DnsServiceRegister(&registration, nullptr) == DNS_REQUEST_PENDING) return true;
        CloseHandle(std::exchange(registered, nullptr));
        DnsServiceFreeInstance(std::exchange(instance, nullptr));
        return false;
    }
};

std::unique_ptr<Discovery> Discovery::start(const Key& own, const std::string& name,
                                            std::function<void(std::vector<Peer>)> on_change, std::string& error) {
    auto* state = new State;
    state->own = own;
    state->on_change = std::move(on_change);
    // A fresh suffix each time keeps a renamed or restarted PC from colliding with its own old name in Windows' cache.
    std::array<uint8_t, 4> nonce{};
    randombytes_buf(nonce.data(), nonce.size());
    std::wstring suffix;
    constexpr wchar_t kHex[] = L"0123456789abcdef";
    for (uint8_t byte : nonce) suffix += kHex[byte >> 4], suffix += kHex[byte & 15];
    state->instance_name = to_wide(to_code(own).substr(0, 16)) + L"-" + suffix + L"." + kService;
    auto discovery = std::unique_ptr<Discovery>(new Discovery(state));
    if (!name.empty() && !state->advertise(name)) {
        error = "This PC cannot be found on the local network.";
        return nullptr;
    }
    DNS_SERVICE_BROWSE_REQUEST request{};
    request.Version = DNS_QUERY_REQUEST_VERSION1;
    request.QueryName = kService;
    request.pBrowseCallback = State::on_browse;
    request.pQueryContext = state;
    if (DnsServiceBrowse(&request, &state->browsing) != DNS_REQUEST_PENDING) {
        state->browsing.reserved = nullptr;
        error = "The local network cannot be searched.";
        return nullptr;
    }
    return discovery;
}

Discovery::~Discovery() {
    {
        std::lock_guard lock(state_->mutex);
        state_->on_change = nullptr;
    }
    if (state_->browsing.reserved) DnsServiceBrowseCancel(&state_->browsing);
    std::vector<State::Lookup*> open;
    {
        std::lock_guard lock(state_->mutex);
        for (auto& [name, lookup] : state_->lookups)
            if (lookup.running && !std::exchange(lookup.answered, true)) open.push_back(&lookup);
    }
    for (State::Lookup* lookup : open) State::end(*lookup);
    if (!state_->instance) return;
    // Wait for Windows to report the actual registered instance (it adds "(1)" on a name conflict,
    // and never cleans those up on process exit if we deregister under the old name).
    if (WaitForSingleObject(state_->registered, 5000) == WAIT_OBJECT_0) CloseHandle(std::exchange(state_->registered, nullptr));
    PDNS_SERVICE_INSTANCE actual = nullptr;
    uint64_t announced = 0;
    {
        std::lock_guard lock(state_->mutex);
        state_->stopping = true;
        actual = state_->registered_instance;
        announced = state_->announced;
    }
    if (!actual) return;
    // Tells the others it is gone; otherwise they list it for up to an hour.
    // Between the two announcements the goodbye is lost, and the second one brings this PC back.
    if (const uint64_t passed = GetTickCount64() - announced; passed < kAnnouncing) Sleep(DWORD(kAnnouncing - passed));
    state_->deregistered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    state_->registration.pServiceInstance = actual;
    state_->registration.pRegisterCompletionCallback = State::on_deregistered;
    if (DnsServiceDeRegister(&state_->registration, nullptr) == DNS_REQUEST_PENDING &&
        WaitForSingleObject(state_->deregistered, 1500) == WAIT_OBJECT_0) {
        CloseHandle(std::exchange(state_->deregistered, nullptr));
        DnsServiceFreeInstance(std::exchange(state_->registered_instance, nullptr));
        DnsServiceFreeInstance(std::exchange(state_->instance, nullptr));
    }
}

}  // namespace beam
