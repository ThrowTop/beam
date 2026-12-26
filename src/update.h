#pragma once
// Updates from beam's releases on GitHub.
//
// Every release has two files: beam-<version>-windows-x64.zip and update.txt, which says "beam <version> <SHA-256 of the zip>".
// Both come over https; the hash finds a damaged download.
//
// Windows lets a running program be renamed, so the new programs take the old ones' place at once and count from the next start.

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace beam {

struct Release {
    std::array<int, 3> version{};
    std::array<uint8_t, 32> sha256{};
};

std::optional<std::array<int, 3>> version_of(std::string_view text);  // "1.2.3"
std::optional<Release> read_release(std::string_view text);  // update.txt

struct UpdateResult {
    std::string version;  // In the folder now
    std::string problem;
};

// Puts a newer release's programs into `folder`, which has `version`. Takes as long as the download.
// `test_place`: a folder with the two files, instead of GitHub.
UpdateResult update(const std::filesystem::path& folder, const std::string& version, const std::filesystem::path& test_place = {});

// What an update left behind. Programs that still run stay until the next time.
void remove_old_programs(const std::filesystem::path& folder);

}  // namespace beam
