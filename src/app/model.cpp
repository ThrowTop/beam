#include "model.h"

#include <sodium.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

#include "folder_files.h"
#include "install.h"
#include "journal.h"

namespace beam {

namespace {

uint64_t now_ms() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string trimmed(const std::string& text) {
    const size_t begin = text.find_first_not_of(" \t\r\n");
    return begin == std::string::npos ? "" : text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}

}  // namespace

bool Model::start(Config config, bool test, std::string& error) {
    config_ = std::make_unique<Config>(std::move(config));
    test_ = test;

    // The network thread's own copy; the file is what both sides share.
    auto network_config = std::make_shared<Config>(*config_);
    auto transfers = std::make_shared<Transfers>();
    auto journal = std::make_shared<Journal>(config_->home(), [network_config](const Key& key) {
        network_config->reload();
        const Peer* peer = network_config->find(key);
        return peer ? peer->name : to_code(key).substr(0, 8);
    });
    NodeOptions options;
    options.seed = config_->seed();
    options.receive = true;
    options.keep_trying = true;
    options.is_paired = [network_config](const Key& key) {
        network_config->reload();
        return network_config->find(key) != nullptr;
    };
    options.folder = [network_config](const Key& key) {
        network_config->reload();
        return network_config->folder_for(key);
    };
    options.may_use_ssh = [network_config](const Key& key) {
        network_config->reload();
        const Peer* peer = network_config->find(key);
        return peer && peer->ssh;
    };
    options.on_event = [this, transfers, journal](const Event& event) {
        journal->add(event);
        if (event.kind == Event::Kind::Listening) shell::post([this] {
            reachable = true;
            changed();
        });
        if (event.kind == Event::Kind::Refused) shell::post([this, key = event.peer] { asked_by(key); });
        if (event.kind == Event::Kind::SendFinished && event.total_files == 0)
            shell::post([this, key = event.peer] { allowed_by(key); });
        if (auto row = transfers->apply(event, now_ms())) shell::post([this, row = std::move(*row)] {
            show(row);
            notify(row);
        });
    };
    options.on_folder = [this](const FolderState& state) {
        shell::post([this, state] {
            folder_states_[state.id] = state;
            for (FolderRow& row : folders)
                if (row.folder.code.key == state.id) row.state = state;
            changed();
        });
    };
    options.on_clip = [this](const Key& key, Clip clip) {
        shell::post([this, key, clip = std::move(clip)] {
            const Peer* peer = config_->find(key);
            if (!peer || !peer->clipboard) return;
            if (clipboard_) return clipboard_->put(clip);
            std::printf("Clipboard from %s: kind %d, %zu bytes\n", peer->name.c_str(), int(clip.kind), clip.bytes.size());  // A test
            std::fflush(stdout);
        });
    };
    options.on_clip_state = [this](const Key& key, ClipState state) {
        shell::post([this, key, state] {
            if (!std::ranges::contains(clip_peers_, key)) return;
            clips[key] = state;
            changed();
        });
    };
    options.on_invite = [this](InviteEvent event) {
        shell::post([this, event = std::move(event)] { invited(event); });
    };
    options.recycle = [home = config_->home()](const std::vector<std::filesystem::path>& paths) {
        static std::atomic<int> last = 0;
        return shell::recycle_elsewhere(paths, home / (L"recycle-" + std::to_wstring(++last) + L".txt"));
    };
    node_ = Node::start(std::move(options), error);
    if (!node_) return false;
    at_sign_in_ = !test_ && shell::starts_at_sign_in();
    registered_ = registered_now();
    update_sometimes();
    preferences_changed();
    announce();
    folders_changed();
    std::thread([this, home = config_->home()] {  // Links and sends from before
        std::vector<SavedLink> links = load_links(home);
        std::vector<SavedSend> sends = load_sends(home);
        if (links.empty() && sends.empty()) return;
        shell::post([this, links = std::move(links), sends = std::move(sends)]() mutable {
            for (SavedLink& link : links)
                if (node_) add_link(std::move(link));
            for (SavedSend& send : sends)
                if (node_) continue_send(std::move(send));
        });
    }).detach();
    peers_changed();  // And writes the menu: beam may have moved, or be a new version.
    return true;
}

// Follows the name and visibility. Whichever thread comes last applies the newest.
void Model::announce() {
    {
        std::lock_guard lock(presence_->mutex);
        presence_->name = config_->visible() ? config_->name() : "";
    }
    std::thread([this, presence = presence_, key = config_->public_key()] {
        std::lock_guard lock(presence->mutex);
        if (presence->name == presence->started) return;
        presence->started = presence->name;
        presence->discovery.reset();
        if (presence->name.empty()) return;
        std::string unused;  // Without discovery, codes still work; the sheet then finds nothing.
        presence->discovery = Discovery::start(key, presence->name, [this](std::vector<Peer> found) {
            shell::post([this, found = std::move(found)] {
                if (!config_->visible()) return;
                found_ = found;
                found_changed();
            });
        }, unused);
    }).detach();
}

void Model::stop() {
    {
        std::lock_guard lock(presence_->mutex);
        presence_->started = presence_->name;  // A thread still to come has nothing to do.
        presence_->discovery.reset();
    }
    shares_.clear();
    clipboard_.reset();
    node_.reset();
}

std::string Model::peer_name(const Key& key) const {
    const Peer* peer = config_->find(key);
    return peer ? peer->name : "Removed PC";
}

void Model::show_code(bool on) {
    code.clear();
    hosting_.reset();
    if (on) {
        next_code_ = new_invite_code();
        hosting_ = open_invite_code(next_code_);
    }
    if (node_) node_->host_invite(hosting_, config_->name());
    changed();
}

void Model::join(const std::string& text) {
    stop_joining();
    joining_ = open_invite_code(text);
    if (!joining_) join_problem = "That is not a code. It has 12 letters and digits, such as K7QM-2XRP-9DTW.";
    else if (joining_ == hosting_) join_problem = "That is this PC's own code. Type it on the other PC, or its code here.", joining_.reset();
    if (joining_) {
        join_status = "Looking for the other PC…";
        node_->join_invite(joining_, config_->name());
    }
    changed();
}

void Model::stop_joining() {
    join_status.clear();
    join_problem.clear();
    if (std::exchange(joining_, std::nullopt) && node_) node_->join_invite(std::nullopt, {});
}

void Model::invited(const InviteEvent& event) {
    using Kind = InviteEvent::Kind;
    const bool ours = event.kind == Kind::Ready || event.kind == Kind::Asked || event.kind == Kind::Gone;
    if (event.invite == hosting_ && (ours || event.kind == Kind::Failed)) {
        if (event.kind == Kind::Ready) code = next_code_;
        else if (event.kind == Kind::Asked) {
            code.clear();
            pairing = Pairing{.peer = event.peer, .number = {}, .incoming = true, .by_code = true};
            on_ask();
        } else if (event.kind == Kind::Gone) {
            if (pairing && pairing->by_code) pairing.reset();
            return show_code(true);
        } else problem = event.text;
    } else if (event.invite == joining_ && !ours) {
        if (event.kind == Kind::Asking) join_status = "Now say yes on the other PC…";
        else {
            stop_joining();
            if (event.kind == Kind::Failed) join_problem = event.text;
            else {
                add_peer(event.peer);
                on_joined();
            }
        }
    }
    changed();
}

void Model::unpair(const std::string& name) {
    config_->reload();
    if (const Peer* peer = config_->find(name)) {
        stop_asking(peer->key);
        std::vector<uint64_t> running;
        for (const auto& [id, sent] : sent_)
            if (sent.peer == peer->key && sent.saved) running.push_back(id);
        for (const uint64_t id : running) cancel(id);
    }
    if (!config_->unpair(name) || !config_->save()) return;
    peers_changed();
}

void Model::peers_changed() {
    peers = config_->peers();
    clips_changed();
    found_changed();
    update_menus();
}

void Model::update_menus() { run_helper({"--menus"}); }

void Model::run_helper(std::vector<std::string> arguments) {
    if (test_) arguments.insert(arguments.begin(), {"--home", to_utf8(config_->home().native())});
    shell::run_self(arguments);
}

bool Model::registered_now() const { return beam::is_registered(test_ ? config_->home() : std::filesystem::path()); }

void Model::refresh() {
    config_->reload();
    peers = config_->peers();
    clips_changed();
    registered_ = registered_now();
    update_sometimes();
    preferences_changed();
}

void Model::preferences_changed() {
    preferences = Preferences{.name = config_->name(), .folder = config_->folder(), .visible = config_->visible(),
                              .notify = config_->notify(), .at_sign_in = at_sign_in_, .menu = config_->menu(),
                              .updates = config_->updates(), .registered = registered_};
    changed();
}

void Model::change(const std::function<void(Config&)>& edit) {
    config_->reload();
    edit(*config_);
    problem = config_->save() ? "" : "The settings could not be saved.";
    peers = config_->peers();
    preferences_changed();
}

bool Model::set_name(const std::string& name) {
    const std::string label = trimmed(name);
    if (label == config_->name()) return true;
    if (!label.empty() && !usable_name(label)) return false;
    change([&](Config& config) { config.set_name(label); });
    announce();
    return true;
}

void Model::set_folder(std::filesystem::path folder) {
    change([&](Config& config) { config.set_folder(folder); });
}

void Model::set_peer_folder(const Key& peer, std::filesystem::path folder) {
    change([&](Config& config) { config.set_folder_for(peer, folder); });
}

void Model::set_ssh(const Key& peer, bool on) {
    change([&](Config& config) { config.set_ssh(peer, on); });
}

void Model::set_clipboard(const Key& peer, bool on) {
    change([&](Config& config) { config.set_clipboard(peer, on); });
    clips_changed();
}

void Model::clips_changed() {
    std::vector<Key> wanted;
    for (const Peer& peer : config_->peers())
        if (peer.clipboard) wanted.push_back(peer.key);
    if (wanted == clip_peers_) return;
    clip_peers_ = wanted;
    std::erase_if(clips, [&](const auto& one) { return !std::ranges::contains(clip_peers_, one.first); });
    node_->set_clip_peers(std::move(wanted));
    // A test leaves the owner's clipboard alone.
    if (clip_peers_.empty() || test_) clipboard_.reset();
    else if (!clipboard_) clipboard_ = std::make_unique<Clipboard>([node = node_.get()](Clip clip) { node->send_clip(std::move(clip)); });
    changed();
}

void Model::set_visible(bool on) {
    change([&](Config& config) { config.set_visible(on); });
    if (!on) found_.clear();
    found_changed();
    announce();
}

void Model::set_notify(bool on) {
    change([&](Config& config) { config.set_notify(on); });
}

void Model::set_at_sign_in(bool on) {
    if (!test_) shell::set_starts_at_sign_in(on);
    at_sign_in_ = test_ ? on : shell::starts_at_sign_in();
    preferences_changed();
}

void Model::set_menu(bool on) {
    change([&](Config& config) { config.set_menu(on); });
    update_menus();
}

void Model::set_registered(bool on) {
    run_helper({"--register", on ? "on" : "off"});
    registered_ = on;
    preferences_changed();
}

void Model::set_updates(bool on) {
    change([&](Config& config) { config.set_updates(on); });
    update_sometimes();
}

// When beam starts and when its window opens, at most once a day: a timer would wake the PC for it.
void Model::update_sometimes() {
    constexpr uint64_t kDay = 24 * 60 * 60 * 1000;
    if (!test_ && config_->updates() && new_version.empty() && (looked_ == 0 || now_ms() - looked_ > kDay)) look_for_update();
}

void Model::look_for_update() {
    looked_ = now_ms();
    update_status = "Looking for an update…";
    run_helper({"--update"});
    changed();
}

void Model::updated(const std::string& version, const std::string& problem) {
    if (version != BEAM_VERSION) new_version = version;
    if (!problem.empty()) looked_ = 0;
    update_status = problem.empty() ? "This is the newest version" : problem;
    changed();
}

// Not while the owner looks at beam: the window shows the transfer.
void Model::notify(const TransferRow& row) {
    const bool ended = row.status == TransferRow::Status::Done || row.status == TransferRow::Status::Failed;
    if (!row.incoming || !ended || row.stored.empty() || watching()) return;
    config_->reload();
    if (!config_->notify()) return;
    const std::string text = "From " + peer_name(row.peer) + ". " + row.detail;
    if (!test_) {
        on_notify(row.title, text, [path = row.stored] { shell::show_in_folder(path); });
    } else {  // A test: no notification on the owner's screen.
        std::printf("Notification: %s. %s\n", row.title.c_str(), text.c_str());
        std::fflush(stdout);
    }
}

void Model::found_changed() {
    std::vector<Peer> list = found_;
    std::erase_if(list, [&](const Peer& peer) { return config_->find(peer.key) != nullptr; });
    nearby = std::move(list);
    changed();
}

void Model::start_pairing(const Peer& peer) {
    pairing = Pairing{.peer = peer, .number = pair_number(config_->public_key(), peer.key)};
    // The other PC refuses it, and its beam asks its owner about us.
    if (!asking_.contains(peer.key)) asking_[peer.key] = node_->send(peer.key, {});
    changed();
}

// Only a PC that also shows itself on this network may ask: a stranger elsewhere cannot.
void Model::asked_by(const Key& key) {
    if (pairing) return;  // One at a time; the other PC keeps asking.
    if (std::ranges::contains(declined_, key) || config_->find(key)) return;
    const auto it = std::ranges::find(found_, key, &Peer::key);
    if (it == found_.end()) return;
    pairing = Pairing{.peer = *it, .number = pair_number(config_->public_key(), key), .incoming = true};
    on_ask();
}

void Model::allowed_by(const Key& key) {
    asking_.erase(key);
    if (!pairing || pairing->peer.key != key) return;
    pairing->allowed = true;
    changed();
}

void Model::stop_asking(const Key& key) {
    const auto it = asking_.find(key);
    if (it == asking_.end()) return;
    node_->cancel(it->second);
    asking_.erase(it);
}

// An outgoing request goes on until the other PC accepts, so the clicks can come in any order.
void Model::confirm_pairing() {
    if (!pairing) return;
    const Pairing current = *std::exchange(pairing, std::nullopt);
    add_peer(current.peer);
    if (current.by_code) node_->answer_invite(problem.empty());
}

void Model::add_peer(const Peer& peer) {
    config_->reload();
    // pair() replaces a PC with the same name, which must stay the owner's choice. One that is paired already keeps its name.
    std::string name = peer.name;
    for (int i = 2; config_->find(name); ++i) name = peer.name + " " + std::to_string(i);
    if (const Peer* known = config_->find(peer.key)) name = known->name;
    config_->pair({peer.key, name});
    problem = config_->save() ? "" : "The settings could not be saved.";
    peers_changed();
}

void Model::cancel_pairing() {
    if (!pairing) return;
    if (pairing->by_code) {
        pairing.reset();
        node_->answer_invite(false);
        return show_code(true);  // The old one is over.
    }
    if (pairing->incoming) declined_.push_back(pairing->peer.key);
    else stop_asking(pairing->peer.key);
    pairing.reset();
    changed();
}

void Model::collect_files(std::vector<std::string> paths, std::function<void(std::vector<SourceFile>)> then) {
    // Listing a big folder takes a while.
    std::thread([this, paths = std::move(paths), then = std::move(then)] {
        std::vector<std::filesystem::path> items;
        for (const std::string& path : paths) items.emplace_back(to_wide(path));
        std::vector<std::string> errors;
        std::vector<SourceFile> files = collect(items, errors);
        if (files.empty() && errors.empty()) errors.push_back("There are no files in it.");
        shell::post([this, then, files = std::move(files), errors = std::move(errors)] {
            problem = errors.empty() ? "" : "Not sent: " + errors.front() + (errors.size() > 1 ? " (and more)" : "");
            changed();
            if (!files.empty() && node_) then(files);
        });
    }).detach();
}

void Model::send(const Key& peer, std::vector<std::string> paths) {
    collect_files(paths, [this, peer, paths](std::vector<SourceFile> files) {
        SavedSend send{{}, peer, std::move(files)};
        randombytes_buf(send.number.data(), send.number.size());
        save_send(config_->home(), send);  // If that fails, only a restart ends it.
        sent_[node_->send(peer, std::move(send.files))] = {peer, paths, send.number};
    });
}

void Model::continue_send(SavedSend send) {
    if (!config_->find(send.peer)) return delete_send(config_->home(), send.number);
    // What was dropped: "C:\\x\\photos" for "photos/sub/a.jpg".
    std::vector<std::string> paths;
    for (const SourceFile& file : send.files) {
        std::filesystem::path item = file.path;
        for (auto depth = std::ranges::count(file.name, '/'); depth > 0; --depth) item = item.parent_path();
        if (std::string path = to_utf8(item.native()); paths.empty() || paths.back() != path) paths.push_back(std::move(path));
    }
    sent_[node_->send(send.peer, std::move(send.files))] = {send.peer, std::move(paths), send.number};
}

void Model::forget_send(uint64_t transfer) {
    const auto it = sent_.find(transfer);
    if (it == sent_.end() || !it->second.saved) return;
    delete_send(config_->home(), *it->second.saved);
    it->second.saved.reset();
}

void Model::verify(uint64_t transfer) {
    const auto it = sent_.find(transfer);
    if (it == sent_.end()) return;
    const Sent sent{it->second.peer, std::move(it->second.paths)};
    sent_.erase(it);
    std::erase_if(rows, [&](const TransferRow& row) { return row.id == transfer; });
    changed();
    collect_files(sent.paths, [this, sent](std::vector<SourceFile> files) { sent_[node_->verify(sent.peer, std::move(files))] = sent; });
}

void Model::share(std::vector<std::string> paths) {
    collect_files(std::move(paths), [this](std::vector<SourceFile> files) {
        SavedLink link{{}, std::move(files)};
        randombytes_buf(link.number.data(), link.number.size());
        if (!add_link(link)) return;
        copy(links.front().url);
        if (save_link(config_->home(), link)) return;
        problem = "This link will not work after beam restarts: it could not be saved.";
        changed();
    });
}

bool Model::add_link(SavedLink link) {
    LinkRow row;
    row.id = ++last_link_;
    row.number = link.number;
    uint64_t size = 0;
    for (const SourceFile& file : link.files) {
        const std::string item = file.name.substr(0, file.name.find('/'));
        if (row.title.empty()) row.title = item;
        else if (row.title != item && !row.title.ends_with(" and more")) row.title += " and more";
        size += file.size;
    }
    row.contents = (link.files.size() == 1 ? std::string("1 file") : std::to_string(link.files.size()) + " files") + ", " + size_text(double(size));
    std::string error;
    auto share = Share::start(std::move(link.files), [this, id = row.id](const ShareState& state) {
        shell::post([this, id, state] {
            const auto it = std::ranges::find(links, id, &LinkRow::id);
            if (it == links.end()) return;
            it->state = state;
            changed();
        });
    }, error, config_->link_key(link.number));
    if (share) {
        row.url = share->url();
        shares_[row.id] = std::move(share);
        links.insert(links.begin(), std::move(row));
    } else {
        problem = "No link: " + error + ".";
    }
    changed();
    return error.empty();
}

void Model::stop_sharing(uint64_t link) {
    // Ending a connection to the server can take a moment.
    if (auto it = shares_.find(link); it != shares_.end()) {
        std::thread([share = std::shared_ptr<Share>(std::move(it->second))]() mutable { share.reset(); }).detach();
        shares_.erase(it);
    }
    std::erase_if(links, [&](const LinkRow& row) {
        if (row.id == link) delete_link(config_->home(), row.number);
        return row.id == link;
    });
    changed();
}

void Model::folders_changed() {
    std::vector<FolderSpec> on;
    folders.clear();
    for (const SharedFolder& one : config_->folders) {
        const Key& id = one.code.key;
        if (one.on) on.push_back({one.mine, one.code, one.mine ? config_->folder_seed(one.number) : Key{}, one.path});
        else folder_states_.erase(id);
        const auto state = folder_states_.find(id);
        folders.push_back({one, state == folder_states_.end() ? FolderState{.id = id} : state->second});
    }
    node_->set_folders(std::move(on));
    changed();
}

// Two that share files would send each other's changes round.
std::string Model::add_folder(SharedFolder folder) {
    config_->reload();
    const auto key = [](const std::filesystem::path& path) { return name_key(to_utf8(long_path(path).native())) + "\\"; };
    const std::string own = key(folder.path);
    for (const SharedFolder& other : config_->folders) {
        const std::string there = key(other.path);
        if (own.starts_with(there) || there.starts_with(own))
            return "It overlaps with the shared folder " + other.code.name + ".";
        if (other.code.key == folder.code.key) return "You have this folder already, in " + to_utf8(other.path.native()) + ".";
    }
    config_->folders.push_back(std::move(folder));
    if (!config_->save()) return "The settings could not be saved.";
    folders_changed();
    return {};
}

std::string Model::share_folder(const std::filesystem::path& path) {
    if (!path.has_filename()) return "A whole drive cannot be shared. Choose a folder.";
    SharedFolder folder{.mine = true, .path = path};
    randombytes_buf(folder.number.data(), folder.number.size());
    folder.code = config_->code_for(folder.number, path);
    const std::string code = to_text(folder.code), wrong = add_folder(std::move(folder));
    if (wrong.empty()) copy(code);
    return wrong;
}

std::string Model::copy_folder(const std::string& code, const std::filesystem::path& into) {
    const auto folder = folder_code(trimmed(code));
    if (!folder) return "That is not the code of a shared folder.";
    // A folder of its own, so its files never mix with others.
    return add_folder({.code = *folder, .path = into / to_wide(folder->name)});
}

void Model::switch_folder(const Key& id, bool on) {
    change([&](Config& config) {
        for (SharedFolder& one : config.folders)
            if (one.code.key == id) one.on = on;
    });
    folders_changed();
}

void Model::sync_folder(const Key& id) { node_->sync_folder(id); }

void Model::renew_folder(const Key& id) {
    std::string code;
    change([&](Config& config) {
        for (SharedFolder& one : config.folders) {
            if (one.code.key != id || !one.mine) continue;
            randombytes_buf(one.number.data(), one.number.size());
            one.code = config.code_for(one.number, one.path);
            code = to_text(one.code);
        }
    });
    folders_changed();
    if (!code.empty()) copy(code);
}

void Model::remove_folder(const Key& id) {
    change([&](Config& config) { std::erase_if(config.folders, [&](const SharedFolder& one) { return one.code.key == id; }); });
    folder_states_.erase(id);
    folders_changed();
}

void Model::handle(const shell::Request& request) {
    using Kind = shell::Request::Kind;
    if (request.paths.empty()) return;
    config_->reload();
    if (request.kind == Kind::Link) {
        share(request.paths);
    } else if (request.kind == Kind::Folder) {
        if (request.peer.empty()) set_folder(to_wide(request.paths.front()));
        else if (const auto key = from_code(request.peer)) set_peer_folder(*key, to_wide(request.paths.front()));
    } else if (request.kind == Kind::ShareFolder || request.kind == Kind::CopyFolder) {
        const std::filesystem::path path = to_wide(request.paths.front());
        problem = request.kind == Kind::ShareFolder ? share_folder(path) : copy_folder(request.peer, path);
        changed();
    } else if (const Peer* peer = config_->find(request.peer)) {
        send(peer->key, request.paths);
    } else {
        problem = "No paired PC is called " + request.peer + ".";
        changed();
    }
}

void Model::choose(shell::Request::Kind kind, const std::string& peer, bool folder, void* window) {
    std::vector<std::string> arguments = {"--choose", folder ? "folder" : "files", std::to_string(int(kind)),
                                          std::to_string(reinterpret_cast<uintptr_t>(window)), peer};
    if (test_) arguments.insert(arguments.begin(), {"--home", to_utf8(config_->home().native())});
    shell::run_self(arguments);
}

void Model::copy(const std::string& text) {
    if (!test_) return shell::copy_text(text);
    std::puts(text.c_str());  // A test: the owner's clipboard is not ours to change.
    std::fflush(stdout);
}

void Model::cancel(uint64_t transfer) {
    node_->cancel(transfer);
    forget_send(transfer);
    sent_.erase(transfer);
    cancelled_.push_back(transfer);  // An update can still be on its way here.
    std::erase_if(rows, [&](const TransferRow& row) { return row.id == transfer; });
    changed();
}

void Model::clear_finished() {
    std::erase_if(rows, [this](const TransferRow& row) {
        const bool ended = row.status == TransferRow::Status::Done || row.status == TransferRow::Status::Failed;
        if (ended) sent_.erase(row.id);
        return ended;
    });
    changed();
}

void Model::show(const TransferRow& row) {
    if (row.status == TransferRow::Status::Done || row.status == TransferRow::Status::Failed) forget_send(row.id);
    if (std::ranges::contains(cancelled_, row.id)) return;
    const auto it = std::ranges::find(rows, row.id, &TransferRow::id);
    if (it != rows.end()) *it = row;
    else rows.insert(rows.begin(), row);
    changed();
}

}  // namespace beam
