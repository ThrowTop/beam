#pragma once
// A clipboard shared with paired PCs. Each PC decides for itself; nothing is sent before both sides have said yes.
//
// One connection per PC, on which both sides send what was copied. There is no timer: beam connects when sharing is switched on,
// when the network changes and when something is copied. What cannot be delivered then is forgotten, not kept for later.

#include <uv.h>

#include <hyperdht/hyperdht.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "config.h"
#include "wire.h"

namespace beam {

// Something copied. Text is UTF-8, an image is packed (clip_image.h).
struct Clip {
    enum class Kind : uint8_t { Text = 1, Image = 2 } kind = Kind::Text;
    std::vector<uint8_t> bytes;
};
constexpr size_t kMaxClip = 32 * 1024 * 1024;

enum class ClipState {
    Connecting,
    Shared,
    OffThere,  // The other PC does not share its clipboard with this one.
    Offline,
};

// Open comes first on a new connection, instead of an Offer (node.cpp).
enum class ClipType : uint8_t {
    Open = 20,   // version u8; only from a PC that shares its clipboard with the other
    Ready = 21,  // the answer: here too. From now on both sides may send Copied
    Off = 22,    // not shared here, or not any more
    Copied = 23, // number u64, kind u8, size u64. Takes the place of one that is still arriving
    Data = 24,   // bytes
    Taken = 25,  // number u64: all of it arrived
};
constexpr uint8_t kClipVersion = 1;

// Lives on the network thread.
class Clips {
public:
    using OnClip = std::function<void(const Key& peer, Clip clip)>;
    using OnState = std::function<void(const Key& peer, ClipState state)>;

    Clips(uv_loop_t* loop, hyperdht_t* dht, OnClip on_clip, OnState on_state);
    ~Clips();

    void set(const std::vector<Key>& peers);  // The PCs this one shares its clipboard with
    void send(std::shared_ptr<const Clip> clip);
    void network_changed();

    struct Link;
    // A PC asks for it with Open; `reader` is what follows the type. Null: refused, and the stream is closing.
    // Every later message of the stream goes to on_message(), and closed() must be called when it has closed.
    std::shared_ptr<Link> accept(hyperdht_stream_t* stream, const Key& peer, Reader& reader);
    static void on_message(Link& link, std::span<const uint8_t> message);
    static void closed(Link& link);

private:
    struct Peer {
        std::optional<ClipState> state;
        bool dialing = false;
        std::vector<std::shared_ptr<Link>> links;  // Two when both PCs connected at once
        std::shared_ptr<const Clip> pending;       // Not reported as taken yet
        uint64_t number = 0;
        int attempts = 0;
    };

    void show(const Key& key, Peer& peer, ClipState state);
    void dial(const Key& key, Peer& peer);
    void open(const Key& key, const hyperdht_connection_t* connection);
    void ready(Link& link);
    void deliver(Peer& peer);
    bool take(Link& link, std::span<const uint8_t> message);
    void lost(Link& link);
    static void pump(Link& link);
    static void write(Link& link, const Writer& message);
    static void leave(Link& link, bool say);

    uv_loop_t* loop_;
    hyperdht_t* dht_;
    OnClip on_clip_;
    OnState on_state_;
    std::map<Key, Peer> peers_;
    uint64_t last_number_ = 0;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace beam
