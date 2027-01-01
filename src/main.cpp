// The beam command line. Without a command, beam is the app: src/app/main.cpp.

#include <windows.h>

#include <shellapi.h>

#include <sodium.h>

#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <map>
#include <mutex>

#include "app/app.h"
#include "app/shell.h"
#include "config.h"
#include "discovery.h"
#include "folder_files.h"
#include "journal.h"
#include "node.h"
#include "report.h"
#include "tunnel.h"
#include "update.h"
#include "web_link.h"

using namespace beam;

namespace {

constexpr const char* kUsage = R"(beam: send files straight to your other PCs, on any network.

  beam                          the window
  beam code                     this PC's code for "beam pair"; the window has shorter ones
  beam nearby                   PCs running beam on this network, with their codes
  beam pair <code> <name>       allow a PC and give it a name (do this on both PCs)
  beam unpair <name>
  beam peers                    the paired PCs
  beam folder [path]            show or set where received files go
  beam receive                  receive from paired PCs until Ctrl+C
  beam send <name> <path>...    send files and folders
  beam verify <name> <path>...  compare files sent before with what that PC has
  beam link <path>...           a link that downloads them in any browser, until Ctrl+C
  beam share <folder>           let others keep a read-only copy of a folder, until Ctrl+C
  beam copy <code> <folder>     keep a copy of a shared folder there, until Ctrl+C
  beam allow-ssh <name> on|off  let that PC use this PC's SSH server
  beam register                 put the app into the Start menu and Windows' list of apps
  beam unregister               quit the app and take everything of beam out of Windows
  beam update                   get the newest version; it runs from the next start of the app
  beam diagnose [name]          what this network allows, whether that PC can be reached, and how the last transfers went
  beam ssh-pipe <name>          for ssh: -o ProxyCommand="beam ssh-pipe <name>"
  beam licenses                 of beam and the software in it

Add --home <folder> first to use another settings folder.

  beam send --wait ...          keep trying while the other PC is off
  beam send --json ...          for other programs: one JSON object per line. Also beam link --json
                                (github.com/ThrowTop/beam/blob/main/docs/json.md)
)";

// Prints events, and progress in place when the output is a terminal. Network thread only.
class Printer {
public:
    explicit Printer(std::function<std::string(const Key&)> name) : name_(std::move(name)) {
        DWORD mode;
        terminal_ = GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode);
    }

    void show(const Event& event) {
        using Kind = Event::Kind;
        const std::string peer = name_(event.peer);
        switch (event.kind) {
            case Kind::Listening: line("Ready."); break;
            case Kind::Refused: line("Refused a PC that is not paired: " + to_code(event.peer)); break;
            case Kind::Connecting:
                line(event.text.empty() ? "Connecting to " + peer + "..." : peer + ": " + event.text + ". Trying again...");
                break;
            case Kind::Connected: line((event.incoming ? "Connection from " : "Connected to ") + peer + "."); break;
            case Kind::FileChecking:
                line((event.verify ? "Comparing " : "Checking what arrived before of ") + event.file + " (" + size_text(double(event.done)) + ")");
                break;
            case Kind::FileStarted:
                transfers_[key(event)] = {GetTickCount64(), event.done, 0};
                line(event.file + " (" + size_text(double(event.size)) + ")" +
                     (event.done ? ", continuing at " + size_text(double(event.done)) : ""));
                break;
            case Kind::FileProgress: progress(event); break;
            case Kind::FileArrived: break;
            case Kind::FileDone: {
                if (event.verify) {
                    line("The same: " + event.file);
                    break;
                }
                const Transfer transfer = transfers_[key(event)];
                const double seconds = double(GetTickCount64() - transfer.started) / 1000;
                std::string text = "Done: " + (event.text.empty() ? event.file : display_path(event.text));
                if (seconds > 0) text += ", " + size_text(double(event.size - transfer.from) / seconds) + "/s";
                line(text);
                transfers_.erase(key(event));
                break;
            }
            case Kind::FileSkipped: line("Already there: " + event.file); break;
            case Kind::FileFailed: line("Failed: " + event.file + ": " + event.text); break;
            case Kind::FileLost: line("Interrupted: " + event.file + ": the connection was lost; it continues when the other PC reconnects"); break;
            case Kind::Summary: line("Connection: " + event.text + "."); break;
            case Kind::SendFinished: break;
            case Kind::Disconnected: break;
            case Kind::SendFailed: line((event.verify ? "Could not compare with " : "Could not send to ") + peer + ": " + event.text + "."); break;
        }
    }

private:
    struct Transfer {
        uint64_t started = 0;
        uint64_t from = 0;
        uint64_t shown = 0;
    };
    static std::pair<Key, std::string> key(const Event& event) { return {event.peer, event.file}; }
    static std::string display_path(std::string path) { return path.starts_with("\\\\?\\") ? path.substr(4) : path; }

    void progress(const Event& event) {
        if (!terminal_ || event.size == 0) return;
        Transfer& transfer = transfers_[key(event)];
        const uint64_t now = GetTickCount64();
        if (now - transfer.shown < 200) return;
        transfer.shown = now;
        const double seconds = double(now - transfer.started) / 1000;
        std::printf("\r%3.0f%%  %s/s          ", 100.0 * double(event.done) / double(event.size),
                    size_text(seconds > 0 ? double(event.done - transfer.from) / seconds : 0).c_str());
        std::fflush(stdout);
        in_place_ = true;
    }

    void line(const std::string& text) {
        std::printf("%s%s\n", in_place_ ? "\r                              \r" : "", text.c_str());
        std::fflush(stdout);
        in_place_ = false;
    }

    std::function<std::string(const Key&)> name_;
    std::map<std::pair<Key, std::string>, Transfer> transfers_;
    bool terminal_ = false;
    bool in_place_ = false;
};

struct Finished {
    std::mutex mutex;
    std::condition_variable changed;
    bool done = false;
    int exit_code = 0;

    void set(int code) {
        std::lock_guard lock(mutex);
        done = true;
        exit_code = code;
        changed.notify_all();
    }
    int wait() {
        std::unique_lock lock(mutex);
        changed.wait(lock, [&] { return done; });
        return exit_code;
    }
};
Finished finished;

bool json = false;  // --json: only JSON lines, all on the standard output

void print_json(const std::string& line) {
    std::fwrite((line + "\n").data(), 1, line.size() + 1, stdout);
    std::fflush(stdout);
}

int fail(const std::string& text) {
    if (json) {
        print_json(error_line(text));
        return 1;
    }
    std::fprintf(stderr, "beam: %s\n", text.c_str());
    return 1;
}

int run_node(Config& config, const Peer* target, std::vector<SourceFile> files, uint64_t errors, bool wait, bool verify = false) {
    // The network thread reads the pairings while receiving; nothing else does.
    auto name = [&config](const Key& key) {
        const Peer* peer = config.find(key);
        return peer ? peer->name : to_code(key).substr(0, 8);
    };
    Printer printer(name);
    std::optional<SendReport> report;
    if (json && target) report.emplace(target->name, files, errors, print_json);
    bool failed = errors > 0;
    Journal journal(config.home(), name);

    NodeOptions options;
    options.seed = config.seed();
    options.receive = !target;
    options.keep_trying = wait;
    options.folder = [&config](const Key& key) { return config.folder_for(key); };
    options.is_paired = [&config](const Key& key) {
        config.reload();
        return config.find(key) != nullptr;
    };
    options.may_use_ssh = [&config](const Key& key) {
        const Peer* peer = config.find(key);
        return peer && peer->ssh;
    };
    options.on_event = [&](const Event& event) {
        if (report) report->show(event, GetTickCount64());
        else printer.show(event);
        journal.add(event);
        if (event.kind == Event::Kind::FileFailed) failed = true;
        if (!target) return;
        if (event.kind == Event::Kind::SendFinished) finished.set(failed ? 1 : 0);
        if (event.kind == Event::Kind::SendFailed) finished.set(1);
    };
    SetConsoleCtrlHandler([](DWORD) -> BOOL {
        finished.set(json ? 1 : 0);  // 0 promises that everything arrived.
        return TRUE;
    }, TRUE);

    std::string error;
    const Key key = target ? target->key : Key{};
    const std::unique_ptr<Node> node = Node::start(std::move(options), error);
    if (!node) return fail(error);
    if (target && verify) node->verify(key, std::move(files));
    else if (target) node->send(key, std::move(files));
    return finished.wait();
}

int diagnose(const Config& config, const Peer* peer) {
    const auto say = [](const std::string& text) {
        std::printf("%s\n", text.c_str());
        std::fflush(stdout);
    };
    std::string result;
    const uint64_t start = GetTickCount64();
    const auto seconds = [](uint64_t since) {
        char text[32];
        std::snprintf(text, sizeof text, "%.1f s", double(GetTickCount64() - since) / 1000);
        return std::string(text);
    };
    NodeOptions options;
    options.seed = config.seed();
    options.on_event = [&](const Event& event) {
        using Kind = Event::Kind;
        if (event.kind == Kind::Connecting && !event.text.empty()) say(peer->name + ": " + event.text + ". Trying again...");
        if (event.kind == Kind::Summary) result = event.text;
        if (event.kind == Kind::SendFailed) result = event.text;
        if (event.kind == Kind::SendFinished || event.kind == Kind::SendFailed) finished.set(event.kind == Kind::SendFailed);
    };
    std::string error;
    const auto node = Node::start(std::move(options), error);
    if (!node) return fail(error);
    say("beam " BEAM_VERSION);
    Network network = node->network();
    for (; (!network.found || network.nat == Network::Nat::Unknown) && GetTickCount64() - start < 10'000; network = node->network()) Sleep(100);
    if (!network.internet) say("Internet: no, says Windows");
    say(network.found ? "Finding other PCs: works, after " + seconds(start) : "Finding other PCs: does not work. This network may block UDP, as some company networks and VPNs do.");
    switch (network.nat) {
        case Network::Nat::Open: say("This network: open. Every PC can reach this one."); break;
        case Network::Nat::Normal: say("This network: normal. Direct connections work, except with a few mobile and company networks."); break;
        case Network::Nat::Hidden: say("This network: hides its ports, as many mobile and company networks do. Direct connections work only with a normal network, and can take a minute."); break;
        case Network::Nat::Unknown: say("This network: too few answers to tell."); break;
    }
    int code = network.found ? 0 : 1;
    if (peer) {
        const uint64_t begin = GetTickCount64();
        node->probe(peer->key);
        code = finished.wait();
        say(peer->name + ": " + (code ? "no connection: " + result + "." : "connected in " + seconds(begin) + ", " + result + "."));
    }
    const std::string lines = last_lines(config.home(), 20);
    if (!lines.empty()) say("\nThe last transfers, from " + to_utf8((config.home() / L"log.txt").native()) + ":\n" + lines.substr(0, lines.size() - 1));
    return code;
}

// A folder, while this runs. The app does it all day.
int run_folder(const Config& config, FolderSpec spec) {
    NodeOptions options;
    options.seed = config.seed();
    options.recycle = recycle;
    options.on_folder = [last = std::string()](const FolderState& state) mutable {
        using Status = FolderState::Status;
        std::string text;
        switch (state.status) {
            case Status::Starting: text = "Starting."; break;
            case Status::Waiting: text = state.problem.empty() ? "Waiting for the other PC." : state.problem + "."; break;
            case Status::Copying: text = std::to_string(state.left) + " files to copy, " + size_text(double(state.left_size)) + "."; break;
            case Status::Problem: text = "Problem: " + state.problem + "."; break;
            case Status::Ready:
                text = "Ready: " + std::to_string(state.files) + " files, " + size_text(double(state.size)) + ".";
                if (state.failed) text += " Not copied: " + std::to_string(state.failed) + ".";
                if (state.readers) text += " Connected: " + std::to_string(state.readers) + ".";
                if (!state.problem.empty()) text += " " + state.problem + ".";
        }
        if (text == last) return;
        last = text;
        std::printf("%s\n", text.c_str());
        std::fflush(stdout);
    };
    SetConsoleCtrlHandler([](DWORD) -> BOOL {
        finished.set(0);
        return TRUE;
    }, TRUE);
    std::string error;
    const std::unique_ptr<Node> node = Node::start(std::move(options), error);
    if (!node) return fail(error);
    node->set_folders({std::move(spec)});
    return finished.wait();
}

int run_link_json(std::vector<SourceFile> files) {
    std::string error;
    std::mutex mutex;  // The link comes before what happens to it.
    std::unique_lock lock(mutex);
    LinkReport report(print_json);
    const auto share = Share::start(std::move(files), [&](const ShareState& state) {
        std::lock_guard lock(mutex);
        report.show(state);
        if (state.status == ShareState::Status::Refused) finished.set(1);
    }, error);
    if (!share) return fail(error);
    report.url(share->url());
    lock.unlock();
    return finished.wait();
}

int run_link(std::vector<SourceFile> files) {
    std::string error;
    // Lines, not progress in place: several people can download at once.
    ShareState last;
    const auto share = Share::start(std::move(files), [&last](const ShareState& state) {
        using State = ShareState::Receiver::State;
        if (state.status != last.status) {
            if (state.status == ShareState::Status::Ready) std::printf("Ready. The link works until you press Ctrl+C.\n");
            else if (state.status == ShareState::Status::Refused) std::printf("The server refused the link.\n");
            else std::printf("Lost the server, connecting again...\n");
        }
        for (const ShareState::Receiver& receiver : state.receivers) {
            const auto old = std::ranges::find(last.receivers, receiver.number, &ShareState::Receiver::number);
            if (old != last.receivers.end() && old->state == receiver.state) continue;
            const char* text = "";
            switch (receiver.state) {
                case State::Connecting: text = "connecting"; break;
                case State::Looking: text = "looking at the files"; break;
                case State::Receiving: text = "downloading"; break;
                case State::Done: text = "has everything"; break;
                case State::Left: text = "left before it was done"; break;
                case State::Failed: text = "could not connect directly"; break;
            }
            std::printf("Receiver %d: %s%s\n", receiver.number, text, receiver.relay && receiver.state == State::Looking ? ", through the relay" : "");
            if (receiver.state == State::Failed && !receiver.ways.empty()) std::printf("  %s\n", receiver.ways.c_str());
        }
        std::fflush(stdout);
        last = state;
        if (state.status == ShareState::Status::Refused) finished.set(1);
    }, error);
    if (!share) return fail(error);
    std::printf("%s\n", share->url().c_str());
    std::fflush(stdout);
    SetConsoleCtrlHandler([](DWORD) -> BOOL {
        finished.set(0);
        return TRUE;
    }, TRUE);
    return finished.wait();
}

int print_licenses() {
    const HRSRC found = FindResourceW(nullptr, L"BEAM_LICENSES", RT_RCDATA);
    const HGLOBAL loaded = found ? LoadResource(nullptr, found) : nullptr;
    if (!loaded) return fail("they are not in this build");
    std::fwrite(LockResource(loaded), 1, SizeofResource(nullptr, found), stdout);
    return 0;
}

// The files of `send` and `link`. Nothing, with the reason printed, when there is no point in starting.
std::optional<std::vector<SourceFile>> files_of(const std::vector<std::filesystem::path>& paths, uint64_t& failed, const char* nothing) {
    std::vector<SourceFile> files;
    std::vector<std::string> errors;
    if (json) {
        // A path that gives nothing is a mistake of the caller; a file inside a folder that cannot be read is not.
        for (const std::filesystem::path& path : paths) {
            const size_t files_before = files.size(), errors_before = errors.size();
            std::ranges::move(collect({path}, errors), std::back_inserter(files));
            if (files.size() == files_before && errors.size() > errors_before) return fail(errors[errors_before]), std::nullopt;
        }
    } else {
        files = collect(paths, errors);
        for (const std::string& text : errors) fail(text);
    }
    if (files.empty()) return fail(nothing), std::nullopt;
    if (json)
        for (const std::string& text : errors) print_json(failed_line(text));
    failed = errors.size();
    return files;
}

int run(std::vector<std::wstring> args) {
    std::filesystem::path home = default_home();
    std::vector<std::string> app_arguments;
    if (args.size() >= 2 && args[0] == L"--home") {
        home = args[1];
        app_arguments = {"--home", to_utf8(std::filesystem::absolute(home).native())};
        args.erase(args.begin(), args.begin() + 2);
    }
    const std::string command = args.empty() ? "" : to_utf8(args[0]);
    if (command == "help" || command == "--help") {
        std::fputs(kUsage, stdout);
        return 0;
    }
    if (command == "licenses") return print_licenses();
    if (command.empty() || command.starts_with("--")) return app_main(shell::arguments());
    if ((command == "register" || command == "unregister") && args.size() == 1) {
        app_arguments.push_back("--" + command);
        return app_main(app_arguments) == 0 ? 0 : fail("that did not work");
    }

    bool wait = false;
    if (command == "send" || command == "link") {
        while (args.size() > 1 && (args[1] == L"--json" || (args[1] == L"--wait" && command == "send"))) {
            (args[1] == L"--json" ? json : wait) = true;
            args.erase(args.begin() + 1);
        }
        if (json) {
            _setmode(_fileno(stdout), _O_BINARY);  // Lines end with \n alone.
            if (command == "send" && args.size() < 3) return fail("send needs a PC and at least one path");
            if (command == "link" && args.size() < 2) return fail("link needs at least one path");
        }
    }

    std::string error;
    std::optional<Config> config = Config::open(home, error);
    if (!config) return fail(error);

    if (command == "code" && args.size() == 1) {
        std::printf("%s\n", to_code(config->public_key()).c_str());
        return 0;
    }
    if (command == "nearby" && args.size() == 1) {
        std::mutex mutex;
        std::vector<Peer> found;
        const auto discovery = Discovery::start(config->public_key(), {}, [&](std::vector<Peer> peers) {
            std::lock_guard lock(mutex);
            found = std::move(peers);
        }, error);
        if (!discovery) return fail(error);
        Sleep(3000);
        std::lock_guard lock(mutex);
        for (const Peer& peer : found) std::printf("%s  %s\n", to_code(peer.key).c_str(), peer.name.c_str());
        return found.empty() ? fail("no other PC with beam running was found on this network") : 0;
    }
    if (command == "pair" && args.size() == 3) {
        const std::optional<Key> key = from_code(to_utf8(args[1]));
        const std::string name = to_utf8(args[2]);
        if (!key) return fail("a code is 64 characters, from \"beam code\" on the other PC");
        if (*key == config->public_key()) return fail("that is this PC's own code");
        if (name.empty() || name.find_first_of("\r\n") != std::string::npos) return fail("the name is not usable");
        config->pair({*key, name});
        if (!config->save()) return fail("cannot save the settings");
        std::printf("Paired with %s. Run this on %s too:\n  beam pair %s <name for this PC>\n", name.c_str(), name.c_str(),
                    to_code(config->public_key()).c_str());
        return 0;
    }
    if (command == "unpair" && args.size() == 2) {
        if (!config->unpair(to_utf8(args[1]))) return fail("no paired PC has that name");
        return config->save() ? 0 : fail("cannot save the settings");
    }
    if (command == "peers" && args.size() == 1) {
        for (const Peer& peer : config->peers()) std::printf("%s  %s\n", to_code(peer.key).c_str(), peer.name.c_str());
        return 0;
    }
    if (command == "update" && args.size() == 1) {
        const UpdateResult result = update(shell::program(), BEAM_VERSION, app_arguments.empty() ? std::filesystem::path() : home / L"releases");
        if (!result.problem.empty()) return fail(result.problem);
        if (result.version == BEAM_VERSION) std::printf("beam " BEAM_VERSION " is the newest version.\n");
        else std::printf("beam %s is installed. If the app runs, quit it and start it again.\n", result.version.c_str());
        return 0;
    }
    if (command == "allow-ssh" && args.size() == 3 && (args[2] == L"on" || args[2] == L"off")) {
        const Peer* peer = config->find(to_utf8(args[1]));
        if (!peer) return fail("no paired PC has that name");
        config->set_ssh(peer->key, args[2] == L"on");
        return config->save() ? 0 : fail("cannot save the settings");
    }
    if (command == "ssh-pipe" && args.size() == 2) {
        const Peer* peer = config->find(to_utf8(args[1]));
        if (!peer) return fail("no paired PC has that name");
        const int result = ssh_pipe(config->seed(), peer->key, 0, 1, error);
        if (!error.empty()) fail(peer->name + ": " + error);
        std::fflush(stderr);
        ExitProcess(UINT(result));
    }
    if (command == "diagnose" && args.size() <= 2) {
        const Peer* peer = args.size() == 2 ? config->find(to_utf8(args[1])) : nullptr;
        if (args.size() == 2 && !peer) return fail("no paired PC has that name");
        return diagnose(*config, peer);
    }
    if (command == "folder" && args.size() <= 2) {
        if (args.size() == 2) {
            config->set_folder(std::filesystem::absolute(args[1]));
            if (!config->save()) return fail("cannot save the settings");
        }
        std::printf("%s\n", to_utf8(config->folder().native()).c_str());
        return 0;
    }
    if (command == "receive" && args.size() == 1) {
        std::printf("Receiving into %s\n", to_utf8(config->folder().native()).c_str());
        std::fflush(stdout);
        return run_node(*config, nullptr, {}, 0, false);
    }
    if (command == "link" && args.size() >= 2) {
        uint64_t failed = 0;
        std::optional<std::vector<SourceFile>> files = files_of({args.begin() + 1, args.end()}, failed, "nothing to share");
        if (!files) return 1;
        return json ? run_link_json(std::move(*files)) : run_link(std::move(*files));
    }
    if (command == "share" && args.size() == 2) {
        const std::filesystem::path path = std::filesystem::absolute(args[1]).lexically_normal();
        std::error_code code;
        if (!std::filesystem::is_directory(path, code)) return fail("that is not a folder");
        // The same folder has the same code every time.
        std::array<uint8_t, 16> number;
        const std::string key = name_key(to_utf8(path.native()));
        crypto_generichash(number.data(), number.size(), reinterpret_cast<const uint8_t*>(key.data()), key.size(), nullptr, 0);
        const FolderCode folder = config->code_for(number, path);
        std::printf("%s\n", to_text(folder).c_str());
        std::fflush(stdout);
        return run_folder(*config, {true, folder, config->folder_seed(number), path});
    }
    if (command == "copy" && args.size() == 3) {
        const auto folder = folder_code(to_utf8(args[1]));
        if (!folder) return fail("that is not the code of a shared folder");
        return run_folder(*config, {false, *folder, {}, std::filesystem::absolute(args[2]).lexically_normal()});
    }
    if ((command == "send" || command == "verify") && args.size() >= 3) {
        const Peer* peer = config->find(to_utf8(args[1]));
        if (!peer) return fail("no paired PC is called \"" + to_utf8(args[1]) + "\"");
        uint64_t failed = 0;
        std::optional<std::vector<SourceFile>> files = files_of({args.begin() + 2, args.end()}, failed, command == "send" ? "nothing to send" : "nothing to compare");
        if (!files) return 1;
        return run_node(*config, peer, std::move(*files), failed, wait, command == "verify");
    }
    std::fputs(kUsage, stderr);
    return 1;
}

}  // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);
    int count = 0;
    wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    std::vector<std::wstring> args(arguments + 1, arguments + count);
    LocalFree(arguments);
    return run(std::move(args));
}
