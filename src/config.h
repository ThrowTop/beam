#pragma once
// This PC's identity, the paired PCs and the receive folder, in %APPDATA%\beam.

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
    const std::filesystem::path& folder() const { return folder_; }
    const std::vector<Peer>& peers() const { return peers_; }

    const Peer* find(std::string_view name) const;
    const Peer* find(const Key& key) const;

    void set_folder(std::filesystem::path folder) { folder_ = std::move(folder); }
    void pair(Peer peer);  // Replaces a peer with the same key or name.
    bool unpair(std::string_view name);
    bool save() const;
    void reload();  // Another beam process may have paired a PC meanwhile.

private:
    std::filesystem::path home_;
    std::filesystem::path folder_;
    std::vector<Peer> peers_;
    Key seed_{};
    Key public_key_{};
};

std::filesystem::path default_home();

}  // namespace beam
