#pragma once
// This PC's identity, the paired PCs and the settings, in %APPDATA%\beam.

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "files.h"

namespace beam {

using Key = std::array<uint8_t, 32>;

struct Peer {
    Key key;
    std::string name;
    std::filesystem::path folder{};  // Where its files go; empty: the default folder.
    bool ssh = false;                // It may use this PC's SSH server.
    bool clipboard = false;          // Shared with it, if it wants that too.
    bool operator==(const Peer&) const = default;
};

// What a reader needs to join a shared folder: its key, the secret that opens its entrance, and its name.
struct FolderCode {
    Key key{};
    std::array<uint8_t, 16> secret{};
    std::string name;
    bool operator==(const FolderCode&) const = default;
};
std::string to_text(const FolderCode& code);  // "<96 hexadecimal digits>/<name>"
std::optional<FolderCode> folder_code(std::string_view text);
Key reader_seed(const std::array<uint8_t, 16>& secret);  // All readers of a folder share this identity.
Key reader_key(const std::array<uint8_t, 16>& secret);

struct SharedFolder {
    bool mine = false;  // Shared from here; otherwise this is a copy of another PC's folder.
    bool on = true;
    std::array<uint8_t, 16> number{};  // Mine: the keys come from it and this PC's identity. A new number makes a new code.
    FolderCode code{};
    std::filesystem::path path;
    bool operator==(const SharedFolder&) const = default;
};

// A link for browsers. `host` lets only this PC come back as its sender; it is not in the link.
struct LinkKey {
    std::array<uint8_t, 16> secret{}, host{};
};
// One that works again after a restart: exactly the files it was made for, not what is in their folders by now.
struct SavedLink {
    std::array<uint8_t, 16> number{};  // The keys come from it and this PC's identity.
    std::vector<SourceFile> files;
};
bool save_link(const std::filesystem::path& home, const SavedLink& link);
std::vector<SavedLink> load_links(const std::filesystem::path& home);  // Oldest first
void delete_link(const std::filesystem::path& home, const std::array<uint8_t, 16>& number);
// A send of the app that is not finished: it goes on after a restart.
struct SavedSend {
    std::array<uint8_t, 16> number{};  // Random
    Key peer{};
    std::vector<SourceFile> files;
};
bool save_send(const std::filesystem::path& home, const SavedSend& send);
std::vector<SavedSend> load_sends(const std::filesystem::path& home);  // Oldest first
void delete_send(const std::filesystem::path& home, const std::array<uint8_t, 16>& number);

// A code is a public key as 64 hexadecimal digits.
std::string to_code(const Key& key);
std::optional<Key> from_code(std::string_view code);

class Config {
public:
    // Creates the directory and the identity on first use.
    static std::optional<Config> open(std::filesystem::path home, std::string& error);

    const Key& seed() const { return seed_; }
    const Key& public_key() const { return public_key_; }
    const std::filesystem::path& home() const { return home_; }
    const std::filesystem::path& folder() const { return folder_; }
    const std::filesystem::path& folder_for(const Key& key) const;  // The peer's own, or the default.
    std::string name() const;  // This PC, as others on the network see it.
    bool visible() const { return visible_; }
    bool notify() const { return notify_; }
    bool updates() const { return updates_; }  // beam updates itself
    bool menu() const { return menu_; }  // beam in the right-click menu of files and folders
    const std::vector<Peer>& peers() const { return peers_; }

    std::vector<SharedFolder> folders;
    // The code, and the seed of its key, of a folder shared from here.
    FolderCode code_for(const std::array<uint8_t, 16>& number, const std::filesystem::path& path) const;
    Key folder_seed(const std::array<uint8_t, 16>& number) const;
    LinkKey link_key(const std::array<uint8_t, 16>& number) const;

    const Peer* find(std::string_view name) const;
    const Peer* find(const Key& key) const;

    void set_folder(std::filesystem::path folder) { folder_ = std::move(folder); }
    void set_folder_for(const Key& key, std::filesystem::path folder);  // Empty: the default.
    void set_ssh(const Key& key, bool on);
    void set_clipboard(const Key& key, bool on);
    // Empty: the computer's name. False when other PCs would not take the name.
    bool set_name(const std::string& name);
    void set_visible(bool visible) { visible_ = visible; }
    void set_notify(bool notify) { notify_ = notify; }
    void set_menu(bool on) { menu_ = on; }
    void set_updates(bool on) { updates_ = on; }
    void pair(Peer peer);  // Replaces a peer with the same key, whose folder it keeps, or the same name.
    bool unpair(std::string_view name);
    bool save() const;
    void reload();  // Another beam process may have paired a PC meanwhile.

private:
    std::filesystem::path home_;
    std::filesystem::path folder_;
    std::string name_;  // Empty: the computer's name.
    bool visible_ = true;
    bool notify_ = true;
    bool menu_ = true;
    bool updates_ = true;
    std::vector<Peer> peers_;
    Key seed_{};
    Key public_key_{};
};

std::filesystem::path default_home();
std::filesystem::path default_folder();

}  // namespace beam
