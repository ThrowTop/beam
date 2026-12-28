// Pairing with a code, between nodes in this process over the public DHT, and with PCs that misbehave.

#include <uv.h>

#include <windows.h>

#include <sodium.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "discovery.h"
#include "node.h"

using namespace beam;
using Kind = InviteEvent::Kind;
using Bytes = std::vector<uint8_t>;

namespace {

std::atomic<int> failures = 0;

bool check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok    " : "FAILED", what.c_str());
    std::fflush(stdout);
    if (!ok) ++failures;
    return ok;
}

template <class Test>
bool wait_for(Test test, int seconds = 40) {
    const uint64_t end = GetTickCount64() + uint64_t(seconds) * 1000;
    while (!test()) {
        if (GetTickCount64() > end) return false;
        Sleep(20);
    }
    return true;
}

struct Pc {
    std::mutex mutex;
    std::vector<InviteEvent> events;
    Key key{};
    std::unique_ptr<Node> node;

    explicit Pc(uint8_t number) {
        NodeOptions options;
        randombytes_buf(options.seed.data(), options.seed.size());
        options.seed[0] = number;
        hyperdht_keypair_t keys;
        hyperdht_keypair_from_seed(&keys, options.seed.data());
        std::memcpy(key.data(), keys.public_key, key.size());
        options.on_invite = [this](InviteEvent event) {
            std::lock_guard lock(mutex);
            events.push_back(std::move(event));
        };
        std::string error;
        node = Node::start(std::move(options), error);
        if (!node) std::printf("%s\n", error.c_str()), std::exit(1);
    }
    ~Pc() { node.reset(); }
    std::optional<InviteEvent> last(Kind kind, const Invite& invite) {
        std::lock_guard lock(mutex);
        for (const auto& event : events)
            if (event.kind == kind && event.invite == invite) return event;
        return std::nullopt;
    }
    bool sees(Kind kind, const Invite& invite, int seconds = 40) { return wait_for([&] { return last(kind, invite).has_value(); }, seconds); }
};

// Somebody who has a key and says whatever the test wants.
struct Raw {
    Invite invite;
    Bytes message;
    std::atomic<bool> connected = false, closed = false, failed = false, stop = false;
    hyperdht_t* dht = nullptr;
    hyperdht_stream_t* stream = nullptr;
    std::thread thread;

    Raw(Invite from, Bytes say) : invite(from), message(std::move(say)), thread([this] { run(); }) {}
    ~Raw() {
        stop = true;
        thread.join();
    }
    void run() {
        uv_loop_t loop;
        uv_loop_init(&loop);
        hyperdht_opts_t options;
        hyperdht_opts_default(&options);
        options.use_public_bootstrap = 1;
        options.ephemeral = 2;
        dht = hyperdht_create(&loop, &options);
        hyperdht_bind(dht, 0);
        hyperdht_keypair_t own, host;
        hyperdht_keypair_from_seed(&own, invite.guest.data());
        hyperdht_keypair_from_seed(&host, invite.host.data());
        hyperdht_connect_opts_t connect;
        hyperdht_connect_opts_default(&connect);
        connect.keypair = &own;
        hyperdht_connect_ex(dht, host.public_key, &connect, [](int error, const hyperdht_connection_t* connection, void* data) {
            auto* raw = static_cast<Raw*>(data);
            if (error != 0) return raw->failed.store(true);
            raw->stream = hyperdht_stream_open(raw->dht, connection, [](void* data) {
                auto* raw = static_cast<Raw*>(data);
                raw->connected = true;
                hyperdht_stream_write(raw->stream, raw->message.data(), raw->message.size());
            }, [](const uint8_t*, size_t, void*) {}, [](void* data) {
                static_cast<Raw*>(data)->stream = nullptr;
                static_cast<Raw*>(data)->closed = true;
            }, raw);
        }, this);
        while (!stop) {
            uv_run(&loop, UV_RUN_NOWAIT);
            Sleep(2);
        }
        if (stream) hyperdht_stream_destroy(stream);
        hyperdht_destroy_force(dht, nullptr, nullptr);
        for (int i = 0; i < 1000 && uv_loop_alive(&loop); ++i) {
            uv_run(&loop, UV_RUN_NOWAIT);
            Sleep(1);
        }
        if (!uv_loop_alive(&loop)) hyperdht_free(dht);
    }
};

Bytes hello(uint8_t version, const Key& key, const std::string& name) {
    return Writer(uint8_t(1)).u8(version).bytes(key.data(), key.size()).text(name).data();
}

void codes() {
    const std::string code = new_invite_code();
    const auto invite = open_invite_code(code);
    check(code.size() == 14 && invite && invite->host != invite->guest && new_invite_code() != code, "a code, and its keys");
    check(open_invite_code(" k7qm 2xrp-9dt1\r\n") == open_invite_code("K7QM-2XRP-9DTL") && open_invite_code("0000-0000-0000") == open_invite_code("oOoOoOoOoOoO"),
          "typed another way");
    check(!open_invite_code("") && !open_invite_code("K7QM-2XRP-9DT") && !open_invite_code("K7QM-2XRP-9DTWW") && !open_invite_code("K7QM-2XRP-9DTU"),
          "what is not a code");
    LARGE_INTEGER from, to, frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&from);
    const std::string number = pair_number(Key{1}, Key{2});
    QueryPerformanceCounter(&to);
    check(number.size() == 19 && number == pair_number(Key{2}, Key{1}) && number != pair_number(Key{1}, Key{3}), "the number for PCs on one network");
    std::printf("       it takes %lld ms\n", (to.QuadPart - from.QuadPart) * 1000 / frequency.QuadPart);
}

}  // namespace

int main() {
    if (sodium_init() < 0) return 1;
    codes();
    Pc host(1), guest(2);
    const auto fresh = [&] {
        const Invite invite = *open_invite_code(new_invite_code());
        host.node->host_invite(invite, "desk");
        check(host.sees(Kind::Ready, invite), "the code can be used");
        return invite;
    };

    const Invite first = fresh();
    guest.node->join_invite(first, "laptop");
    if (check(host.sees(Kind::Asked, first), "the host is asked")) {
        const Peer who = host.last(Kind::Asked, first)->peer;
        check(who.key == guest.key && who.name == "laptop", "with the guest's key and name");
        check(guest.sees(Kind::Asking, first), "the guest waits");
        Sleep(500);
        check(!guest.last(Kind::Paired, first), "nothing is paired before the host's owner says yes");
        {
            Raw second(first, hello(1, Key{9}, "thief"));
            check(!wait_for([&] { return second.connected.load(); }, 8), "nobody else gets in once somebody asks");
        }
        host.node->answer_invite(true);
        check(guest.sees(Kind::Paired, first) && guest.last(Kind::Paired, first)->peer.key == host.key && guest.last(Kind::Paired, first)->peer.name == "desk",
              "yes pairs the guest");
    }
    Pc late(3);
    late.node->join_invite(first, "late");
    check(late.sees(Kind::Failed, first, 90) && !late.last(Kind::Asking, first), "a used code is over");

    const Invite refused = fresh();
    guest.node->join_invite(refused, "laptop");
    host.sees(Kind::Asked, refused);
    host.node->answer_invite(false);
    check(guest.sees(Kind::Failed, refused) && !guest.last(Kind::Paired, refused), "no pairs nothing");

    const Invite left = fresh();
    guest.node->join_invite(left, "laptop");
    host.sees(Kind::Asked, left);
    guest.node->join_invite(std::nullopt, "");
    check(host.sees(Kind::Gone, left), "a guest that gives up takes the question back");

    const Invite hostile = fresh();
    {
        Invite wrong = hostile;
        wrong.guest[0] ^= 1;
        Raw stranger(wrong, hello(1, Key{9}, "stranger"));
        check(!wait_for([&] { return stranger.connected.load(); }, 8), "the host's key alone does not get in");
    }
    for (const auto& [message, what] : {std::pair{hello(1, Key{9}, "..\\up"), "a name that is a path"}, {hello(1, Key{9}, ""), "no name"},
                                        {hello(1, host.key, "me"), "the host's own key"}, {hello(2, Key{9}, "new"), "another version"},
                                        {Bytes{1, 1, 5}, "a message cut short"}, {Bytes{2}, "an answer from a guest"}}) {
        Raw raw(hostile, message);
        check(wait_for([&] { return raw.connected && raw.closed; }), std::string("hung up on: ") + what);
    }
    check(!host.last(Kind::Asked, hostile), "and the owner was not asked");
    guest.node->join_invite(hostile, "laptop");
    check(host.sees(Kind::Asked, hostile), "the code still works after that");
    std::printf(failures ? "%d checks failed\n" : "pairing with a code: passed\n", failures.load());
    return failures ? 1 : 0;
}
