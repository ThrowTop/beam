#include "menus.h"

#include <windows.h>

#include <shlobj.h>
#include <wrl/client.h>

#include <algorithm>

#include "files.h"

namespace beam {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kLinkSuffix[] = L" (beam).lnk";  // Marks the Send to entries that are ours.
constexpr wchar_t kLinkEntry[] = L"Anyone, with a link";
constexpr std::string_view kStart = "# beam: these lines are beam's own; turn them off in its Settings.";
constexpr std::string_view kEnd = "# beam: end";

}  // namespace

MenuPlaces menu_places(const fs::path& home, bool test) {
    if (test) return {home / L"SendTo", home / L"Filey"};
    const auto known = [](const KNOWNFOLDERID& id) {
        wchar_t* text = nullptr;
        fs::path folder;
        if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &text))) folder = text;
        CoTaskMemFree(text);
        return folder;
    };
    return {known(FOLDERID_SendTo), known(FOLDERID_RoamingAppData) / L"Filey"};
}

void update_send_to(const fs::path& folder, const std::wstring& program, const std::vector<std::string>& peers, bool on) {
    std::error_code error;
    if (!fs::is_directory(folder, error)) return;
    std::vector<fs::path> wanted;
    const auto add = [&](const std::wstring& name, const std::wstring& arguments) {
        const fs::path path = folder / (name + kLinkSuffix);
        ComPtr<IShellLinkW> link;
        ComPtr<IPersistFile> stored;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()))) ||
            FAILED(link.As(&stored)))
            return;
        wanted.push_back(path);
        link->SetPath(program.c_str());
        link->SetArguments(arguments.c_str());  // Explorer adds the files after these.
        stored->Save(path.c_str(), TRUE);
    };
    if (on) {
        add(kLinkEntry, L"--link");
        for (const std::string& peer : peers) {
            const auto file = safe_relative_path(peer);  // So there is no quote in it.
            if (file && !file->has_parent_path()) add(file->native(), L"--send \"" + file->native() + L"\"");
        }
    }
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
        if (it->path().native().ends_with(kLinkSuffix) && !std::ranges::contains(wanted, it->path())) DeleteFileW(it->path().c_str());
}

std::string with_beam_lines(std::string actions, std::string_view lines) {
    const std::string newline = actions.contains("\r\n") ? "\r\n" : "\n";
    if (const size_t start = actions.find(kStart); start != std::string::npos) {
        size_t end = actions.find(kEnd, start);
        // Without its end, only the first line is known to be ours.
        end = end == std::string::npos ? start + kStart.size() : end + kEnd.size();
        end = std::min(actions.size(), actions.find('\n', end) == std::string::npos ? actions.size() : actions.find('\n', end) + 1);
        actions.erase(start, end - start);
        // And the empty line that was put before them.
        if (std::string_view(actions).substr(0, start).ends_with(newline + newline)) actions.erase(start - newline.size(), newline.size());
    }
    if (lines.empty()) return actions;
    if (!actions.empty()) actions += actions.ends_with('\n') ? newline : newline + newline;
    std::string block = std::string(kStart) + "\n" + std::string(lines) + std::string(kEnd) + "\n";
    for (const char c : block) c == '\n' ? actions += newline : actions += c;
    return actions;
}

bool update_filey(const fs::path& folder, const std::wstring& program, const std::vector<std::string>& peers, bool on) {
    std::error_code error;
    if (!fs::is_directory(folder, error)) return true;
    fs::path path = folder / L"Actions" / L"Actions.conf";
    if (const fs::path real = fs::canonical(path, error); !error) path = real;  // A linked file stays a link.
    const std::optional<std::string> before = read_all(path);
    if (!before && (!on || fs::exists(path, error))) return !on;

    std::string lines;
    const auto add = [&](const std::string& name, const std::string& about, const std::string& arguments) {
        lines += "[" + name + "]\nfiles = * folder\nabout = " + about + "\nrun   = \"" + to_utf8(program) + "\" " + arguments + " {files}\n\n";
    };
    if (on) {
        for (const std::string& peer : peers)
            if (safe_relative_path(peer)) add("Send to " + peer, "Straight to that PC, with beam.", "--send \"" + peer + "\"");
        add("Send with a link", "Copies a download link for anyone. It works while beam runs.", "--link");
        lines.pop_back();
    }
    const std::string after = with_beam_lines(before.value_or(""), lines);
    if (after == before) return true;
    fs::create_directories(path.parent_path(), error);
    return write_all(path, after);
}

}  // namespace beam
