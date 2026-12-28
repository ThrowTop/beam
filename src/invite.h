#pragma once
// Pairing with a code that works once. One PC shows it, the other one's owner types it, and the first one's owner says yes.
//
// Everything about the meeting comes from the code: the key the inviting PC listens on, and the only key it lets in. So both
// sides know that the other one has the code, and nobody without it gets as far as a connection. The PCs then tell each
// other their real keys, which later connections prove. The code is over with the first PC that asks.

#include <uv.h>

#include <hyperdht/hyperdht.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "config.h"
#include "wire.h"

namespace beam {

// "K7QM-2XRP-9DTW": 60 random bits. Letters that look like digits do not occur, and are read as those digits.
std::string new_invite_code();

struct Invite {
    Key host{};   // Seeds of the two keys
    Key guest{};
    bool operator==(const Invite&) const = default;
};
// Slow on purpose (about 0.1 s): the network sees the host's public key, and nobody may find the code from it.
// Nothing for what is not a code, or without memory for it.
std::optional<Invite> open_invite_code(std::string_view text);

struct InviteEvent {
    enum class Kind {
        Ready,   // Host: other PCs can use the code now.
        Asked,   // Host: this PC used the code and waits for answer().
        Gone,    // Host: it no longer waits.
        Asking,  // Guest: connected, the other owner has to say yes.
        Paired,  // Guest: yes, from this PC.
        Failed,  // text. The code is over.
    };
    Kind kind;
    Invite invite;  // Which one: the owner may have gone on to the next.
    Peer peer{};    // Its name is one that usable_name() takes.
    std::string text{};
};

// After the greeting both are: key[32], name. From somebody hostile, so nothing for what is not exactly that.
std::optional<Peer> read_invited(Reader& reader);

// Lives on the network thread. One invitation of our own and one of another PC at a time.
class Invites {
public:
    using OnEvent = std::function<void(InviteEvent)>;
    Invites(hyperdht_t* dht, OnEvent on_event) : dht_(dht), on_event_(std::move(on_event)) {}
    ~Invites();

    // `own`: this PC, as the other one will know it.
    void host(std::optional<Invite> invite, Peer own);  // Nothing: ends it.
    void answer(bool yes);
    void join(std::optional<Invite> invite, Peer own);

    struct Side;

private:
    hyperdht_t* dht_;
    OnEvent on_event_;
    std::shared_ptr<Side> host_, guest_;
};

}  // namespace beam
