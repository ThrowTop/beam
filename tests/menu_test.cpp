// beam's right-click menu as Explorer and Filey use it: asks Windows for the menu of three files and a click on each of
// beam's entries, and takes what the clicked beam-app hands over. No window opens and no network is used.
//
//   beam-menu-test <beam-app.exe> <empty work folder>
//   beam-menu-test --show <path>...                       the installed beam's entries for these files

#include <windows.h>

#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <mutex>

#include "app/install.h"
#include "app/menus.h"
#include "app/shell.h"
#include "config.h"
#include "files.h"

using Microsoft::WRL::ComPtr;
using beam::shell::Request;

namespace {

struct Menu {
    ComPtr<IContextMenu> menu;
    HMENU items = nullptr;
    std::vector<std::pair<std::wstring, UINT>> beam;  // Text and command
    int found = 0;
    ~Menu() { DestroyMenu(items); }
};

std::wstring text_at(HMENU menu, int i) {
    wchar_t text[200] = L"";
    GetMenuStringW(menu, UINT(i), text, 200, MF_BYPOSITION);
    return text;
}

void open_menu(Menu& menu, const std::vector<std::filesystem::path>& files, const wchar_t* name = L"Beam test") {
    std::vector<PIDLIST_ABSOLUTE> ids;
    for (const auto& file : files) ids.push_back(ILCreateFromPathW(file.c_str()));
    ComPtr<IShellItemArray> array;
    SHCreateShellItemArrayFromIDLists(UINT(ids.size()), const_cast<PCIDLIST_ABSOLUTE*>(ids.data()), array.GetAddressOf());
    for (const PIDLIST_ABSOLUTE id : ids) ILFree(id);
    if (!array || FAILED(array->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(menu.menu.GetAddressOf())))) return;
    menu.items = CreatePopupMenu();
    menu.menu->QueryContextMenu(menu.items, 0, 1, 0x7fff, CMF_NORMAL);
    for (int i = 0; i < GetMenuItemCount(menu.items); ++i) {
        const HMENU inner = GetSubMenu(menu.items, i);
        if (!inner || text_at(menu.items, i) != name) continue;
        ++menu.found;
        ComPtr<IContextMenu2> two;
        if (SUCCEEDED(menu.menu.As(&two))) two->HandleMenuMsg(WM_INITMENUPOPUP, WPARAM(inner), MAKELPARAM(i, FALSE));
        for (int k = 0; k < GetMenuItemCount(inner); ++k)
            if (const UINT id = GetMenuItemID(inner, k); id && id != UINT(-1)) menu.beam.push_back({text_at(inner, k), id});
    }
}

}  // namespace

int wmain(int count, wchar_t** arguments) {
    if (count < 3 || FAILED(OleInitialize(nullptr))) return 2;
    if (std::wstring_view(arguments[1]) == L"--show") {
        Menu menu;
        open_menu(menu, {arguments + 2, arguments + count}, L"Beam");
        std::printf("%d item(s) called Beam\n", menu.found);
        for (const auto& [text, id] : menu.beam) std::printf("    %ls\n", text.c_str());
        std::fflush(stdout);
        ExitProcess(0);
    }
    const std::wstring program = std::filesystem::absolute(arguments[1]).make_preferred().native();
    const std::filesystem::path home = std::filesystem::absolute(arguments[2]).make_preferred();
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
        failures += !ok;
    };

    std::string error;
    auto config = beam::Config::open(home, error);
    if (!config) return 2;
    config->pair({beam::Key{1}, "laptop"});
    config->pair({beam::Key{2}, "R&D"});
    config->save();
    std::vector<std::filesystem::path> files;
    std::vector<std::string> names;
    for (const wchar_t* name : {L"a b.beam-test", L"\u65e5.beam-test", L"c.beam-test"}) {
        files.push_back(home / name);
        names.push_back(beam::to_utf8(files.back().native()));
        beam::write_all(files.back(), "x");
    }
    std::ranges::sort(names);

    // In the running app's place.
    std::mutex mutex;
    std::condition_variable arrived;
    std::vector<Request> requests;
    const std::string name = beam::to_code(config->public_key()).substr(0, 16);
    beam::shell::become_only_instance(name, {});
    beam::shell::listen(name, [&](Request request) {
        const std::lock_guard lock(mutex);
        requests.push_back(std::move(request));
        arrived.notify_all();
    });

    check(beam::update_menu(program, config->peers(), true, home), "the menu is written");
    {
        Menu menu;
        open_menu(menu, files);
        check(menu.found == 1, "one item called Beam test");
        check(menu.beam.size() == 3 && menu.beam[0].first == L"laptop" && menu.beam[1].first == L"R&&D" && menu.beam[2].first == L"Anyone, with a link",
              "in it, both PCs and a link");
        for (size_t i = 0; i < menu.beam.size(); ++i) {
            CMINVOKECOMMANDINFOEX click{};
            click.cbSize = sizeof click;
            click.fMask = CMIC_MASK_UNICODE;
            click.lpVerb = MAKEINTRESOURCEA(menu.beam[i].second - 1);
            click.lpVerbW = MAKEINTRESOURCEW(menu.beam[i].second - 1);
            click.nShow = SW_SHOWNORMAL;
            const DWORD start = GetTickCount();
            const HRESULT result = menu.menu->InvokeCommand(reinterpret_cast<CMINVOKECOMMANDINFO*>(&click));
            // Windows may do it on a thread that needs our messages.
            while (GetTickCount() - start < 10000) {
                MSG message;
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
                std::unique_lock lock(mutex);
                if (arrived.wait_for(lock, std::chrono::milliseconds(20), [&] { return requests.size() > i; })) break;
            }
            const std::lock_guard lock(mutex);
            if (requests.size() <= i) {
                std::printf("FAILED: nothing arrived for entry %zu (%08lx)\n", i, static_cast<unsigned long>(result));
                ++failures;
                break;
            }
            Request& got = requests[i];
            std::ranges::sort(got.paths);
            check(got.paths == names, "all three files, once");
            check(i == 2 ? got.kind == Request::Kind::Link : got.kind == Request::Kind::Send && got.peer == config->peers()[i].name, "the right place");
            std::printf("    after %lu ms\n", GetTickCount() - start);
        }
    }
    check(beam::update_menu(program, {}, false, home), "the menu is taken out");
    Menu menu;
    open_menu(menu, files);
    check(menu.found == 0, "no item left");

    // As an installed app, with settings of its own: uninstalling would first end the app that this test plays.
    const std::filesystem::path other = home / L"other home";
    const auto run = [&](const std::wstring& what) {
        std::wstring line = L"\"" + program + L"\" --home \"" + other.native() + L"\" " + what;
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        PROCESS_INFORMATION process{};
        DWORD result = 1;
        if (!CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) return false;
        WaitForSingleObject(process.hProcess, 20000);
        GetExitCodeProcess(process.hProcess, &result);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return result == 0;
    };
    std::filesystem::create_directories(other);
    check(run(L"--register") && beam::is_registered(other), "beam is in the list of installed apps");
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    wchar_t target[MAX_PATH] = L"";
    CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()));
    check(link && SUCCEEDED(link.As(&file)) && SUCCEEDED(file->Load((other / L"beam test.lnk").c_str(), STGM_READ)) &&
              SUCCEEDED(link->GetPath(target, MAX_PATH, nullptr, 0)) && target == program,
          "its shortcut starts it");
    check(run(L"--unregister") && !beam::is_registered(other) && !std::filesystem::exists(other / L"beam test.lnk"), "uninstalling takes both out");
    config = beam::Config::open(other, error);
    check(config && !config->menu(), "and the right-click menu stays off");
    std::fflush(stdout);
    ExitProcess(failures ? 1 : 0);
}
