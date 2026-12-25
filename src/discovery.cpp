#include "discovery.h"

#include <windows.h>

#include <windns.h>

#include <sodium.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>

#include "files.h"

namespace beam {

namespace {

constexpr wchar_t kService[] = L"_beam._udp.local";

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

    std::wstring instance_name;
    PDNS_SERVICE_INSTANCE instance = nullptr;
    DNS_SERVICE_REGISTER_REQUEST registration{};
    DNS_SERVICE_CANCEL browsing{};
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
                if (self->found.erase(name)) self->changed();
            } else {
                self->resolve(name);
            }
        }
        if (records) DnsRecordListFree(records, DnsFreeRecordList);
    }

    void resolve(std::wstring name) {
        if (_wcsicmp(name.c_str(), instance_name.c_str()) == 0) return;
        DNS_SERVICE_RESOLVE_REQUEST request{};
        request.Version = DNS_QUERY_REQUEST_VERSION1;
        request.QueryName = name.data();
        request.pResolveCompletionCallback = on_resolve;
        request.pQueryContext = this;
        DNS_SERVICE_CANCEL cancel{};
        DnsServiceResolve(&request, &cancel);
    }

    static void WINAPI on_resolve(DWORD status, void* context, PDNS_SERVICE_INSTANCE instance) {
        auto* self = static_cast<State*>(context);
        if (status == ERROR_SUCCESS && instance && instance->pszInstanceName) {
            const std::optional<Key> key = from_code(property(*instance, L"key"));
            std::string name = property(*instance, L"name");
            // It is shown, and becomes a file name in Send to.
            const auto file = safe_relative_path(name);
            if (!file || file->has_parent_path() || name.size() > 63) name = "PC";
            std::lock_guard lock(self->mutex);
            if (key && *key != self->own) {
                const Peer peer{*key, name};
                Peer& known = self->found[instance->pszInstanceName];
                if (known != peer) {
                    known = peer;
                    self->changed();
                }
            }
        }
        if (instance) DnsServiceFreeInstance(instance);
    }

    static void WINAPI on_registered(DWORD, void*, PDNS_SERVICE_INSTANCE instance) {
        if (instance) DnsServiceFreeInstance(instance);
    }
    static void WINAPI on_deregistered(DWORD, void* context, PDNS_SERVICE_INSTANCE instance) {
        if (instance) DnsServiceFreeInstance(instance);
        SetEvent(static_cast<State*>(context)->deregistered);
    }

    bool advertise() {
        const std::wstring host = computer_name(ComputerNamePhysicalDnsHostname) + L".local";
        const std::wstring key = to_wide(to_code(own)), name = to_wide(pc_name());
        const wchar_t* keys[] = {L"key", L"name"};
        const wchar_t* values[] = {key.c_str(), name.c_str()};
        // The port is unused: connections go by key through the DHT.
        instance = DnsServiceConstructInstance(instance_name.c_str(), host.c_str(), nullptr, nullptr, 9, 0, 0, 2, keys, values);
        if (!instance) return false;
        registration.Version = DNS_QUERY_REQUEST_VERSION1;
        registration.pServiceInstance = instance;
        registration.pRegisterCompletionCallback = on_registered;
        registration.pQueryContext = this;
        if (DnsServiceRegister(&registration, nullptr) == DNS_REQUEST_PENDING) return true;
        DnsServiceFreeInstance(std::exchange(instance, nullptr));
        return false;
    }
};

std::unique_ptr<Discovery> Discovery::start(const Key& own, bool visible, std::function<void(std::vector<Peer>)> on_change,
                                            std::string& error) {
    auto* state = new State;
    state->own = own;
    state->on_change = std::move(on_change);
    state->instance_name = to_wide(to_code(own).substr(0, 16)) + L"." + kService;
    auto discovery = std::unique_ptr<Discovery>(new Discovery(state));
    if (visible && !state->advertise()) {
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
    if (!state_->instance) return;
    // Tells the others it is gone; otherwise they list it for up to an hour.
    state_->deregistered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    state_->registration.pRegisterCompletionCallback = State::on_deregistered;
    if (DnsServiceDeRegister(&state_->registration, nullptr) == DNS_REQUEST_PENDING) WaitForSingleObject(state_->deregistered, 1500);
}

}  // namespace beam
