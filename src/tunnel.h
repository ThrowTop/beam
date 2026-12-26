#pragma once
// SSH to a paired PC. beam has no remote access of its own: it carries the bytes between an ordinary ssh program here and
// the SSH server of the other PC, which does the login. There, beam must be told that this PC may use it, and it
// connects to that one port on its own PC only, whatever the other side asks for.
//
// `ssh` starts "beam ssh-pipe <name>" as its ProxyCommand, so no port is opened on this side.

#include <uv.h>

#include <hyperdht/hyperdht.h>

#include <memory>
#include <span>
#include <string>

#include "config.h"

namespace beam {

constexpr uint16_t kSshPort = 22;

// Tunnel messages. Open comes first on a new connection, instead of an Offer (node.cpp), and is answered with Ready or Refused.
enum class TunnelType : uint8_t {
    Open = 10,     // version u8
    Ready = 11,
    Refused = 12,  // reason (UTF-8)
    Data = 13,     // bytes
    End = 14,      // no more Data from this side
    Taken = 15,    // bytes u64: so many more were passed on
};
constexpr uint8_t kTunnelVersion = 1;

// Moves bytes between a stream and a local connection. Lives on the network thread. Once it exists, every message of the stream
// goes to it, and closed() must be called when the stream has closed.
class Tunnel {
public:
    static std::unique_ptr<Tunnel> to_port(uv_loop_t* loop, hyperdht_stream_t* stream, uint16_t port);     // The side with the SSH server
    static std::unique_ptr<Tunnel> to_files(uv_loop_t* loop, hyperdht_stream_t* stream, int in, int out);  // The side with ssh
    ~Tunnel();

    bool on_message(std::span<const uint8_t> message);  // False when the other side broke the protocol; the stream is then closing.
    void closed();
    bool busy() const;  // After closed(): the local side has not taken everything yet.
    const std::string& problem() const;  // Why it ended; empty when it went well.

    struct Impl;

private:
    explicit Tunnel(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> impl_;
};

// "beam ssh-pipe": connects to the PC and moves bytes until either side ends. Problems go to `error`.
int ssh_pipe(const Key& seed, const Key& peer, int in, int out, std::string& error);

}  // namespace beam
