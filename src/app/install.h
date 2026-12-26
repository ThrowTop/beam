#pragma once
// beam as an installed app of Windows: in the Start menu and its search, and in the list of installed apps.
// It stays in the folder it was unpacked to. Only this user's settings change, so no administrator is needed.

#include <filesystem>
#include <string>

namespace beam {

// `test_home`: a test. The app is then called "beam test", and its shortcut is in that folder instead of the Start menu.
bool is_registered(const std::filesystem::path& test_home = {});
bool set_registered(const std::wstring& program, bool on, const std::filesystem::path& test_home = {});  // Needs CoInitializeEx.

}  // namespace beam
