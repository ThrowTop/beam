// beam's app: the network, an icon in the notification area and, while it is open, the window.
//
//   beam [--home <folder>] [--background] [--send <name> <path>... | --link <path>...]
//
// Windows starts it as "beam --verb" for a click in the right-click menu (menus.h).
// It also starts itself for work that loads Explorer's libraries, which must not stay in memory:
// --menus, --open <folder>, --recycle <list>, --choose and --update.
//
// "beam --register" puts it into the Start menu and the list of installed apps, "--register off" takes it out. Uninstalling it there starts
// "beam --unregister", which takes everything of beam out of Windows.

#include <windows.h>

#include <ole2.h>

#include <algorithm>
#include <cstdlib>
#include <memory>

#include "app.h"
#include "install.h"
#include "menus.h"
#include "model.h"
#include "tray.h"
#include "update.h"
#include "window.h"

using namespace beam;
using shell::Request;

namespace {

// Two at once must not mix their entries. Ends with the program.
void wait_for_turn() { WaitForSingleObject(CreateMutexW(nullptr, FALSE, L"Local\\beam-menus"), 10000); }

void write_menus(const std::filesystem::path& home, bool test) {
    std::string error;
    if (const auto config = Config::open(home, error)) {
        update_menu(shell::program(), config->peers(), config->menu(), test ? home : std::filesystem::path());
        if (!test) remove_old_menus();
    }
    remove_old_program(shell::program());
    // beam may have moved, or be a new version.
    if (!test && shell::starts_at_sign_in()) shell::set_starts_at_sign_in(true);
    const std::filesystem::path test_home = test ? home : std::filesystem::path();
    if (is_registered(test_home)) set_registered(shell::program(), true, test_home);
}

// The programs, the settings and the received files stay: they are the user's to delete.
int unregister(const std::filesystem::path& home, bool test) {
    std::string error;
    std::optional<Config> config = Config::open(home, error);
    bool ok = config && shell::quit_running(to_code(config->public_key()).substr(0, 16));
    if (ok) {
        config->reload();
        config->set_menu(false);  // Or the next start would put it back.
        ok = config->save();
    }
    if (ok) {
        if (!test) shell::set_starts_at_sign_in(false);
        wait_for_turn();
        write_menus(home, test);
        ok = set_registered(shell::program(), false, test ? home : std::filesystem::path());
    }
    if (test) return ok ? 0 : 1;
    if (ok) {
        shell::show_message("beam is no longer part of Windows. To delete it too, delete this file:\n\n" +
                            to_utf8(shell::program()) +
                            "\n\nYour pairings and settings are in:\n\n" + to_utf8(home.native()));
    } else {
        shell::show_error("beam could not be taken out of Windows. " + error);
    }
    return ok ? 0 : 1;
}

}  // namespace

int beam::app_main(const std::vector<std::string>& arguments) {
    if (DWORD ids[2]; GetConsoleProcessList(ids, 2) == 1) FreeConsole();  // Before Windows 11 24H2: opened just for beam.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::filesystem::path home = default_home();
    bool test = false, background = false, clicked = false;
    Request request;
    const auto rest = [&](size_t i) { return std::vector<std::string>(arguments.begin() + long(i), arguments.end()); };
    std::string choose;
    HWND owner = nullptr;
    for (size_t i = 0; i < arguments.size(); ++i) {
        if (arguments[i] == "--home" && i + 1 < arguments.size()) {
            home = to_wide(arguments[++i]);
            test = true;
        } else if (arguments[i] == "--background") {
            background = true;
        } else if (arguments[i] == "--verb") {
            clicked = true;
        } else if (arguments[i] == "--link") {
            request = {Request::Kind::Link, "", rest(i + 1)};
            break;
        } else if (arguments[i] == "--send" && i + 1 < arguments.size()) {
            request = {Request::Kind::Send, arguments[i + 1], rest(i + 2)};
            break;
        } else if (arguments[i] == "--recycle" && i + 1 < arguments.size()) {
            shell::do_recycle(arguments[i + 1]);
            return 0;
        } else if (arguments[i] == "--update") {
            std::string error;
            const auto config = Config::open(home, error);
            if (!config) return 1;
            // A test takes releases from its own folder.
            const UpdateResult result = update(shell::program(), BEAM_VERSION,
                                               test ? home / L"releases" : std::filesystem::path());
            Request done{Request::Kind::Updated, result.version, {}};
            if (!result.problem.empty()) done.paths.push_back(result.problem);
            shell::hand_over(to_code(config->public_key()).substr(0, 16), done);
            return 0;
        } else if (arguments[i] == "--register" || arguments[i] == "--unregister") {
            if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
            const bool on = i + 1 >= arguments.size() || arguments[i + 1] != "off";
            if (arguments[i] == "--register") wait_for_turn();
            const int result = arguments[i] == "--unregister" ? unregister(home, test)
                               : set_registered(shell::program(), on, test ? home : std::filesystem::path()) ? 0 : 1;
            CoUninitialize();
            return result;
        } else if (arguments[i] == "--menus" || arguments[i] == "--open") {
            if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
            if (arguments[i] == "--menus") {
                wait_for_turn();
                write_menus(home, test);
            } else if (i + 1 < arguments.size()) shell::do_open_folder(arguments[i + 1]);
            CoUninitialize();
            return 0;
        } else if (arguments[i] == "--choose" && i + 4 < arguments.size()) {
            choose = arguments[i + 1];
            request.kind = Request::Kind(std::atoi(arguments[i + 2].c_str()));
            owner = reinterpret_cast<HWND>(uintptr_t(std::strtoull(arguments[i + 3].c_str(), nullptr, 10)));
            request.peer = arguments[i + 4];
            break;
        }
    }

    std::string error;
    std::optional<Config> config = Config::open(home, error);
    if (!config) {
        shell::show_error(error);
        return 1;
    }
    const std::string name = to_code(config->public_key()).substr(0, 16);
    if (clicked) {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
        const std::optional<Request> click = take_click(test);
        CoUninitialize();
        if (!click) return 0;
        request = *click;
        if (request.kind == Request::Kind::Send) {
            const auto peer = std::ranges::find_if(config->peers(), [&](const Peer& one) { return to_code(one.key).starts_with(request.peer); });
            if (peer == config->peers().end()) return 0;  // Removed since.
            request.peer = peer->name;
        }
    }
    if (!choose.empty()) {
        if (FAILED(OleInitialize(nullptr))) return 1;
        request.paths = shell::choose(choose == "folder", owner);
        if (!request.paths.empty()) shell::hand_over(name, request);
        OleUninitialize();
        return 0;
    }
    // From a terminal: the terminal must not wait for the app, nor end it.
    if (DWORD ids[2]; !test && GetConsoleProcessList(ids, 2) > 0) {
        shell::run_self(arguments);
        return 0;
    }
    if (!shell::become_only_instance(name, request)) return 0;

    shell::start_posting();
    Model model;
    Window window(model, test);
    std::unique_ptr<Tray> tray;
    model.on_change = [&] {
        if (tray) tray->set_tip(model.reachable ? L"beam" : L"beam: connecting");
        window.refresh();
    };
    model.on_ask = [&] { window.show(); };
    model.on_joined = [&] { window.go(Page::Main); };
    model.on_notify = [&](const std::string& title, const std::string& text, std::function<void()> on_click) {
        tray->notify(title, text, std::move(on_click));
    };
    model.watching = [&] { return window.in_front(); };
    tray = std::make_unique<Tray>([&] { window.show_or_minimize(); }, [&]() -> std::vector<MenuItem> {
        return {{L"Open beam", [&] { window.show(); }},
                {L"Received files", [&] { shell::open_folder(model.folder()); }},
                {L"Add a PC with a code…", [&] {
                     window.show();
                     window.go(Page::Code);
                 }},
                {},
                {L"Settings…", [&] {
                     window.show();
                     window.go(Page::Settings);
                 }},
                {},
                {L"Quit beam", [] { PostQuitMessage(0); }}};
    }, [] { PostQuitMessage(0); });
    if (!model.start(std::move(*config), test, error)) {
        shell::show_error(error);
        return 1;
    }
    const auto take = [&](const Request& next) {
        if (next.kind == Request::Kind::Quit) return PostQuitMessage(0);
        if (next.kind == Request::Kind::Updated) return model.updated(next.peer, next.paths.empty() ? "" : next.paths.front());
        if (next.kind != Request::Kind::Folder) window.show();
        model.handle(next);
    };
    shell::listen(name, [&](Request next) { shell::post([&, next = std::move(next)] { take(next); }); });
    if (!background) take(request);

    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (window.take(message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    shell::stop_listening(name);
    window.close();
    tray.reset();
    model.stop();
    if (model.restart) shell::run_self(test ? std::vector<std::string>{"--home", to_utf8(home.native())} : std::vector<std::string>{});
    return 0;
}
