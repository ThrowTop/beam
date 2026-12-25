#pragma once
// One beam endpoint on the public HyperDHT network: receives from paired PCs and sends to them.

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "config.h"
#include "files.h"

namespace beam {

struct Event {
    enum class Kind {
        Listening,     // Other PCs can reach us now.
        Connecting,    // text: why the last attempt ended, empty for the first.
        Connected,
        FileStarted,   // done: bytes already there from an earlier attempt.
        FileProgress,
        FileDone,
        FileSkipped,   // The receiver already has it.
        FileFailed,    // text: reason
        SendFinished,  // Every file was answered.
        SendFailed,    // text: reason
    };
    Kind kind;
    bool incoming = false;
    Key peer{};
    std::string file;  // UTF-8, relative
    std::string text;
    uint64_t done = 0;
    uint64_t size = 0;
};

struct NodeOptions {
    Key seed{};
    bool receive = false;
    std::filesystem::path folder;
    std::function<bool(const Key&)> is_paired;   // Called on the network thread.
    std::function<void(const Event&)> on_event;  // Called on the network thread.
};

// Owns its thread. send() and stop() may be called from any thread.
class Node {
public:
    static std::unique_ptr<Node> start(NodeOptions options, std::string& error);
    ~Node();  // Stops and waits.

    void send(const Key& peer, std::vector<SourceFile> files);
    void stop();

    struct Impl;

private:
    explicit Node(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace beam
