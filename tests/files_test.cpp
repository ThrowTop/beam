// Names from another PC must never reach outside the receive folder; settings survive a restart;
// files dropped on the window arrive; Filey's actions keep what beam did not write.

#include <windows.h>

#include <ole2.h>
#include <shlobj.h>

#include <cstdio>

#include "app/drop.h"
#include "app/menus.h"
#include "config.h"
#include "discovery.h"
#include "files.h"

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        if (!ok) std::printf("FAILED: %s\n", what), ++failures;
    };
    for (const char* name : {"", ".", "..", "../a", "a/../b", "a/..", "/a", "a/", "a//b", "C:/a", "C:a", "a:stream", "a\\b",
                             "\\\\server\\share", "nul", "NUL.txt", "a/con", "com1", "LPT9.log", "COM\xc2\xb9", "a.", "a ", "a\tb",
                             "a?", "a*", "nul .txt", ".beam/x", ".BEAM", "CONIN$", "\xff\xfe"})
        check(!beam::safe_relative_path(name), name);
    for (const char* name : {"a", "a.txt", "photos/a b.jpg", ".config", "a..b", "com10", "console", "b\xc3\xa5t/\xe6\x97\xa5.txt", "x/.beam"})
        check(beam::safe_relative_path(name).has_value(), name);

    beam::Key key;
    for (size_t i = 0; i < key.size(); ++i) key[i] = uint8_t(i * 37);
    check(beam::from_code(beam::to_code(key)) == key, "code round trip");
    check(!beam::from_code("12"), "short code");
    check(!beam::from_code(std::string(63, 'a') + "g"), "bad digit");
    const beam::Key other{1};
    check(beam::pair_number(key, other).size() == 14, "pair number");
    check(beam::pair_number(key, other) == beam::pair_number(other, key), "pair number is the same on both PCs");
    check(beam::pair_number(key, other) != beam::pair_number(key, {}), "pair number depends on the keys");

    const auto home = std::filesystem::temp_directory_path() / ("beam-files-test-" + beam::to_code(key).substr(0, 8));
    std::filesystem::remove_all(home);
    std::string error;
    if (auto config = beam::Config::open(home, error)) {
        check(config->name() == beam::pc_name() && config->visible() && config->notify(), "first settings");
        config->pair({key, "laptop"});
        config->pair({other, "desk"});
        config->set_folder(L"D:/all");
        config->set_folder_for(key, L"D:/from laptop");
        check(!config->set_name("a/b") && !config->set_name(std::string(64, 'a')), "name other PCs refuse");
        check(config->set_name("b\xc3\xa5t"), "name");
        config->set_visible(false);
        config->set_notify(false);
        config->set_send_to(false);
        config->set_filey(true);
        config->pair({key, "new name"});
        check(config->save(), "save");
        const auto again = beam::Config::open(home, error);
        check(again && again->name() == "b\xc3\xa5t" && !again->visible() && !again->notify() && !again->send_to() && again->filey(), "settings after a restart");
        check(again && again->folder_for(key) == L"D:/from laptop" && again->folder_for(other) == L"D:/all", "folders after a restart");
        check(again && again->peers() == config->peers(), "PCs after a restart");
    } else {
        check(false, error.c_str());
    }
    {
        const auto filey = home / "Filey", actions = filey / "Actions" / "Actions.conf";
        const std::string own = "# mine\r\n[Cut]\r\nfiles = mp4\r\nrun = cut.exe {file}\r\n";
        std::filesystem::create_directories(actions.parent_path());
        beam::write_all(actions, own);
        check(beam::update_filey(filey, L"C:\\a b\\beam-app.exe", {"laptop", "desk"}, true), "Filey: write");
        const std::string first = beam::read_all(actions).value_or("");
        check(first.starts_with(own) && first.contains("[Send to laptop]\r\nfiles = * folder\r\n") &&
                  first.contains("run   = \"C:\\a b\\beam-app.exe\" --send \"laptop\" {files}\r\n") && first.contains("--link {files}"), "Filey: actions");
        beam::write_all(actions, first + "\r\n[After]\r\nfiles = *\r\nrun = x\r\n");
        beam::update_filey(filey, L"C:\\a b\\beam-app.exe", {"laptop"}, true);
        const std::string second = beam::read_all(actions).value_or("");
        check(second.starts_with(own) && second.contains("[After]") && !second.contains("desk") && second.contains("[Send to laptop]"), "Filey: a PC less");
        beam::update_filey(filey, L"C:\\a b\\beam-app.exe", {"laptop"}, true);
        check(beam::read_all(actions) == second, "Filey: the same again");
        beam::update_filey(filey, L"", {"laptop"}, false);
        check(beam::read_all(actions) == own + "\r\n[After]\r\nfiles = *\r\nrun = x\r\n", "Filey: taken out");
        check(beam::update_filey(home / "none", L"", {}, true) && !std::filesystem::exists(home / "none"), "Filey: not used");
    }
    if (SUCCEEDED(OleInitialize(nullptr))) {  // What a file manager's drag does, without a mouse.
        const HWND window = CreateWindowExW(0, L"STATIC", nullptr, WS_POPUP, 100, 100, 50, 50, nullptr, nullptr, nullptr, nullptr);
        std::vector<std::string> dropped;
        IDropTarget* target = beam::accept_drops(window, {.enter = [] {}, .over = [](POINT at) { return at.x < 25 ? "Send" : ""; }, .leave = [] {},
            .drop = [&](POINT, std::vector<std::string> paths) { dropped = std::move(paths); }});
        const std::vector<std::filesystem::path> files = {home / L"b\u00e5t & 1.txt", home / L"Filey"};
        beam::write_all(files[0], "x");
        std::vector<LPITEMIDLIST> ids;
        for (const auto& file : files) ids.push_back(ILCreateFromPathW(file.c_str()));
        IDataObject* data = nullptr;
        const LPITEMIDLIST parent = ILCreateFromPathW(home.c_str());
        std::vector<LPCITEMIDLIST> children;
        for (LPITEMIDLIST id : ids) children.push_back(ILFindLastID(id));
        SHCreateDataObject(parent, UINT(children.size()), children.data(), nullptr, IID_PPV_ARGS(&data));
        DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
        if (data) {
            target->DragEnter(data, 0, {140, 110}, &effect);
            check(effect == DROPEFFECT_NONE, "drop: beside a card");
            effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
            target->DragOver(0, {110, 110}, &effect);
            check(effect == DROPEFFECT_COPY, "drop: on a card");
            effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
            target->Drop(data, 0, {110, 110}, &effect);
            data->Release();
        }
        check(dropped.size() == 2 && beam::to_wide(dropped[0]) == files[0] && beam::to_wide(dropped[1]) == files[1], "drop: the files");
        for (LPITEMIDLIST id : ids) ILFree(id);
        ILFree(parent);
        beam::end_drops(window, target);
        DestroyWindow(window);
        OleUninitialize();
    } else {
        check(false, "OLE");
    }
    std::filesystem::remove_all(home);
    std::printf("%s\n", failures ? "files: failed" : "files: passed");
    return failures != 0;
}
