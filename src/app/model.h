#pragma once
// What beam does and what the window shows of it. Main thread only.

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "clipboard.h"
#include "config.h"
#include "discovery.h"
#include "node.h"
#include "shell.h"
#include "transfers.h"
#include "web_link.h"

namespace beam {

// Two PCs being paired. On the local network both show the number, and each owner's click pairs one side. A PC that used
// this one's code has no number, and the click pairs both.
struct Pairing {
    Peer peer;
    std::string number;
    bool incoming = false;  // The other PC asked.
    bool allowed = false;   // The other PC already accepts this one.
    bool by_code = false;
    bool operator==(const Pairing&) const = default;
};

// Files anyone with the link can download while beam runs, until it is stopped.
struct LinkRow {
    uint64_t id = 0;
    std::string title;
    std::string contents;  // "3 files, 20 MB"
    std::string url;
    std::array<uint8_t, 16> number{};  // Of the SavedLink
    ShareState state;
    bool operator==(const LinkRow&) const = default;
};

// A folder shared from here, or a copy of somebody else's.
struct FolderRow {
    SharedFolder folder;
    FolderState state;
    bool operator==(const FolderRow&) const = default;
};

struct Preferences {
    std::string name;
    std::filesystem::path folder;
    bool visible = true;
    bool notify = true;
    bool at_sign_in = false;
    bool menu = true;
    bool updates = true;
    bool registered = false;  // In the Start menu and the list of installed apps
    bool operator==(const Preferences&) const = default;
};

class Model {
public:
    std::function<void()> on_change;  // Something below changed.
    std::function<void()> on_ask;     // The owner has to look: `pairing` has a question.
    std::function<void()> on_joined;  // The other PC said yes to its code.
    std::function<void(const std::string& title, const std::string& text, std::function<void()> on_click)> on_notify;
    std::function<bool()> watching;   // Whether the owner looks at the window.

    std::vector<Peer> peers;
    std::vector<TransferRow> rows;  // Newest first
    std::vector<LinkRow> links;     // Newest first
    std::vector<FolderRow> folders;
    std::map<Key, ClipState> clips;  // Of the PCs this one shares its clipboard with
    bool reachable = false;
    std::string problem;
    std::vector<Peer> nearby;  // On this network and not paired
    std::optional<Pairing> pairing;
    std::string code;          // For another PC to type. Empty until it works.
    std::string join_status;   // While this PC uses another one's code
    std::string join_problem;  // Why that failed
    Preferences preferences;
    std::string new_version;    // It is in beam's folder and runs from the next start
    std::string update_status;  // Of the last look for an update
    bool restart = false;       // Start again after quitting

    // `test`: leave Windows alone (menus, sign-in, clipboard, notifications) and print instead.
    bool start(Config config, bool test, std::string& error);
    void stop();

    std::string folder() const { return to_utf8(config_->folder().native()); }
    std::string peer_name(const Key& key) const;

    void show_code(bool on);  // A new one each time
    void join(const std::string& code);
    void stop_joining();
    void unpair(const std::string& name);
    void start_pairing(const Peer& peer);
    void confirm_pairing();
    void cancel_pairing();

    // Each takes effect at once.
    void refresh();  // `beam.exe` may have changed the settings.
    bool set_name(const std::string& name);  // False: other PCs would not take it.
    void set_folder(std::filesystem::path folder);
    void set_peer_folder(const Key& peer, std::filesystem::path folder);  // Empty: the default.
    void set_visible(bool on);
    void set_notify(bool on);
    void set_at_sign_in(bool on);
    void set_menu(bool on);
    void set_registered(bool on);
    void set_updates(bool on);
    void look_for_update();  // And installs it, in another process, which then reports to updated().
    void updated(const std::string& version, const std::string& problem);
    void set_clipboard(const Key& peer, bool on);  // Shared once the other PC wants it too
    void set_ssh(const Key& peer, bool on);  // Whether it may use this PC's SSH server

    void send(const Key& peer, std::vector<std::string> paths);
    bool can_verify(uint64_t transfer) const { return sent_.contains(transfer); }
    void verify(uint64_t transfer);  // Compares what was sent with what the other PC has.
    void share(std::vector<std::string> paths);  // Makes a link and copies it.
    void stop_sharing(uint64_t link);
    // Both return what is wrong, or an empty string.
    std::string share_folder(const std::filesystem::path& path);  // Copies the code.
    std::string copy_folder(const std::string& code, const std::filesystem::path& into);
    void switch_folder(const Key& id, bool on);
    void sync_folder(const Key& id);
    void renew_folder(const Key& id);   // A new code; the old one stops working.
    void remove_folder(const Key& id);  // Its files stay.
    void handle(const shell::Request& request);
    void cancel(uint64_t transfer);
    void clear_finished();
    void copy(const std::string& text);
    // Asks for files, or a folder, in another process that then hands them over as a request.
    void choose(shell::Request::Kind kind, const std::string& peer, bool folder, void* window);

private:
    void collect_files(std::vector<std::string> paths, std::function<void(std::vector<SourceFile>)> then);
    bool add_link(SavedLink link);
    void continue_send(SavedSend send);
    void forget_send(uint64_t transfer);
    void show(const TransferRow& row);
    void notify(const TransferRow& row);
    void change(const std::function<void(Config&)>& edit);
    void preferences_changed();
    void announce();
    void folders_changed();
    void clips_changed();
    std::string add_folder(SharedFolder folder);
    void peers_changed();
    void update_menus();
    void update_sometimes();
    void run_helper(std::vector<std::string> arguments);  // Work that loads Explorer's libraries
    bool registered_now() const;
    void changed() { if (on_change) on_change(); }
    void found_changed();
    void asked_by(const Key& key);
    void allowed_by(const Key& key);
    void stop_asking(const Key& key);
    void add_peer(const Peer& peer);
    void invited(const InviteEvent& event);

    std::unique_ptr<Config> config_;
    std::unique_ptr<Node> node_;
    std::unique_ptr<Clipboard> clipboard_;  // While it is shared
    std::vector<Key> clip_peers_;
    // Saying goodbye to the network takes a moment, so discovery starts and ends on other threads.
    struct Presence {
        std::mutex mutex;
        std::string name;  // Empty: hidden, and it does not search either.
        std::string started;
        std::unique_ptr<Discovery> discovery;
    };
    std::shared_ptr<Presence> presence_ = std::make_shared<Presence>();
    std::vector<Peer> found_;
    std::map<Key, uint64_t> asking_;  // Transfers without files, until the other PC accepts one.
    std::vector<Key> declined_;       // Until beam restarts
    std::map<uint64_t, std::unique_ptr<Share>> shares_;  // By LinkRow::id
    std::map<Key, FolderState> folder_states_;
    uint64_t last_link_ = 0;
    struct Sent {
        Key peer;
        std::vector<std::string> paths;
        std::optional<std::array<uint8_t, 16>> saved{};  // Until it ended: its number in the settings, from where it goes on after a restart
    };
    std::map<uint64_t, Sent> sent_;  // By TransferRow::id, while the row is there
    std::vector<uint64_t> cancelled_;
    std::string next_code_;  // Shown once other PCs can use it
    std::optional<Invite> hosting_, joining_;
    bool test_ = false;
    bool at_sign_in_ = false;
    bool registered_ = false;
    uint64_t looked_ = 0;  // When beam last looked for an update; 0: it has to look again
};

}  // namespace beam
