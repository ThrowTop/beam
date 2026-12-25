#include "config.h"

#include <windows.h>

#include <dpapi.h>
#include <shlobj.h>

#include <hyperdht/hyperdht.h>
#include <sodium.h>

#include <algorithm>
#include <cstring>

#include "discovery.h"
#include "files.h"

namespace beam {

namespace fs = std::filesystem;

namespace {

fs::path known_folder(const KNOWNFOLDERID& id) {
    wchar_t* text = nullptr;
    fs::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &text))) result = text;
    CoTaskMemFree(text);
    return result;
}

// The seed is encrypted for this Windows account.
std::optional<Key> load_seed(const fs::path& path) {
    std::optional<std::string> sealed = read_all(path);
    if (!sealed) return std::nullopt;
    DATA_BLOB in{DWORD(sealed->size()), reinterpret_cast<BYTE*>(sealed->data())}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return std::nullopt;
    std::optional<Key> seed;
    if (out.cbData == sizeof(Key)) std::memcpy(seed.emplace().data(), out.pbData, sizeof(Key));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return seed;
}

bool save_seed(const fs::path& path, Key& seed) {
    DATA_BLOB in{DWORD(seed.size()), seed.data()}, out{};
    if (!CryptProtectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    const bool saved = write_all(path, {reinterpret_cast<char*>(out.pbData), out.cbData});
    LocalFree(out.pbData);
    return saved;
}

}  // namespace

std::string to_code(const Key& key) {
    std::string code;
    for (const uint8_t byte : key) {
        code += "0123456789abcdef"[byte >> 4];
        code += "0123456789abcdef"[byte & 15];
    }
    return code;
}

std::optional<Key> from_code(std::string_view code) {
    Key key;
    if (code.size() != key.size() * 2) return std::nullopt;
    for (size_t i = 0; i < code.size(); ++i) {
        const char c = code[i];
        int digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else return std::nullopt;
        key[i / 2] = uint8_t(i % 2 ? key[i / 2] | digit : digit << 4);
    }
    return key;
}

fs::path default_home() { return known_folder(FOLDERID_RoamingAppData) / L"beam"; }
fs::path default_folder() { return known_folder(FOLDERID_Downloads) / L"beam"; }

std::optional<Config> Config::open(fs::path home, std::string& error) {
    if (sodium_init() < 0) {
        error = "libsodium did not start";
        return std::nullopt;
    }
    Config config;
    config.home_ = long_path(home);
    std::error_code code;
    fs::create_directories(config.home_, code);

    const fs::path identity = config.home_ / L"identity";
    if (fs::exists(identity, code)) {
        // Never replaced: a new identity would break every pairing.
        const std::optional<Key> seed = load_seed(identity);
        if (!seed) {
            error = "cannot read " + to_utf8(identity.native()) + " (it only opens for the Windows account that made it)";
            return std::nullopt;
        }
        config.seed_ = *seed;
    } else {
        randombytes_buf(config.seed_.data(), config.seed_.size());
        if (!save_seed(identity, config.seed_)) {
            error = "cannot write " + to_utf8(identity.native());
            return std::nullopt;
        }
    }
    hyperdht_keypair_t keypair;
    hyperdht_keypair_from_seed(&keypair, config.seed_.data());
    std::memcpy(config.public_key_.data(), keypair.public_key, config.public_key_.size());
    hyperdht_keypair_zero(&keypair);

    config.reload();
    return config;
}

// Lines of "folder <path>", "name <name>", "hidden", "silent", "no-send-to", "filey",
// "peer <code> <name>" and, after its peer,
// "peer-folder <code> <path>".
void Config::reload() {
    folder_ = default_folder();
    name_.clear();
    visible_ = notify_ = send_to_ = true;
    filey_ = false;
    peers_.clear();
    const std::string text = read_all(home_ / L"config.txt").value_or("");
    std::string_view rest = text;
    while (!rest.empty()) {
        const size_t end = rest.find('\n');
        std::string_view line = rest.substr(0, end);
        rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.starts_with("folder ")) {
            if (std::wstring folder = to_wide(line.substr(7)); !folder.empty()) folder_ = std::move(folder);
        } else if (line.starts_with("peer ") && line.size() > 70 && line[69] == ' ') {
            if (const auto key = from_code(line.substr(5, 64))) peers_.push_back({*key, std::string(line.substr(70))});
        } else if (line.starts_with("peer-folder ") && line.size() > 77 && line[76] == ' ') {
            if (const auto key = from_code(line.substr(12, 64))) set_folder_for(*key, to_wide(line.substr(77)));
        } else if (line.starts_with("name ")) {
            set_name(std::string(line.substr(5)));
        } else if (line == "hidden") {
            visible_ = false;
        } else if (line == "silent") {
            notify_ = false;
        } else if (line == "no-send-to") {
            send_to_ = false;
        } else if (line == "filey") {
            filey_ = true;
        }
    }
}

bool Config::save() const {
    std::string text = "folder " + to_utf8(folder_.native()) + "\n";
    if (!name_.empty()) text += "name " + name_ + "\n";
    if (!visible_) text += "hidden\n";
    if (!notify_) text += "silent\n";
    if (!send_to_) text += "no-send-to\n";
    if (filey_) text += "filey\n";
    for (const Peer& peer : peers_) {
        text += "peer " + to_code(peer.key) + " " + peer.name + "\n";
        if (!peer.folder.empty()) text += "peer-folder " + to_code(peer.key) + " " + to_utf8(peer.folder.native()) + "\n";
    }
    return write_all(home_ / L"config.txt", text);
}

std::string Config::name() const { return name_.empty() ? pc_name() : name_; }

bool Config::set_name(const std::string& name) {
    if (!name.empty() && !usable_name(name)) return false;
    name_ = name == pc_name() ? "" : name;
    return true;
}

const fs::path& Config::folder_for(const Key& key) const {
    const Peer* peer = find(key);
    return peer && !peer->folder.empty() ? peer->folder : folder_;
}

void Config::set_folder_for(const Key& key, fs::path folder) {
    const auto it = std::ranges::find(peers_, key, &Peer::key);
    if (it != peers_.end()) it->folder = std::move(folder);
}

const Peer* Config::find(std::string_view name) const {
    const auto it = std::ranges::find_if(peers_, [&](const Peer& peer) {
        return _stricmp(peer.name.c_str(), std::string(name).c_str()) == 0;
    });
    return it == peers_.end() ? nullptr : &*it;
}

const Peer* Config::find(const Key& key) const {
    const auto it = std::ranges::find(peers_, key, &Peer::key);
    return it == peers_.end() ? nullptr : &*it;
}

void Config::pair(Peer peer) {
    if (const Peer* known = find(peer.key); known && peer.folder.empty()) peer.folder = known->folder;
    std::erase_if(peers_, [&](const Peer& other) {
        return other.key == peer.key || _stricmp(other.name.c_str(), peer.name.c_str()) == 0;
    });
    peers_.push_back(std::move(peer));
}

bool Config::unpair(std::string_view name) {
    const Peer* peer = find(name);
    if (!peer) return false;
    peers_.erase(peers_.begin() + (peer - peers_.data()));
    return true;
}

}  // namespace beam
