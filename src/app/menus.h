#pragma once
// beam in the menus of file managers: Explorer's Send to, and Filey's own actions.

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace beam {

struct MenuPlaces {
    std::filesystem::path send_to;  // Explorer's folder
    std::filesystem::path filey;    // Filey's settings folder; missing when Filey is not used
};

// The owner's. In a test, folders called SendTo and Filey in `home`.
MenuPlaces menu_places(const std::filesystem::path& home, bool test);

// Makes the entries exactly these PCs and a link, or removes them. Slow; needs CoInitializeEx.
void update_send_to(const std::filesystem::path& folder, const std::wstring& program, const std::vector<std::string>& peers, bool on);
bool update_filey(const std::filesystem::path& folder, const std::wstring& program, const std::vector<std::string>& peers, bool on);

// `actions` with beam's own lines replaced, or taken out when `lines` is empty. The rest stays as it is.
std::string with_beam_lines(std::string actions, std::string_view lines);

}  // namespace beam
