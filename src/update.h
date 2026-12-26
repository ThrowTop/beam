#pragma once
// Updates from beam's releases on GitHub.
//
// Every release has two files: beam-<version>-windows-x64.zip and update.txt, whose first line is
// "beam-update <version> <size of the zip> <BLAKE2b-256 of the zip>" and whose second is that line's Ed25519 signature.
// Only who has the release key can make one that beam takes, not who controls the GitHub account or the connection.
//
// Windows lets a running program be renamed, so the new programs take the old ones' place at once and count from the next start.

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "config.h"
#include "files.h"

namespace beam {

struct Release {
    std::array<int, 3> version{};
    uint64_t size = 0;
    Hash hash{};
};

std::optional<std::array<int, 3>> version_of(std::string_view text);  // "1.2.3"
std::optional<Release> read_release(std::string_view text, const Key& key);  // Nothing unless `key` signed it.

struct UpdateResult {
    std::string version;  // In the folder now
    std::string problem;
};

// Where releases are: the address of the releases on GitHub, or a folder with the two files, for tests.
struct UpdateSource {
    std::wstring place;
    Key key{};
};
UpdateSource update_source(const std::filesystem::path& test_place = {});

// Puts a newer release's programs into `folder`, which has `version`. Takes as long as the download.
UpdateResult update(const std::filesystem::path& folder, const std::string& version, const UpdateSource& source);

// What an update left behind. Programs that still run stay until the next time.
void remove_old_programs(const std::filesystem::path& folder);

}  // namespace beam
