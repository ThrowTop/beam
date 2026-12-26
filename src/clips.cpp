#include "clips.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace beam {

namespace {

constexpr size_t kChunk = 64 * 1024;
constexpr size_t kWindow = 4 * 1024 * 1024;   // Unacknowledged bytes
constexpr int kMaxAttempts = 2;               // To deliver one copy: the first connection may be dead without knowing it.
constexpr uint64_t kSettled = 60 * 1000;      // A connection that lasted this long is worth making again at once.

}  // namespace

struct Clips::Link : std::enable_shared_from_this<Link> {
    Clips* owner = nullptr;  // Null once this PC no longer shares with that one
    std::shared_ptr<Link> self;  // Dialed: until the stream has closed
    Key peer{};
    hyperdht_stream_t* stream = nullptr;
    bool dialed = false, ready = false, ending = false, off = false;
    uint64_t since = 0;

    std::shared_ptr<const Clip> sending;
    uint64_t number = 0;
    size_t offset = 0, in_flight = 0;

    std::optional<Clip> coming;
    uint64_t coming_number = 0;
    size_t coming_size = 0;
};

Clips::Clips(uv_loop_t* loop, hyperdht_t* dht, OnClip on_clip, OnState on_state)
    : loop_(loop), dht_(dht), on_clip_(std::move(on_clip)), on_state_(std::move(on_state)) {}

Clips::~Clips() {
    for (auto& [key, peer] : peers_)
        for (const auto& link : std::exchange(peer.links, {})) {
            link->owner = nullptr;
            leave(*link, false);
        }
}

void Clips::set(const std::vector<Key>& wanted) {
    for (auto it = peers_.begin(); it != peers_.end();) {
        if (std::ranges::contains(wanted, it->first)) {
            ++it;
            continue;
        }
        for (const auto& link : std::exchange(it->second.links, {})) {
            link->owner = nullptr;
            leave(*link, true);
        }
        it = peers_.erase(it);
    }
    for (const Key& key : wanted)
        if (const auto [it, added] = peers_.try_emplace(key); added) dial(key, it->second);
}

void Clips::send(std::shared_ptr<const Clip> clip) {
    if (clip->bytes.empty() || clip->bytes.size() > kMaxClip) return;
    ++last_number_;
    for (auto& [key, peer] : peers_) {
        peer.pending = clip;
        peer.number = last_number_;
        peer.attempts = 0;
        if (peer.links.empty()) dial(key, peer);
        else deliver(peer);
    }
}

void Clips::network_changed() {
    for (auto& [key, peer] : peers_)
        if (peer.links.empty()) dial(key, peer);
}

void Clips::show(const Key& key, Peer& peer, ClipState state) {
    if (std::exchange(peer.state, state) != state) on_state_(key, state);
}

// Connections

void Clips::dial(const Key& key, Peer& peer) {
    if (peer.dialing) return;
    peer.dialing = true;
    ++peer.attempts;
    show(key, peer, ClipState::Connecting);
    struct Dial {
        Clips* self;
        std::weak_ptr<bool> alive;
        Key key;
    };
    auto* dial = new Dial{this, alive_, key};
    const int result = !dht_ ? -1 : hyperdht_connect(dht_, key.data(), [](int error, const hyperdht_connection_t* connection, void* data) {
        const std::unique_ptr<Dial> dial(static_cast<Dial*>(data));
        if (dial->alive.expired()) return;
        Clips& self = *dial->self;
        const auto it = self.peers_.find(dial->key);
        if (it == self.peers_.end() || !it->second.dialing) return;  // Switched off meanwhile
        it->second.dialing = false;
        if (error == 0) return self.open(dial->key, connection);
        if (!it->second.links.empty()) return;
        it->second.pending.reset();
        self.show(dial->key, it->second, ClipState::Offline);
    }, dial);
    if (result == 0) return;
    delete dial;
    peer.dialing = false;
    peer.pending.reset();
    show(key, peer, ClipState::Offline);
}

void Clips::open(const Key& key, const hyperdht_connection_t* connection) {
    auto link = std::make_shared<Link>();
    link->owner = this;
    link->peer = key;
    link->dialed = true;
    link->since = uv_now(loop_);
    link->stream = hyperdht_stream_open(dht_, connection,
        [](void* data) { write(*static_cast<Link*>(data), Writer(ClipType::Open).u8(kClipVersion)); },
        [](const uint8_t* bytes, size_t size, void* data) { on_message(*static_cast<Link*>(data), {bytes, size}); },
        [](void* data) {
            const auto link = std::exchange(static_cast<Link*>(data)->self, nullptr);
            closed(*link);
        }, link.get());
    Peer& peer = peers_.at(key);
    if (!link->stream) {
        peer.pending.reset();
        return show(key, peer, ClipState::Offline);
    }
    link->self = link;
    peer.links.push_back(std::move(link));
}

std::shared_ptr<Clips::Link> Clips::accept(hyperdht_stream_t* stream, const Key& key, Reader& reader) {
    auto link = std::make_shared<Link>();
    link->peer = key;
    link->stream = stream;
    link->since = uv_now(loop_);
    const bool same = reader.u8() == kClipVersion && reader.complete();
    const auto it = peers_.find(key);
    if (it == peers_.end() || !same) {
        leave(*link, true);
        return nullptr;
    }
    // It would not connect again if the one from before still worked.
    for (const auto& other : std::vector(it->second.links))
        if (!other->dialed) leave(*other, false);
    link->owner = this;
    it->second.links.push_back(link);
    write(*link, Writer(ClipType::Ready));
    ready(*link);
    return link;
}

void Clips::ready(Link& link) {
    link.ready = true;
    Peer& peer = peers_.at(link.peer);
    show(link.peer, peer, ClipState::Shared);
    deliver(peer);
}

void Clips::leave(Link& link, bool say) {
    if (std::exchange(link.ending, true) || !link.stream) return;
    if (say) write(link, Writer(ClipType::Off));
    hyperdht_stream_close(link.stream);
}

void Clips::closed(Link& link) {
    link.stream = nullptr;
    link.ending = true;
    link.sending.reset();
    link.coming.reset();
    if (link.owner) link.owner->lost(link);
}

void Clips::lost(Link& link) {
    const auto it = peers_.find(link.peer);
    if (it == peers_.end()) return;
    Peer& peer = it->second;
    std::erase_if(peer.links, [&](const auto& one) { return one.get() == &link; });
    if (!peer.links.empty()) return deliver(peer);
    if (!link.off && ((peer.pending && peer.attempts < kMaxAttempts) || (link.dialed && link.ready && uv_now(loop_) - link.since > kSettled)))
        return dial(link.peer, peer);
    peer.pending.reset();
    if (!peer.dialing) show(link.peer, peer, link.off ? ClipState::OffThere : ClipState::Offline);
}

// Sending

void Clips::write(Link& link, const Writer& message) {
    if (link.stream) hyperdht_stream_write(link.stream, message.data().data(), message.data().size());
}

void Clips::deliver(Peer& peer) {
    if (!peer.pending) return;
    // The newest connection: an older one may be dead without knowing it.
    const auto it = std::ranges::find_if(peer.links.rbegin(), peer.links.rend(), [](const auto& link) { return link->ready && !link->ending; });
    if (it == peer.links.rend() || (*it)->number == peer.number) return;
    Link& link = **it;
    link.sending = peer.pending;
    link.number = peer.number;
    link.offset = 0;
    write(link, Writer(ClipType::Copied).u64(peer.number).u8(uint8_t(peer.pending->kind)).u64(peer.pending->bytes.size()));
    pump(link);
}

void Clips::pump(Link& link) {
    struct Sent {
        std::weak_ptr<Link> link;
        size_t size;
    };
    while (link.sending && link.stream && !link.ending && link.in_flight < kWindow) {
        const auto part = std::span(link.sending->bytes).subspan(link.offset);
        const size_t size = std::min(kChunk, part.size());
        const Writer message = std::move(Writer(ClipType::Data).bytes(part.data(), size));
        auto* sent = new Sent{link.weak_from_this(), size};
        if (hyperdht_stream_write_with_drain(link.stream, message.data().data(), message.data().size(), [](hyperdht_stream_t*, void* data) {
                const std::unique_ptr<Sent> sent(static_cast<Sent*>(data));
                const auto link = sent->link.lock();
                if (!link) return;
                link->in_flight -= sent->size;
                pump(*link);
            }, sent) < 0) {
            delete sent;
            return;  // The stream is closing.
        }
        link.in_flight += size;
        link.offset += size;
        if (link.offset == link.sending->bytes.size()) link.sending.reset();
    }
}

// Receiving

void Clips::on_message(Link& link, std::span<const uint8_t> message) {
    if (message.empty() || link.ending || !link.owner) return;  // Empty: keep-alive
    const auto keep = link.shared_from_this();
    if (link.owner->take(link, message)) return;
    link.ending = true;  // It breaks the rules, or is newer.
    if (link.stream) hyperdht_stream_destroy(link.stream);
}

bool Clips::take(Link& link, std::span<const uint8_t> message) {
    Reader reader(message.subspan(1));
    const auto type = ClipType(message[0]);
    if (type == ClipType::Off) {
        link.off = true;
        leave(link, false);
        Peer& peer = peers_.at(link.peer);
        peer.pending.reset();
        show(link.peer, peer, ClipState::OffThere);
        return true;
    }
    if (!link.ready) {
        if (!link.dialed || type != ClipType::Ready || !reader.complete()) return false;
        ready(link);
        return true;
    }
    switch (type) {
        case ClipType::Copied: {
            link.coming.reset();
            link.coming_number = reader.u64();
            const uint8_t kind = reader.u8();
            const uint64_t size = reader.u64();
            if (!reader.complete() || size == 0 || size > kMaxClip || kind < 1 || kind > 2) return false;
            link.coming_size = size_t(size);
            link.coming = Clip{Clip::Kind(kind), {}};
            return true;
        }
        case ClipType::Data: {
            const auto bytes = reader.rest();
            if (!link.coming || bytes.empty() || bytes.size() > link.coming_size - link.coming->bytes.size()) return false;
            link.coming->bytes.insert(link.coming->bytes.end(), bytes.begin(), bytes.end());
            if (link.coming->bytes.size() < link.coming_size) return true;
            write(link, Writer(ClipType::Taken).u64(link.coming_number));
            Clip clip = std::move(*link.coming);
            link.coming.reset();
            on_clip_(link.peer, std::move(clip));
            return true;
        }
        case ClipType::Taken: {
            const uint64_t number = reader.u64();
            if (!reader.complete()) return false;
            Peer& peer = peers_.at(link.peer);
            if (number == peer.number) peer.pending.reset();
            return true;
        }
        default:
            return false;
    }
}

}  // namespace beam
