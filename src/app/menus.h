#pragma once
// beam in the right-click menu of files and folders: one item that opens into the paired PCs and "Anyone, with a link".
//
// It is made of registry entries, so nothing of beam is loaded into Explorer, and file managers that show the system's
// menu have it too. A click makes Windows start "beam-app --verb", which gets all selected files at once.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "config.h"
#include "shell.h"

namespace beam {

// `test_home`: a test. The item is then called "Beam test" and only on files whose name ends in .beam-test.
bool update_menu(const std::wstring& program, const std::vector<Peer>& peers, bool on, const std::filesystem::path& test_home = {});

// What was clicked. Its `peer` is the start of a PC's code, or empty for a link. Needs CoInitializeEx.
std::optional<shell::Request> take_click(bool test);

// Takes out what version 0.1.0 put into Explorer's Send to and Filey's Actions.conf.
void remove_old_menus();
void remove_old_send_to(const std::filesystem::path& folder);
void remove_old_filey(const std::filesystem::path& folder);

}  // namespace beam
