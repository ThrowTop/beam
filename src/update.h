#pragma once
// Updates from beam's releases on GitHub.
//
// A release is one file, beam.exe. The address of the newest one leads to .../download/v<version>/beam.exe, which says its version.
//
// Windows lets a running program be renamed, so the new one takes the old one's place at once and counts from the next start.

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace beam {

std::optional<std::array<int, 3>> version_of(std::string_view text);  // "1.2.3"
std::optional<std::array<int, 3>> version_in(std::string_view address);  // ".../v1.2.3/beam.exe"

struct UpdateResult {
    std::string version;  // Of the file now
    std::string problem;
};

// Puts a newer release in the place of `program`, which has `version`. Takes as long as the download.
// `test_place`: instead of GitHub, a folder with the one folder v<version>, which has beam.exe.
UpdateResult update(const std::filesystem::path& program, const std::string& version, const std::filesystem::path& test_place = {});

// What an update left behind. A program that still runs stays until the next time.
void remove_old_program(const std::filesystem::path& program);

}  // namespace beam
