#pragma once
// This PC's identity, the paired PCs and the settings, in %APPDATA%\beam.

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace beam {

using Key = std::array<uint8_t, 32>;

struct Peer {
    Key key;
    std::string name;
    std::filesystem::path folder{};  // Where its files go; empty: the default folder.
    bool operator==(const Peer&) const = default;
};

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
    bool send_to() const { return send_to_; }  // Entries in Explorer's Send to menu
    bool filey() const { return filey_; }      // Entries in Filey's menus
    const std::vector<Peer>& peers() const { return peers_; }

    const Peer* find(std::string_view name) const;
    const Peer* find(const Key& key) const;

    void set_folder(std::filesystem::path folder) { folder_ = std::move(folder); }
    void set_folder_for(const Key& key, std::filesystem::path folder);  // Empty: the default.
    // Empty: the computer's name. False when other PCs would not take the name.
    bool set_name(const std::string& name);
    void set_visible(bool visible) { visible_ = visible; }
    void set_notify(bool notify) { notify_ = notify; }
    void set_send_to(bool on) { send_to_ = on; }
    void set_filey(bool on) { filey_ = on; }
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
    bool send_to_ = true;
    bool filey_ = false;
    std::vector<Peer> peers_;
    Key seed_{};
    Key public_key_{};
};

std::filesystem::path default_home();
std::filesystem::path default_folder();

}  // namespace beam
