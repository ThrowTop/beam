#pragma once
// A link anyone can open in a browser to download files straight from this PC
// (https://throwtop.dev/beam, whose page is the other end). It works while the Share exists.

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "config.h"
#include "files.h"

namespace beam {

struct ShareState {
    enum class Status { Connecting, Ready, Refused } status = Status::Connecting;
    struct Receiver {
        enum class State { Connecting, Looking, Receiving, Done, Left, Failed } state = State::Connecting;
        int number = 0;  // From 1, in the order they opened the link
        uint64_t written = 0;  // On the receiver's disk
        uint64_t total = 0;
        double speed = 0;  // Bytes per second
        bool relay = false;  // Not directly: through the relay, encrypted
        std::string ways;    // Why no direct connection was possible: where both sides can be reached
        bool operator==(const Receiver&) const = default;
    };
    std::vector<Receiver> receivers;  // Without those that left before asking for anything
    bool operator==(const ShareState&) const = default;
};

// Owns its threads. `on_change` is called on one of them.
class Share {
public:
    static std::unique_ptr<Share> start(std::vector<SourceFile> files, std::function<void(const ShareState&)> on_change,
                                        std::string& error, std::optional<LinkKey> key = {});  // Without a key: a new link
    ~Share();  // Ends the link; no on_change after this.

    const std::string& url() const;

    struct Impl;

private:
    explicit Share(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace beam
