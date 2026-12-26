// Names from another PC must never reach outside the receive folder; settings survive a restart;
// files dropped on the window arrive; Filey's actions keep what beam did not write.

#include <windows.h>

#include <ole2.h>
#include <shlobj.h>

#include <sodium.h>

#include <cstdio>

#include "app/drop.h"
#include "app/menus.h"
#include "config.h"
#include "discovery.h"
#include "files.h"
#include "folder_files.h"
#include "update.h"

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
        config->set_menu(false);
        config->set_updates(false);
        config->set_ssh(other, true);
        config->pair({key, "new name"});
        const std::array<uint8_t, 16> number{1, 2, 3};
        const beam::FolderCode code = config->code_for(number, L"D:/my photos");
        check(code.name == "my photos" && beam::folder_code(beam::to_text(code)) == code, "folder code round trip");
        check(code.key != config->code_for({9}, L"D:/my photos").key && code.key != config->public_key(), "a new number makes a new code");
        const std::string text = beam::to_text(code);
        check(!beam::folder_code(text.substr(0, 97)) && !beam::folder_code(text + "/x") && !beam::folder_code(text.substr(0, 97) + "..") && !beam::folder_code("x" + text), "bad folder codes");
        config->folders = {{true, true, number, code, L"D:/my photos"}, {false, false, {}, code, L"D:/copy | of it"}};
        check(config->save(), "save");
        const auto again = beam::Config::open(home, error);
        check(again && again->name() == "b\xc3\xa5t" && !again->visible() && !again->notify() && !again->menu() && !again->updates(), "settings after a restart");
        check(again && again->folder_for(key) == L"D:/from laptop" && again->folder_for(other) == L"D:/all", "folders after a restart");
        check(again && again->folders == config->folders, "shared folders after a restart");
        check(again && again->peers() == config->peers(), "PCs after a restart");
        check(again && !again->find(key)->ssh && again->find(other)->ssh, "only the allowed PC may use SSH");
        config->pair({key, "desk"});
        check(!config->find("desk")->ssh, "another PC with the same name may not");
    } else {
        check(false, error.c_str());
    }
    {
        const auto root = home / "shared";
        std::filesystem::create_directories(root / ".beam");
        beam::write_all(root / ".beam" / "copy.txt", "3 5 a.txt\n4 6 B.txt\nx y z\n1 1 ../out\n5 7 A.TXT\n- b.txt\n9 9 cut off");
        const auto record = beam::Record::load(root);
        check(record.files().size() == 1 && record.find(beam::name_key("a.txt")) == beam::FileInfo{5, 7}, "a record with broken lines");
        beam::write_all(root / "a.txt", "12345");
        const beam::Entry shared{"a.txt", *beam::file_info(root / "a.txt")};
        const auto key = beam::name_key("a.txt");
        check(beam::make_plan(root, {{key, shared, {}}}, true).same.size() == 1, "the same file");
        check(beam::make_plan(root, {{key, {}, shared}}, true).removed.size() == 1, "deleted there, unchanged here");
        check(beam::make_plan(root, {{key, {}, shared}}, false).removed.empty(), "an incomplete list deletes nothing");
        check(beam::make_plan(root, {{key, {}, beam::Entry{"a.txt", {5, 1}}}}, true).removed.empty(), "deleted there, changed here");
    }
    {
        const auto filey = home / "Filey", actions = filey / "Actions" / "Actions.conf";
        const std::string own = "# mine\r\n[Cut]\r\nfiles = mp4\r\nrun = cut.exe {file}\r\n";
        std::filesystem::create_directories(actions.parent_path());
        beam::write_all(actions, own);
        const std::string lines = "\r\n# beam: these lines are beam's own; turn them off in its Settings.\r\n[Send to laptop]\r\nrun = x\r\n# beam: end\r\n";
        beam::write_all(actions, own + lines + "\r\n[After]\r\nfiles = *\r\nrun = x\r\n");
        beam::remove_old_filey(filey);
        check(beam::read_all(actions) == own + "\r\n[After]\r\nfiles = *\r\nrun = x\r\n", "Filey: only beam's lines are taken out");
        beam::remove_old_filey(filey);
        beam::remove_old_filey(home / "none");
        check(beam::read_all(actions) == own + "\r\n[After]\r\nfiles = *\r\nrun = x\r\n" && !std::filesystem::exists(home / "none"), "Filey: nothing to take out");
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
    {
        // Updates, from a folder and with a key of its own.
        const auto place = home / L"releases", folder = home / L"program", parts = home / L"parts";
        for (const auto& one : {place, folder, parts}) std::filesystem::create_directories(one);
        beam::Key release_key;
        std::array<uint8_t, crypto_sign_SECRETKEYBYTES> secret;
        crypto_sign_keypair(release_key.data(), secret.data());
        const auto sign = [&](const std::string& line) {
            std::array<uint8_t, crypto_sign_BYTES> signature;
            crypto_sign_detached(signature.data(), nullptr, reinterpret_cast<const uint8_t*>(line.data()), line.size(), secret.data());
            std::string hex(signature.size() * 2 + 1, '\0');
            sodium_bin2hex(hex.data(), hex.size(), signature.data(), signature.size());
            hex.back() = '\n';
            return line + "\n" + hex;
        };
        const std::string zeros(64, '0');
        check(beam::read_release(sign("beam-update 1.2.3 9 " + zeros), release_key).has_value(), "a signed release");
        check(!beam::read_release(sign("beam-update 1.2.3 9 " + zeros), key), "a release signed by somebody else");
        std::string changed = sign("beam-update 1.2.3 9 " + zeros);
        changed[12] = '9';
        check(!beam::read_release(changed, release_key), "a release changed after signing");
        for (const char* line : {"", "beam-update", "beam-update 1.2 9 ", "beam-update 1.2.3.4 9 ", "beam-update 1.-2.3 9 ", "beam-update 1.2.3 -9 ",
                                 "beam-update 1.2.3 99999999999999999999 ", "beam-update 1.2.3 999999999 ", "beam-update 1.2.3  ", "beam 1.2.3 9 "})
            check(!beam::read_release(sign(line + zeros), release_key), line);
        for (const char* text : {"", "\n", "beam-update 1.2.3 9", "beam-update 1.2.3 9\n12", "beam-update 1.2.3 9\nxx\n"})
            check(!beam::read_release(text, release_key), "a release without a signature");

        for (const wchar_t* file : {L"beam.exe", L"beam-app.exe", L"LICENSES.txt"}) {
            beam::write_all(parts / file, "new");
            beam::write_all(folder / file, "old");
        }
        const std::wstring zip = (place / L"beam-1.2.3-windows-x64.zip").native();
        _wsystem((L"%SystemRoot%\\System32\\tar.exe -a -cf \"" + zip + L"\" -C \"" + parts.native() + L"\" beam.exe beam-app.exe LICENSES.txt").c_str());
        const auto info = beam::file_info(zip);
        const auto hash = info ? beam::hash_prefix(zip, info->size) : std::nullopt;
        check(hash.has_value(), "a zip for the update");
        const std::string good = sign("beam-update 1.2.3 " + std::to_string(info ? info->size : 0) + " " + beam::to_code(hash.value_or(beam::Hash{})));
        const beam::UpdateSource source{place.native(), release_key};
        const auto in_folder = [&](const wchar_t* file) { return beam::read_all(folder / file).value_or(""); };
        const auto files = [&] { return std::distance(std::filesystem::directory_iterator(folder), {}); };

        beam::write_all(place / L"update.txt", sign("beam-update 1.2.3 " + std::to_string(info ? info->size : 0) + " " + zeros));
        auto result = beam::update(folder, "1.2.2", source);
        check(!result.problem.empty() && result.version == "1.2.2" && in_folder(L"beam.exe") == "old" && files() == 3, "a zip that is not the signed one");
        beam::write_all(place / L"update.txt", good);
        result = beam::update(folder, "1.2.2", {place.native(), key});
        check(!result.problem.empty() && in_folder(L"beam.exe") == "old", "an update signed by somebody else");
        for (const char* version : {"1.2.3", "1.3.0", "2.0.0"}) {
            result = beam::update(folder, version, source);
            check(result.problem.empty() && result.version == version && in_folder(L"beam.exe") == "old", "nothing newer");
        }
        {
            // One of them cannot be replaced: nothing changes.
            const HANDLE held = CreateFileW((folder / L"LICENSES.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            result = beam::update(folder, "1.2.2", source);
            CloseHandle(held);
            check(!result.problem.empty() && in_folder(L"beam.exe") == "old" && in_folder(L"beam-app.exe") == "old" && files() == 3, "all files or none");
        }
        // A program that runs is replaced too.
        wchar_t windows[MAX_PATH];
        GetSystemDirectoryW(windows, MAX_PATH);
        CopyFileW((std::filesystem::path(windows) / L"ping.exe").c_str(), (folder / L"beam-app.exe").c_str(), FALSE);
        std::wstring line = L"\"" + (folder / L"beam-app.exe").native() + L"\" -n 60 127.0.0.1";
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        PROCESS_INFORMATION running{};
        check(CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &running), "a running program");
        result = beam::update(folder, "1.2.2", source);
        check(result.problem.empty() && result.version == "1.2.3" && in_folder(L"beam.exe") == "new" && in_folder(L"beam-app.exe") == "new" && files() == 6, "an update");
        beam::remove_old_programs(folder);
        check(files() == 4, "the running program stays");
        TerminateProcess(running.hProcess, 0);
        WaitForSingleObject(running.hProcess, 5000);
        CloseHandle(running.hThread);
        CloseHandle(running.hProcess);
        beam::remove_old_programs(folder);
        check(files() == 3, "nothing is left behind");
    }
    std::filesystem::remove_all(home);
    std::printf("%s\n", failures ? "files: failed" : "files: passed");
    return failures != 0;
}
