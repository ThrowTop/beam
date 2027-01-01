#include "config.h"

#include <windows.h>

#include <dpapi.h>
#include <shlobj.h>

#include <hyperdht/hyperdht.h>
#include <sodium.h>

#include <algorithm>
#include <charconv>
#include <cstring>
#include <span>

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

namespace {

template <size_t N>
std::array<uint8_t, N> derive(std::string_view purpose, std::span<const uint8_t> from, std::span<const uint8_t> key = {}) {
    std::array<uint8_t, N> result;
    crypto_generichash_state state;
    crypto_generichash_init(&state, key.empty() ? nullptr : key.data(), key.size(), N);
    crypto_generichash_update(&state, reinterpret_cast<const uint8_t*>(purpose.data()), purpose.size());
    crypto_generichash_update(&state, from.data(), from.size());
    crypto_generichash_final(&state, result.data(), N);
    return result;
}

Key public_key_of(const Key& seed) {
    hyperdht_keypair_t keypair;
    hyperdht_keypair_from_seed(&keypair, seed.data());
    Key key;
    std::memcpy(key.data(), keypair.public_key, key.size());
    hyperdht_keypair_zero(&keypair);
    return key;
}

// 16 bytes as 32 hexadecimal digits, through the functions for keys.
std::string half_code(const std::array<uint8_t, 16>& bytes) {
    Key key{};
    std::ranges::copy(bytes, key.begin());
    return to_code(key).substr(0, 32);
}
std::optional<std::array<uint8_t, 16>> from_half_code(std::string_view text) {
    if (text.size() != 32) return std::nullopt;
    const auto key = from_code(std::string(text) + std::string(32, '0'));
    if (!key) return std::nullopt;
    std::array<uint8_t, 16> bytes;
    std::copy_n(key->begin(), bytes.size(), bytes.begin());
    return bytes;
}

}  // namespace

std::string to_text(const FolderCode& code) { return to_code(code.key) + half_code(code.secret) + "/" + code.name; }

std::optional<FolderCode> folder_code(std::string_view text) {
    if (text.size() < 98 || text[96] != '/') return std::nullopt;
    const auto key = from_code(text.substr(0, 64));
    const auto secret = from_half_code(text.substr(64, 32));
    const auto name = safe_relative_path(text.substr(97));  // It becomes a folder.
    if (!key || !secret || !name || name->has_parent_path()) return std::nullopt;
    return FolderCode{*key, *secret, std::string(text.substr(97))};
}

Key reader_seed(const std::array<uint8_t, 16>& secret) { return derive<32>("beam folder reader", secret); }
Key reader_key(const std::array<uint8_t, 16>& secret) { return public_key_of(reader_seed(secret)); }

Key Config::folder_seed(const std::array<uint8_t, 16>& number) const { return derive<32>("beam folder key", number, seed_); }

LinkKey Config::link_key(const std::array<uint8_t, 16>& number) const {
    return {derive<16>("beam link secret", number, seed_), derive<16>("beam link host", number, seed_)};
}

namespace {

// A list of files in `home`\links or `home`\sends, one file each: perhaps a first line, then lines of
// "<size> <modified> <name>|<path>"; no name in Windows has a "|".
fs::path list_path(const fs::path& home, const wchar_t* folder, const std::array<uint8_t, 16>& number) {
    return home / folder / (to_wide(half_code(number)) + L".txt");
}

bool save_list(const fs::path& path, std::string text, const std::vector<SourceFile>& files) {
    for (const SourceFile& file : files)
        text += std::to_string(file.size) + " " + std::to_string(file.modified) + " " + file.name + "|" + to_utf8(file.path.native()) + "\n";
    std::error_code code;
    fs::create_directories(path.parent_path(), code);
    return write_all(path, text);
}

// Nothing when one line cannot be read: the receivers of a link ask for files by their place in the list.
std::optional<std::vector<SourceFile>> files_from(std::string_view text) {
    std::vector<SourceFile> files;
    while (!text.empty()) {
        const size_t stop = text.find('\n');
        if (stop == std::string_view::npos) return std::nullopt;
        const std::string_view line = text.substr(0, stop);
        text.remove_prefix(stop + 1);
        SourceFile file;
        const char* const last = line.data() + line.size();
        const auto size = std::from_chars(line.data(), last, file.size);
        const auto modified = size.ptr == last ? size : std::from_chars(size.ptr + 1, last, file.modified);
        const size_t name = size_t(modified.ptr - line.data()) + 1, bar = line.find('|');
        if (size.ec != std::errc{} || modified.ec != std::errc{} || bar == std::string_view::npos || name >= bar) return std::nullopt;
        file.name = line.substr(name, bar - name);
        file.path = to_wide(line.substr(bar + 1));
        if (file.path.empty()) return std::nullopt;
        files.push_back(std::move(file));
    }
    if (files.empty()) return std::nullopt;
    return files;
}

struct SavedList {
    std::array<uint8_t, 16> number{};
    std::string text;
    uint64_t modified = 0;
};
std::vector<SavedList> load_lists(const fs::path& folder) {  // Oldest first
    std::vector<SavedList> lists;
    std::error_code code;
    for (fs::directory_iterator it(folder, code), end; !code && it != end; it.increment(code))
        if (const auto number = it->path().extension() == L".txt" ? from_half_code(to_utf8(it->path().stem().native())) : std::nullopt)
            lists.push_back({*number, read_all(it->path()).value_or(""), file_info(it->path()).value_or(FileInfo{}).modified});
    std::ranges::stable_sort(lists, {}, &SavedList::modified);
    return lists;
}

}  // namespace

bool save_link(const fs::path& home, const SavedLink& link) { return save_list(list_path(home, L"links", link.number), {}, link.files); }

std::vector<SavedLink> load_links(const fs::path& home) {
    std::vector<SavedLink> links;
    for (const SavedList& list : load_lists(home / L"links"))
        if (auto files = files_from(list.text)) links.push_back({list.number, std::move(*files)});
    return links;
}

void delete_link(const fs::path& home, const std::array<uint8_t, 16>& number) { DeleteFileW(list_path(home, L"links", number).c_str()); }

bool save_send(const fs::path& home, const SavedSend& send) {
    return save_list(list_path(home, L"sends", send.number), to_code(send.peer) + "\n", send.files);
}

std::vector<SavedSend> load_sends(const fs::path& home) {
    std::vector<SavedSend> sends;
    for (const SavedList& list : load_lists(home / L"sends")) {
        const std::string_view text = list.text;
        const auto peer = text.size() > 64 && text[64] == '\n' ? from_code(text.substr(0, 64)) : std::nullopt;
        auto files = peer ? files_from(text.substr(65)) : std::nullopt;
        if (files) sends.push_back({list.number, *peer, std::move(*files)});
    }
    return sends;
}

void delete_send(const fs::path& home, const std::array<uint8_t, 16>& number) { DeleteFileW(list_path(home, L"sends", number).c_str()); }

FolderCode Config::code_for(const std::array<uint8_t, 16>& number, const fs::path& path) const {
    const std::string name = to_utf8((path.has_filename() ? path : path.parent_path()).filename().native());
    return {public_key_of(folder_seed(number)), derive<16>("beam folder secret", number, seed_), name.empty() ? "Folder" : name};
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
    config.public_key_ = public_key_of(config.seed_);

    config.reload();
    return config;
}

// Lines of "folder <path>", "name <name>", "hidden", "silent", "no-menu",
// "peer <code> <name>" and, after its peer,
// "peer-folder <code> <path>", "peer-ssh <code>" and "peer-clipboard <code>".
// Shared folders: "share <on|off> <number> <path>", and copies: "copy <on|off> <code>|<path>".
void Config::reload() {
    folder_ = default_folder();
    name_.clear();
    visible_ = notify_ = menu_ = updates_ = true;
    bool send_to = true, filey = false;  // Version 0.1.0 had two menus.
    peers_.clear();
    folders.clear();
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
        } else if (line.starts_with("peer-ssh ")) {
            if (const auto key = from_code(line.substr(9))) set_ssh(*key, true);
        } else if (line.starts_with("peer-clipboard ")) {
            if (const auto key = from_code(line.substr(15))) set_clipboard(*key, true);
        } else if (line.starts_with("share on ") || line.starts_with("share off ")) {
            const bool on = line[7] == 'n';
            line.remove_prefix(on ? 9 : 10);
            const auto number = from_half_code(line.substr(0, 32));
            fs::path path = line.size() > 33 ? to_wide(line.substr(33)) : L"";
            if (number && !path.empty()) folders.push_back({true, on, *number, code_for(*number, path), path});
        } else if (line.starts_with("copy on ") || line.starts_with("copy off ")) {
            const bool on = line[6] == 'n';
            line.remove_prefix(on ? 8 : 9);
            const size_t bar = line.find('|');
            const auto code = folder_code(line.substr(0, bar));
            fs::path path = bar == std::string_view::npos ? L"" : to_wide(line.substr(bar + 1));
            if (code && !path.empty()) folders.push_back({false, on, {}, *code, path});
        } else if (line.starts_with("name ")) {
            set_name(std::string(line.substr(5)));
        } else if (line == "hidden") {
            visible_ = false;
        } else if (line == "silent") {
            notify_ = false;
        } else if (line == "no-menu") {
            menu_ = false;
        } else if (line == "no-updates") {
            updates_ = false;
        } else if (line == "no-send-to") {
            send_to = false;
        } else if (line == "filey") {
            filey = true;
        }
    }
    if (!send_to && !filey) menu_ = false;
}

bool Config::save() const {
    std::string text = "folder " + to_utf8(folder_.native()) + "\n";
    if (!name_.empty()) text += "name " + name_ + "\n";
    if (!visible_) text += "hidden\n";
    if (!notify_) text += "silent\n";
    if (!menu_) text += "no-menu\n";
    if (!updates_) text += "no-updates\n";
    for (const Peer& peer : peers_) {
        text += "peer " + to_code(peer.key) + " " + peer.name + "\n";
        if (!peer.folder.empty()) text += "peer-folder " + to_code(peer.key) + " " + to_utf8(peer.folder.native()) + "\n";
        if (peer.ssh) text += "peer-ssh " + to_code(peer.key) + "\n";
        if (peer.clipboard) text += "peer-clipboard " + to_code(peer.key) + "\n";
    }
    for (const SharedFolder& one : folders) {
        const std::string on = one.on ? " on " : " off ", path = to_utf8(one.path.native());
        text += one.mine ? "share" + on + half_code(one.number) + " " + path + "\n" : "copy" + on + to_text(one.code) + "|" + path + "\n";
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

void Config::set_ssh(const Key& key, bool on) {
    const auto it = std::ranges::find(peers_, key, &Peer::key);
    if (it != peers_.end()) it->ssh = on;
}

void Config::set_clipboard(const Key& key, bool on) {
    const auto it = std::ranges::find(peers_, key, &Peer::key);
    if (it != peers_.end()) it->clipboard = on;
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
    if (const Peer* known = find(peer.key)) {
        if (peer.folder.empty()) peer.folder = known->folder;
        peer.ssh = known->ssh;
        peer.clipboard = known->clipboard;
    }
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
