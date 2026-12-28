#include "invite.h"

#include <sodium.h>

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

#include "discovery.h"

namespace beam {

namespace {

enum class InviteType : uint8_t {
    Hello = 1,  // Guest: version u8, key[32], name
    Yes = 2,    // Host: key[32], name
    No = 3,
};
constexpr uint8_t kInviteVersion = 1;
constexpr size_t kMaxGuests = 4;  // Connections at once, before one of them asks
constexpr int kMaxAttempts = 3;

constexpr std::string_view kLetters = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
constexpr size_t kCodeLetters = 12;

const char* failure_text(int error) {
    switch (error) {
        case HYPERDHT_ERR_PEER_NOT_FOUND:
        case HYPERDHT_ERR_NO_ADDRESSES: return "No PC shows this code now. A code works once, and only while the other PC shows it.";
        case HYPERDHT_ERR_HOLEPUNCH_FAILED:
        case HYPERDHT_ERR_HOLEPUNCH_TIMEOUT: return "The two networks do not allow a direct connection.";
        default: return "The other PC did not answer. Try the code it shows now.";
    }
}

}  // namespace

std::string new_invite_code() {
    std::string code;
    for (size_t i = 0; i < kCodeLetters; ++i) {
        if (i > 0 && i % 4 == 0) code += '-';
        code += kLetters[randombytes_uniform(uint32_t(kLetters.size()))];
    }
    return code;
}

std::optional<Invite> open_invite_code(std::string_view text) {
    std::string code;
    for (char c : text) {
        if (c == ' ' || c == '-' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
        if (c == 'O') c = '0';
        if (c == 'I' || c == 'L') c = '1';
        if (!kLetters.contains(c) || code.size() == kCodeLetters) return std::nullopt;
        code += c;
    }
    if (code.size() != kCodeLetters) return std::nullopt;
    static constexpr unsigned char salt[crypto_pwhash_SALTBYTES + 1] = "beam invite code";
    std::array<uint8_t, 64> seeds;
    if (crypto_pwhash(seeds.data(), seeds.size(), code.data(), code.size(), salt, crypto_pwhash_OPSLIMIT_INTERACTIVE,
                      crypto_pwhash_MEMLIMIT_INTERACTIVE, crypto_pwhash_ALG_ARGON2ID13) != 0)
        return std::nullopt;
    Invite invite;
    std::copy_n(seeds.begin(), 32, invite.host.begin());
    std::copy_n(seeds.begin() + 32, 32, invite.guest.begin());
    sodium_memzero(seeds.data(), seeds.size());
    return invite;
}

std::optional<Peer> read_invited(Reader& reader) {
    Peer peer{reader.hash(), reader.text()};
    if (!reader.complete() || !usable_name(peer.name)) return std::nullopt;
    return peer;
}

// The host or the guest of one invitation. Its streams and the server keep it until they have closed.
struct Invites::Side : std::enable_shared_from_this<Side> {
    struct Link : std::enable_shared_from_this<Link> {
        std::shared_ptr<Side> side;
        hyperdht_stream_t* stream = nullptr;
        std::shared_ptr<Link> self;  // Until the stream has closed
    };

    hyperdht_t* dht = nullptr;
    OnEvent on_event;
    bool is_host = false;
    Invite invite;
    Peer own;
    hyperdht_server_t* server = nullptr;
    std::vector<std::shared_ptr<Link>> links;
    std::shared_ptr<Link> asked;
    int attempts = 0;
    bool done = false;  // No more events.

    void emit(InviteEvent::Kind kind, Peer peer = {}, std::string text = {}) {
        if (!done) on_event({kind, invite, std::move(peer), std::move(text)});
    }

    void fail(std::string text) {
        emit(InviteEvent::Kind::Failed, {}, std::move(text));
        end();
    }

    void end() {
        if (std::exchange(done, true)) return;
        asked.reset();
        for (const auto& link : std::vector(links))
            if (link->stream) hyperdht_stream_destroy(link->stream);
        close_server();
    }

    void close_server() {
        if (!server) return;
        // Its callbacks point here until it is closed.
        hyperdht_server_close(std::exchange(server, nullptr), [](void* data) { delete static_cast<std::shared_ptr<Side>*>(data); },
                              new std::shared_ptr(shared_from_this()));
    }

    // Host

    void listen() {
        hyperdht_keypair_t keys, guest;
        hyperdht_keypair_from_seed(&guest, invite.guest.data());
        std::copy_n(guest.public_key, guest_key.size(), guest_key.begin());
        hyperdht_keypair_zero(&guest);
        hyperdht_keypair_from_seed(&keys, invite.host.data());
        server = hyperdht_server_create(dht);
        hyperdht_server_set_firewall(server, [](const uint8_t* key, const char*, uint16_t, void* data) {
            const auto* self = static_cast<Side*>(data);
            return self->done || self->asked || self->links.size() >= kMaxGuests ||
                   sodium_memcmp(key, self->guest_key.data(), self->guest_key.size()) != 0 ? 1 : 0;
        }, this);
        hyperdht_server_on_listening(server, [](void* data) { static_cast<Side*>(data)->emit(InviteEvent::Kind::Ready); }, this);
        const int result = hyperdht_server_listen(server, &keys, [](const hyperdht_connection_t* connection, void* data) {
            static_cast<Side*>(data)->open(connection);
        }, this);
        hyperdht_keypair_zero(&keys);
        if (result != 0) fail("The network does not work. Try again.");
    }
    Key guest_key{};

    void answer(bool yes) {
        if (done || !asked) return;
        const auto link = std::exchange(asked, nullptr);
        write(*link, yes ? std::move(Writer(InviteType::Yes).bytes(own.key.data(), own.key.size()).text(own.name)) : Writer(InviteType::No));
        std::erase(links, link);  // end() must leave it alone: the answer is still on its way.
        if (link->stream) hyperdht_stream_close(link->stream);
        end();
    }

    // Guest

    void dial() {
        ++attempts;
        hyperdht_keypair_t keys, host;
        hyperdht_keypair_from_seed(&keys, invite.guest.data());
        hyperdht_keypair_from_seed(&host, invite.host.data());
        hyperdht_connect_opts_t options;
        hyperdht_connect_opts_default(&options);
        options.keypair = &keys;
        auto* self = new std::shared_ptr(shared_from_this());
        const int result = hyperdht_connect_ex(dht, host.public_key, &options, [](int error, const hyperdht_connection_t* connection, void* data) {
            const std::unique_ptr<std::shared_ptr<Side>> self(static_cast<std::shared_ptr<Side>*>(data));
            Side& side = **self;
            if (side.done) return;
            if (error == 0) side.open(connection);
            else if (side.attempts < kMaxAttempts) side.dial();
            else side.fail(failure_text(error));
        }, self);
        hyperdht_keypair_zero(&keys);
        hyperdht_keypair_zero(&host);
        if (result == 0) return;
        delete self;
        fail(failure_text(result));
    }

    // Both

    void open(const hyperdht_connection_t* connection) {
        if (done) return;
        auto link = std::make_shared<Link>();
        link->side = shared_from_this();
        links.push_back(link);
        link->stream = hyperdht_stream_open(dht, connection, [](void* data) {
            auto* link = static_cast<Link*>(data);
            Side& side = *link->side;
            if (side.done || side.is_host) return;
            side.write(*link, Writer(InviteType::Hello).u8(kInviteVersion).bytes(side.own.key.data(), side.own.key.size()).text(side.own.name));
            side.emit(InviteEvent::Kind::Asking);
        }, [](const uint8_t* bytes, size_t size, void* data) {
            const auto link = static_cast<Link*>(data)->shared_from_this();
            const auto side = link->side;
            if (size == 0 || side->done || !link->stream) return;  // Empty: keep-alive
            if (!side->on_message(link, {bytes, size}) && link->stream) hyperdht_stream_destroy(link->stream);
        }, [](void* data) {
            const auto link = std::exchange(static_cast<Link*>(data)->self, nullptr);
            const auto side = std::exchange(link->side, nullptr);
            link->stream = nullptr;
            side->closed(link);
        }, link.get());
        if (link->stream) {
            link->self = link;
            return;
        }
        std::erase(links, link);
        if (!is_host) fail(failure_text(HYPERDHT_ERR_CONNECTION_FAILED));
    }

    void closed(const std::shared_ptr<Link>& link) {
        std::erase(links, link);
        if (done) return;
        if (!is_host) return fail("The connection to the other PC was lost. Try the code it shows now.");
        if (asked != link) return;
        emit(InviteEvent::Kind::Gone);
        end();
    }

    void write(Link& link, const Writer& message) {
        if (link.stream) hyperdht_stream_write(link.stream, message.data().data(), message.data().size());
    }

    // False: it breaks the rules.
    bool on_message(const std::shared_ptr<Link>& link, std::span<const uint8_t> message) {
        Reader reader(message.subspan(1));
        const auto type = InviteType(message[0]);
        if (is_host) {
            if (type != InviteType::Hello || asked || reader.u8() != kInviteVersion) return false;
            const auto peer = read_invited(reader);
            if (!peer || peer->key == own.key) return false;
            asked = link;
            for (const auto& other : std::vector(links))
                if (other != link && other->stream) hyperdht_stream_destroy(other->stream);
            emit(InviteEvent::Kind::Asked, *peer);
            return true;
        }
        if (type == InviteType::No && reader.complete()) {
            fail("The other PC did not allow it.");
            return true;
        }
        const auto peer = read_invited(reader);
        if (type != InviteType::Yes || !peer || peer->key == own.key) return false;
        emit(InviteEvent::Kind::Paired, *peer);
        end();
        return true;
    }
};

Invites::~Invites() {
    if (host_) host_->end();
    if (guest_) guest_->end();
}

void Invites::host(std::optional<Invite> invite, Peer own) {
    if (host_) std::exchange(host_, nullptr)->end();
    if (!invite) return;
    host_ = std::make_shared<Side>();
    host_->dht = dht_;
    host_->on_event = on_event_;
    host_->is_host = true;
    host_->invite = *invite;
    host_->own = std::move(own);
    host_->listen();
}

void Invites::answer(bool yes) {
    if (host_) host_->answer(yes);
}

void Invites::join(std::optional<Invite> invite, Peer own) {
    if (guest_) std::exchange(guest_, nullptr)->end();
    if (!invite) return;
    guest_ = std::make_shared<Side>();
    guest_->dht = dht_;
    guest_->on_event = on_event_;
    guest_->invite = *invite;
    guest_->own = std::move(own);
    guest_->dial();
}

}  // namespace beam
