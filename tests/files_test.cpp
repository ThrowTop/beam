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
#include "report.h"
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

    const auto home = std::filesystem::canonical(std::filesystem::temp_directory_path()) / ("beam-files-test-" + beam::to_code(key).substr(0, 8));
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
        config->set_clipboard(key, true);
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
        check(again && again->find(key)->clipboard && !again->find(other)->clipboard, "the clipboard is shared with one PC only");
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
        // Updates, from a folder.
        const auto place = home / L"releases", folder = home / L"program", program = folder / L"beam (1).exe";
        const auto version = place / L"v1.2.3";
        for (const auto& one : {version, folder}) std::filesystem::create_directories(one);
        check(beam::version_in("https://github.com/ThrowTop/beam/releases/download/v1.20.3/beam.exe") == std::array{1, 20, 3}, "a release");
        for (const char* text : {"", "/beam.exe", "/v/beam.exe", "/v1.2/beam.exe", "/v1.2.3.4/beam.exe", "/v1.-2.3/beam.exe", "/v1.2.99999999999/beam.exe",
                                 "/v1.2.3", "/v1.2.3/beam.exe?x", "/v1.2.3/other.exe", "1.2.3/beam.exe", "/v 1.2.3/beam.exe"})
            check(!beam::version_in(text), text);

        const auto now = [&] { return beam::read_all(program).value_or(""); };
        const auto files = [&] { return std::distance(std::filesystem::directory_iterator(folder), {}); };
        beam::write_all(program, "old");
        auto result = beam::update(program, "1.2.2", place);
        check(!result.problem.empty() && result.version == "1.2.2" && now() == "old" && files() == 1, "a release without beam.exe");
        beam::write_all(version / L"beam.exe", "new");
        for (const char* same : {"1.2.3", "1.3.0", "2.0.0"}) {
            result = beam::update(program, same, place);
            check(result.problem.empty() && result.version == same && now() == "old", "nothing newer");
        }
        {
            const HANDLE held = CreateFileW(program.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            result = beam::update(program, "1.2.2", place);
            CloseHandle(held);
            check(!result.problem.empty() && now() == "old" && files() == 1, "a program that cannot be replaced");
        }
        // One that runs can.
        wchar_t windows[MAX_PATH];
        GetSystemDirectoryW(windows, MAX_PATH);
        CopyFileW((std::filesystem::path(windows) / L"ping.exe").c_str(), program.c_str(), FALSE);
        std::wstring line = L"\"" + program.native() + L"\" -n 60 127.0.0.1";
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        PROCESS_INFORMATION running{};
        check(CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &running), "a running program");
        result = beam::update(program, "1.2.2", place);
        check(result.problem.empty() && result.version == "1.2.3" && now() == "new" && files() == 2, "an update");
        beam::remove_old_program(program);
        check(files() == 2, "the running program stays");
        result = beam::update(program, "1.2.2", place);
        check(result.problem.empty() && now() == "new" && files() == 3, "a second update while the first program still runs");
        TerminateProcess(running.hProcess, 0);
        WaitForSingleObject(running.hProcess, 5000);
        CloseHandle(running.hThread);
        CloseHandle(running.hProcess);
        beam::remove_old_program(program);
        check(files() == 1, "nothing is left behind");
    }
    {
        // --json. A whole send: one file continues, one is there already, one fails halfway, one is lost and comes back.
        using Kind = beam::Event::Kind;
        std::vector<std::string> lines;
        const auto print = [&](const std::string& line) { lines.push_back(line); };
        const auto last = [&] { return lines.empty() ? "" : lines.back(); };
        beam::SendReport report("lap\"top\\", {{{}, "a", 1000}, {{}, "b", 500}, {{}, "c", 300}, {{}, "d", 200}}, 1, print);
        uint64_t now = 100000;
        const auto tell = [&](Kind kind, const char* file = "", uint64_t done = 0, uint64_t size = 0, const char* text = "") {
            beam::Event event{};
            event.kind = kind, event.file = file, event.done = done, event.size = size, event.text = text;
            report.show(event, now);
        };
        tell(Kind::Connecting);
        check(last() == R"({"event":"connecting","peer":"lap\"top\\"})", "json: connecting, quotes and backslashes");
        tell(Kind::Connecting, "", 0, 0, "not online");
        check(last() == R"({"event":"connecting","peer":"lap\"top\\","problem":"not online"})", "json: a failed attempt");
        tell(Kind::Connected);
        tell(Kind::FileStarted, "a", 400, 1000);
        check(last() == R"({"event":"progress","file":"a","done":400,"total":2000,"files":0,"total_files":5,"speed":0})", "json: what was there counts");
        const size_t before = lines.size();
        for (int i = 0; i < 100; ++i) now += 10, tell(Kind::FileArrived, "a", 400 + 5 * uint64_t(i + 1), 1000);
        check(lines.size() - before == 5, "json: five progress lines a second");
        check(last() == R"({"event":"progress","file":"a","done":900,"total":2000,"files":0,"total_files":5,"speed":500})", "json: speed without what was there");
        tell(Kind::FileDone, "a", 1000, 1000);
        tell(Kind::FileSkipped, "b", 0, 500);
        tell(Kind::FileStarted, "c", 0, 300);
        now += 1000;
        tell(Kind::FileFailed, "c", 100, 300, "\xff\xe6\x97\xa5\n");
        check(lines[lines.size() - 2] == "{\"event\":\"failed\",\"file\":\"c\",\"problem\":\"\xef\xbf\xbd\xe6\x97\xa5\\n\"}", "json: text that is not UTF-8");
        tell(Kind::FileStarted, "d", 0, 200);
        now += 1000;
        tell(Kind::FileArrived, "d", 150, 200);
        tell(Kind::Connecting, "", 0, 0, "the connection was lost");
        tell(Kind::Connected);
        now += 1000;
        tell(Kind::FileStarted, "d", 50, 200);
        check(last().contains(R"("done":1950,"total":2000,"files":2)"), "json: progress does not go back");
        tell(Kind::FileDone, "d", 260, 260);  // It grew.
        tell(Kind::SendFinished);
        check(lines[lines.size() - 2].contains(R"("done":2060,"total":2060,"files":3,"total_files":5)"), "json: the last progress");
        check(last() == R"({"event":"finished","sent":2,"skipped":1,"failed":2})", "json: finished");
        check(beam::failed_line("\\\\?\\C:\\a: Access: denied") == R"({"event":"failed","file":"C:\\a","problem":"Access: denied"})", "json: a file that cannot be read");

        using State = beam::ShareState::Receiver::State;
        using Status = beam::ShareState::Status;
        lines.clear();
        beam::LinkReport link(print);
        link.show({Status::Ready, {}});
        link.show({Status::Ready, {{State::Looking, 1}, {State::Receiving, 2, 10, 20, 5.5}}});
        link.show({Status::Connecting, {{State::Receiving, 2, 10, 20, 5.5}}});
        link.show({Status::Refused, {{State::Done, 2, 20, 20, 5.5}}});
        check(lines == std::vector<std::string>{
            R"({"event":"ready"})",
            R"({"event":"receiver","number":1,"state":"looking","done":0,"total":0,"speed":0})",
            R"({"event":"receiver","number":2,"state":"receiving","done":10,"total":20,"speed":5})",
            R"({"event":"reconnecting"})",
            R"({"event":"receiver","number":1,"state":"left","done":0,"total":0,"speed":0})",
            R"({"event":"error","problem":"the server refused the link"})",
            R"({"event":"receiver","number":2,"state":"done","done":20,"total":20,"speed":0})"}, "json: a link");
    }
    std::filesystem::remove_all(home);
    std::printf("%s\n", failures ? "files: failed" : "files: passed");
    return failures != 0;
}
