#pragma once
// One beam endpoint on the public HyperDHT network: receives from paired PCs and sends to them.

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "clips.h"
#include "config.h"
#include "files.h"
#include "folders.h"
#include "invite.h"

namespace beam {

struct Event {
    enum class Kind {
        Listening,     // Other PCs can reach us now.
        Refused,       // peer: a PC that is not paired tried to connect.
        Connecting,    // text: why the last attempt ended, empty for the first.
        Connected,
        FileChecking,  // done: how much of the file one of the two PCs reads now, to compare it. That can take minutes.
        FileStarted,   // done: bytes already there from an earlier attempt.
        FileProgress,  // done: sent or received so far. Sending, up to 8 MB of it are still on their way.
        FileArrived,   // Sending. done: what the other PC confirmed. Also comes when all of it is sent.
        FileDone,      // From verify(): it is the same on both PCs.
        FileSkipped,   // The receiver already has it.
        FileFailed,    // text: reason
        FileLost,      // Receiving: the connection ended in the middle of it. It goes on under this number when the sender is back.
        SendFinished,  // Every file was answered.
        SendFailed,    // text: reason
        Disconnected,  // Receiving: the sender is finished or gone.
        Summary,       // text: how fast a connection was, and why not faster. Before its end, if it carried enough to tell.
    };
    Kind kind;
    bool incoming = false;
    uint64_t transfer = 0;  // One send() call, or one incoming connection.
    Key peer{};
    std::string file;  // UTF-8, relative
    std::string text;
    uint64_t done = 0;
    uint64_t size = 0;
    uint64_t total_files = 0;  // Sending only: everything send() was given.
    uint64_t total_size = 0;
    bool verify = false;  // Of a verify() call
};

struct NodeOptions {
    Key seed{};
    bool receive = false;
    bool keep_trying = false;  // Sending: wait for a PC that is offline instead of giving up.
    uint16_t ssh_port = 22;    // A test has its own.
    // These four are called on the network thread. `folder`: where files from this PC go.
    std::function<std::filesystem::path(const Key&)> folder;
    std::function<bool(const Key&)> is_paired;
    std::function<bool(const Key&)> may_use_ssh;  // Empty: nobody
    std::function<void(const Event&)> on_event;
    std::function<void(const FolderState&)> on_folder;
    Clips::OnClip on_clip;             // Copied on another PC
    Clips::OnState on_clip_state;
    Invites::OnEvent on_invite;
    // Moves files to the Recycle Bin and waits for it. Called on worker threads.
    std::function<bool(const std::vector<std::filesystem::path>&)> recycle;
};

// What this PC's network allows
struct Network {
    enum class Nat { Unknown, Open, Normal, Hidden } nat = Nat::Unknown;  // Hidden: every other PC sees another port.
    bool found = false;     // The DHT answered since the start,
    bool answers = false;   // and still does.
    bool internet = false;  // Windows thinks so.
};

// Owns its thread. send(), cancel() and stop() may be called from any thread.
class Node {
public:
    static std::unique_ptr<Node> start(NodeOptions options, std::string& error);
    ~Node();  // Stops and waits.

    // Returns the transfer number its events carry. Without files it only connects, which the other
    // PC sees as Refused until it is paired there, and here as SendFinished after that.
    uint64_t send(const Key& peer, std::vector<SourceFile> files);
    // Compares files sent before with what the other PC has, by their hashes. Its events are those of a send.
    uint64_t verify(const Key& peer, std::vector<SourceFile> files);
    uint64_t probe(const Key& peer);  // Only connects, and measures: Summary, then SendFinished. Gives up after two attempts.
    Network network();                // Waits for the network thread.
    void cancel(uint64_t transfer);  // Sending only; ends without a further event.
    void set_folders(std::vector<FolderSpec> folders);  // The shared folders that are on
    void sync_folder(const Key& id);                    // Compare everything again now
    void set_clip_peers(std::vector<Key> peers);  // They and this PC share a clipboard, if they want it too.
    void send_clip(Clip clip);                    // To all of them that can be reached now
    // Pairing with a code, as in invite.h. `name`: this PC's.
    void host_invite(std::optional<Invite> invite, std::string name);
    void answer_invite(bool yes);
    void join_invite(std::optional<Invite> invite, std::string name);
    void stop();

    struct Impl;

private:
    uint64_t add_job(const Key& peer, std::vector<SourceFile> files, bool verify, bool probe = false);
    void on_loop(std::function<void(Impl&)> call);
    explicit Node(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace beam
