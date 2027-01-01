#include "node.h"

#include <uv.h>  // Brings in winsock2.h and windows.h in the right order.

#include <iphlpapi.h>
#include <ws2tcpip.h>
#include <netioapi.h>

#include <hyperdht/hyperdht.h>
#include <sodium.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <future>
#include <mutex>
#include <stop_token>
#include <thread>

#include "awake.h"
#include "background.h"
#include "clips.h"
#include "folder_files.h"
#include "folders.h"
#include "invite.h"
#include "tunnel.h"
#include "wire.h"

namespace beam {

namespace fs = std::filesystem;

namespace {

// Wire format, version 1. Each message is one encrypted stream frame: a type byte, then its fields,
// little-endian. One file at a time: Offer, Accept, Begin, Data..., End or Cancel. The receiver ends
// every offer with exactly one Have, Stored or Refuse, in the order of the offers; a Refuse can come at any point after the Offer.
// The next Offer comes after that, or right after the End of a small file. The stream already authenticates every byte; the only hash is over the part
// a resumed file already has, which shows it is still the same file. Both PCs keep it while the bytes pass, so after a lost
// connection there is next to nothing to read. After a restart of beam both read at the same time, from Checking on, and only as
// much as the receiver noted to be safe on its drive: after a power cut the rest can be there without its contents.
//
// Added later, without a new version. A Begin before the first Offer is the plan, everything the sender is going to offer:
// last u8 (0: more of it follows), total u64, then repeated: size u64, modified u64, length u16, name. Older receivers ignore
// it. Only a sender that sent one gets Full or, for an Offer, Checking.
// Verify is answered with Checking and then Sum, or with Refuse. An older receiver hangs up.
// Cancel can carry a byte: 1 when the owner cancelled the whole send. The connection ends after it.
constexpr uint8_t kVersion = 1;
enum class Type : uint8_t {
    Offer = 1,   // version u8, size u64, modified u64, name (UTF-8)
    Accept = 2,  // offset u64, hash[32] of the bytes before it
    Have = 3,    // the receiver already has this file
    Refuse = 4,  // reason (UTF-8); the receiver ignores this file's remaining data
    Begin = 5,   // offset u64: the accepted one, or 0 when the hash did not match
    Data = 6,    // bytes
    End = 7,
    Stored = 8,
    Cancel = 9,  // the sender gives up on this file; answered with Refuse
    Full = 11,      // reason (UTF-8); the plan does not fit on the receiver's drive, and nothing of it is taken
    Verify = 12,    // as Offer, for a file sent before
    Checking = 13,  // bytes u64: the receiver reads that much of the file now, and answers after that
    Sum = 14,       // hash[32] of the whole file
    Tunnel = 10,  // instead of the first Offer: the rest of this connection is for tunnel.h
    Clips = 20,   // the same for clips.h
};

constexpr size_t kChunk = 64 * 1024;
constexpr size_t kWindow = 8 * 1024 * 1024;  // Unacknowledged bytes; above libudx's 4 MiB window.
constexpr uint64_t kSmall = 1024 * 1024;     // The next Offer does not wait for the answer to such a file.
constexpr uint64_t kRetryDelay = 2000;       // Doubles up to the limit while keep_trying waits.
constexpr uint64_t kMaxRetryDelay = 15000;
constexpr size_t kMaxTunnels = 32;
constexpr uint64_t kPointEvery = 1 << 20;
constexpr size_t kMaxLost = 100;
constexpr int kMaxCopies = 100;  // Names like "a (2).txt" to look for
constexpr int kMaxFailures = 10;  // In a row, without any progress between them.
constexpr uint64_t kPatience = 5 * 60 * 1000;  // Without keep_trying, once bytes of a send have arrived
constexpr uint64_t kPathCheck = 3000;  // After the network changed: how long an open connection may stay silent

struct Retry;

// One send() call. Lives across reconnects.
struct Job {
    uint64_t id = 0;
    Key peer{};
    uint64_t total_size = 0;
    bool cancelled = false;
    bool verify = false;
    bool probe = false;
    std::vector<SourceFile> files;
    size_t index = 0;
    int failures = 0;
    uint64_t failing_since = 0;
    bool moved = false;  // Some of it has arrived.
    // Of the file at `index`: the hash at several places that the other PC may have reached. They count only while the file is unchanged.
    std::deque<Hasher> points;
    std::optional<FileStamp> stamp;
    Retry* retry = nullptr;
};

struct Retry {
    uv_timer_t timer{};
    Node::Impl* self = nullptr;
    std::shared_ptr<Job> job;
    std::string reason;
};

// Receiving: a file whose connection was lost, until its sender is back.
struct Lost {
    uint64_t id = 0;
    Key peer{};
    std::string name;
    FileInfo info;
    Hasher hash;  // Of what arrived
    std::optional<FileStamp> stamp;  // Of the partial file after that
};

// Why a connection is as fast as it is. Counted only while bytes move.
struct Meter {
    bool local = false;  // The other PC is on this network.
    uint64_t began = 0, ended = 0;  // uv_hrtime of the first and the last bytes
    uint64_t bytes = 0;
    uint64_t drive = 0;  // Nanoseconds this PC's drive took
    uint64_t samples = 0, window = 0;  // Sending: how often, and how often not the network but the window was full
    hyperdht_stream_stats_t stats{};   // The last ones
};
constexpr uint64_t kWorthMeasuring = 1 << 20;

// One connection. Kept alive by Impl::links and by hashing in progress.
struct Link : std::enable_shared_from_this<Link> {
    Node::Impl* node = nullptr;
    hyperdht_stream_t* stream = nullptr;  // Null once closed.
    Key peer{};
    std::shared_ptr<Job> job;  // Set when we send, null when we receive.
    uint64_t id = 0;

    File file;
    fs::path partial;  // Receiving
    fs::path target;
    std::string name;
    FileInfo info;
    uint64_t offset = 0;
    Hasher hash;  // Of the bytes before `offset`. Receiving, they are in the partial file; sending, they were read.
    enum class State { Idle, Offered, Hashing, WaitingForBegin, Moving, Ending } state = State::Idle;
    size_t in_flight = 0;
    bool cancelled = false;  // Sending: we sent Cancel and reported the failure.
    std::optional<FileStamp> stamp;  // Sending: of `file`
    struct Sent {
        std::string name;
        FileInfo info;
    };
    std::optional<Sent> before;  // Sending: all of this one is sent, and its Stored or Refuse comes before any answer to `name`.
    bool silent = false;     // Sending: nothing was confirmed since the network changed.
    std::unique_ptr<beam::Tunnel> tunnel;
    std::shared_ptr<beam::Clips::Link> clips;
    Meter meter;
    Awake awake;               // From the first file until the connection is gone
    std::stop_source hashing;  // The hash that is still wanted

    // Receiving
    uint64_t saved = 0;  // Noted as safe on the drive, or about to be
    bool saving = false;

    // Receiving: the plan
    bool planned = false;
    uint64_t needed = 0;       // Of what came so far, without what is here already
    std::string first_needed;
    std::optional<Lost> resumed;  // It goes on with this one, under its number.

    // Sending a file that continues, or verifying: our hash of the first `checked` bytes, and the other PC's
    uint64_t checked = 0;
    bool hashed = false;       // Ours is ready, or could not be read.
    std::optional<Hasher> ours;
    std::optional<Hash> theirs;
};

uint64_t saturating_add(uint64_t a, uint64_t b) { return a + b < a ? UINT64_MAX : a + b; }

// Named after who sends what, so the same file continues after a reconnect or a restart.
fs::path partial_path(const fs::path& folder, const Key& peer, const FileInfo& info, const std::string& name) {
    Hash id;
    crypto_generichash_state state;
    crypto_generichash_init(&state, nullptr, 0, id.size());
    crypto_generichash_update(&state, peer.data(), peer.size());
    crypto_generichash_update(&state, reinterpret_cast<const uint8_t*>(&info), sizeof info);
    crypto_generichash_update(&state, reinterpret_cast<const uint8_t*>(name.data()), name.size());
    crypto_generichash_final(&state, id.data(), id.size());
    return folder / L".beam" / (to_wide(to_code(id).substr(0, 32)) + L".part");
}

// Asked when a connection fails: what the DHT thinks (`online`) is some seconds old. Windows can be wrong too, except when it
// sees no network at all.
bool no_internet(bool online) {
    using Ask = DWORD(WINAPI*)(NL_NETWORK_CONNECTIVITY_HINT*);
    // Not in Windows 10 before version 2004.
    static const auto ask = reinterpret_cast<Ask>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"iphlpapi.dll"), "GetNetworkConnectivityHint")));
    NL_NETWORK_CONNECTIVITY_HINT hint{};
    if (!ask || ask(&hint) != NO_ERROR) return false;
    return hint.ConnectivityLevel == NetworkConnectivityLevelHintNone ||
           (!online && hint.ConnectivityLevel == NetworkConnectivityLevelHintLocalAccess);
}

const char* connect_error_text(int error) {
    switch (error) {
        case HYPERDHT_ERR_PEER_NOT_FOUND:
        case HYPERDHT_ERR_NO_ADDRESSES: return "not online";
        case HYPERDHT_ERR_HOLEPUNCH_FAILED:
        case HYPERDHT_ERR_HOLEPUNCH_TIMEOUT: return "the two networks do not allow a direct connection";
        case HYPERDHT_ERR_BOTH_NATS_RANDOM: return "both networks hide their ports, as mobile ones do, so a direct connection is not possible";
        case HYPERDHT_ERR_HOLEPUNCH_BUSY: return "this network needs a moment before the next attempt";
        default: return "no answer (is this PC paired there too?)";
    }
}

// Of an address that the other PC was reached at
bool on_this_network(const char* host) {
    in_addr address{};
    if (InetPtonA(AF_INET, host, &address) != 1) return false;
    const uint32_t ip = ntohl(address.s_addr);
    return ip >> 24 == 10 || ip >> 24 == 127 || ip >> 20 == 0xAC1 || ip >> 16 == 0xC0A8 || ip >> 16 == 0xA9FE;
}

std::string delay_text(uint64_t ms) { return ms == 0 ? "under 1 ms" : std::to_string(ms) + " ms"; }

std::string summary(const Meter& meter, bool sending) {
    const double seconds = std::max(0.001, double(meter.ended - meter.began) / 1e9);
    std::string text = size_text(double(meter.bytes) / seconds) + "/s " + (meter.local ? "on this network" : "over the internet") + ", " + delay_text(meter.stats.rtt_ms);
    if (meter.stats.min_rtt_ms > 0 && meter.stats.rtt_ms > 2 * meter.stats.min_rtt_ms + 20)
        text += " (" + delay_text(meter.stats.min_rtt_ms) + " without a queue on the way)";
    if (sending) {
        char resent[32];
        std::snprintf(resent, sizeof resent, ", %.1f%% sent again", 100.0 * double(meter.stats.packets_resent) / double(std::max<uint64_t>(1, meter.stats.packets_sent)));
        text += resent;
    }
    if (double(meter.drive) / 1e9 > seconds / 2) text += "; this PC's drive was the limit";
    else if (sending && meter.window > meter.samples / 2) text += "; the limit was how much beam lets be on its way";
    else if (sending) text += "; the network or the other PC was the limit";
    return text;
}

}  // namespace

struct Node::Impl {
    NodeOptions options;
    std::thread thread;
    uv_loop_t loop{};
    uv_async_t wake{};
    uv_timer_t path_check{};  // Runs only after the network changed.
    hyperdht_t* dht = nullptr;
    std::vector<std::shared_ptr<Link>> links;
    std::vector<std::shared_ptr<Job>> jobs;
    std::vector<Lost> lost;
    std::unique_ptr<Folders> folders;
    std::unique_ptr<Clips> clips;
    std::unique_ptr<Invites> invites;
    Key own_key{};
    bool stopping = false;

    std::mutex mutex;  // Guards everything below.
    std::vector<std::shared_ptr<Job>> new_jobs;
    std::vector<uint64_t> cancelled;
    std::optional<std::vector<FolderSpec>> new_folders;
    std::vector<Key> to_sync;
    std::optional<std::vector<Key>> new_clip_peers;
    std::shared_ptr<const Clip> new_clip;  // The last one counts.
    std::vector<std::function<void(Impl&)>> calls_for_loop;  // In order
    uint64_t last_id = 0;
    bool stop_requested = false;

    void emit(Event event) {
        if (options.on_event) options.on_event(event);
    }
    static Event event_of(const Link& link, Event::Kind kind, std::string text = {}) {
        return {kind, !link.job, link.id, link.peer, link.name, std::move(text), link.offset, link.info.size,
                link.job ? link.job->files.size() : 0, link.job ? link.job->total_size : 0, link.job && link.job->verify};
    }
    void emit(const Link& link, Event::Kind kind, std::string text = {}) { emit(event_of(link, kind, std::move(text))); }
    void emit(const Job& job, Event::Kind kind, std::string text = {}) {
        emit({kind, false, job.id, job.peer, {}, std::move(text), 0, 0, job.files.size(), job.total_size, job.verify});
    }
    void emit_checking(const Link& link, uint64_t size) {
        Event event = event_of(link, Event::Kind::FileChecking);
        event.done = size;
        emit(std::move(event));
    }
    uint64_t next_id() {
        std::lock_guard lock(mutex);
        return ++last_id;
    }

    // Lifecycle

    bool open(std::string& error) {
        uv_loop_init(&loop);
        uv_async_init(&loop, &wake, [](uv_async_t* handle) { static_cast<Impl*>(handle->data)->on_wake(); });
        wake.data = this;
        uv_timer_init(&loop, &path_check);
        path_check.data = this;

        hyperdht_opts_t dht_options;
        hyperdht_opts_default(&dht_options);
        dht_options.use_public_bootstrap = 1;
        // Never a full member of the DHT, which answers strangers' lookups day and night (70 wakeups a second).
        dht_options.ephemeral = 2;
        std::memcpy(dht_options.seed, options.seed.data(), options.seed.size());
        dht_options.seed_is_set = 1;
        dht = hyperdht_create(&loop, &dht_options);
        sodium_memzero(dht_options.seed, sizeof dht_options.seed);
        if (!dht) {
            error = "cannot start the network";
            return false;
        }
        if (hyperdht_bind(dht, 0) != 0) {
            error = "cannot open a UDP port";
            return false;
        }
        folders = std::make_unique<Folders>(&loop, dht, options.on_folder ? options.on_folder : [](const FolderState&) {}, options.recycle);
        clips = std::make_unique<Clips>(&loop, dht, options.on_clip ? options.on_clip : [](const Key&, Clip) {},
                                        options.on_clip_state ? options.on_clip_state : [](const Key&, ClipState) {});
        hyperdht_keypair_t own;
        hyperdht_default_keypair(dht, &own);
        std::memcpy(own_key.data(), own.public_key, own_key.size());
        hyperdht_keypair_zero(&own);
        invites = std::make_unique<Invites>(dht, options.on_invite ? options.on_invite : [](InviteEvent) {});
        hyperdht_on_network_change(dht, [](void* self) {
            if (const auto& folders = static_cast<Impl*>(self)->folders) folders->network_changed();
            if (const auto& clips = static_cast<Impl*>(self)->clips) clips->network_changed();
            static_cast<Impl*>(self)->network_changed();
        }, this);
        if (options.receive) {
            hyperdht_keypair_t keypair;
            hyperdht_default_keypair(dht, &keypair);
            hyperdht_server_t* server = hyperdht_server_create(dht);
            hyperdht_server_set_firewall(server, [](const uint8_t* key, const char*, uint16_t, void* self) {
                Key peer;
                std::memcpy(peer.data(), key, peer.size());
                auto* node = static_cast<Impl*>(self);
                if (node->options.is_paired(peer)) return 0;
                Event event{};
                event.kind = Event::Kind::Refused;
                event.peer = peer;
                node->emit(event);
                return 1;
            }, this);
            hyperdht_server_on_listening(server, [](void* self) {
                Event event{};
                event.kind = Event::Kind::Listening;
                static_cast<Impl*>(self)->emit(event);
            }, this);
            if (hyperdht_server_listen(server, &keypair, [](const hyperdht_connection_t* connection, void* self) {
                    static_cast<Impl*>(self)->open_link(connection, nullptr);
                }, this) != 0)
                error = "cannot listen";
            hyperdht_keypair_zero(&keypair);
        }
        return error.empty();
    }

    void run() {
        while (!stopping) uv_run(&loop, UV_RUN_ONCE);
        drain();
    }

    // Closing waits for the other side and the DHT. A PC that vanished must not hold up quitting, so
    // after three seconds the rest is left to process exit.
    void drain() {
        for (const auto& link : links)
            if (link->stream) hyperdht_stream_close(link->stream);
        for (const auto& job : jobs) stop_retry(*job);
        folders.reset();
        clips.reset();
        invites.reset();
        if (dht) hyperdht_destroy(dht, nullptr, nullptr);
        uv_close(reinterpret_cast<uv_handle_t*>(&wake), nullptr);
        uv_close(reinterpret_cast<uv_handle_t*>(&path_check), nullptr);
        const uint64_t deadline = uv_hrtime() + 3'000'000'000;
        while (uv_loop_alive(&loop) && uv_hrtime() < deadline) {
            if (!uv_run(&loop, UV_RUN_NOWAIT)) break;
            uv_sleep(1);
        }
        if (uv_loop_alive(&loop)) return;
        if (dht) hyperdht_free(dht);
        dht = nullptr;
        uv_loop_close(&loop);
        closed = true;
    }
    bool closed = false;

    void on_wake() {
        std::vector<std::shared_ptr<Job>> added;
        std::vector<uint64_t> removed;
        std::optional<std::vector<FolderSpec>> wanted;
        std::vector<Key> syncs;
        std::optional<std::vector<Key>> clip_peers;
        std::shared_ptr<const Clip> clip;
        std::vector<std::function<void(Impl&)>> calls;
        {
            std::lock_guard lock(mutex);
            added.swap(new_jobs);
            removed.swap(cancelled);
            wanted.swap(new_folders);
            syncs.swap(to_sync);
            clip_peers.swap(new_clip_peers);
            clip.swap(new_clip);
            calls.swap(calls_for_loop);
            stopping = stop_requested;
        }
        for (auto& job : added) {
            jobs.push_back(job);
            if (!stopping) connect(job, {});
        }
        for (const uint64_t id : removed) cancel_job(id);
        if (stopping) return;
        if (wanted) folders->set(std::move(*wanted));
        for (const Key& id : syncs) folders->sync(id);
        if (clip_peers) clips->set(*clip_peers);
        if (clip) clips->send(std::move(clip));
        for (const auto& call : calls) call(*this);
    }

    // Connections

    void cancel_job(uint64_t id) {
        const auto it = std::ranges::find(jobs, id, &Job::id);
        if (it == jobs.end()) return;
        const auto job = *it;
        jobs.erase(it);
        job->cancelled = true;
        stop_retry(*job);
        for (const auto& link : links) {
            if (link->job != job) continue;
            // It goes out after the data that is on its way already.
            if (!job->verify && link->state != Link::State::Ending) write(*link, Writer(Type::Cancel).u8(1));
            link->state = Link::State::Ending;
            link->file.close();
            link->hashing.request_stop();
            hyperdht_stream_close(link->stream);
        }
    }

    struct Dial {
        Impl* self;
        std::shared_ptr<Job> job;
    };

    void connect(const std::shared_ptr<Job>& job, std::string reason) {
        emit(*job, Event::Kind::Connecting, std::move(reason));
        auto* dial = new Dial{this, job};
        const int result = hyperdht_connect(dht, job->peer.data(), [](int error, const hyperdht_connection_t* connection, void* data) {
            const std::unique_ptr<Dial> dial(static_cast<Dial*>(data));
            if (dial->self->stopping || dial->job->cancelled) return;
            if (error != 0) dial->self->retry(dial->job, no_internet(hyperdht_is_online(dial->self->dht)) ? "this PC has no internet connection" : connect_error_text(error));
            else dial->self->open_link(connection, dial->job);
        }, dial);
        if (result != 0) {
            delete dial;
            retry(job, "cannot connect");
        }
    }

    void retry(const std::shared_ptr<Job>& job, std::string reason) {
        if (stopping || job->cancelled) return;
        if (++job->failures == 1) job->failing_since = uv_now(&loop);
        const bool enough = job->probe ? job->failures >= 2 : job->moved ? uv_now(&loop) - job->failing_since >= kPatience : job->failures >= kMaxFailures;
        if (enough && !options.keep_trying) {
            finish(job, Event::Kind::SendFailed, std::move(reason));
            return;
        }
        job->retry = new Retry{{}, this, job, std::move(reason)};
        uv_timer_init(&loop, &job->retry->timer);
        job->retry->timer.data = job->retry;
        uv_timer_start(&job->retry->timer, [](uv_timer_t* timer) {
            auto* retry = static_cast<Retry*>(timer->data);
            const auto job = retry->job;
            const std::string reason = retry->reason;
            Impl* self = retry->self;
            stop_retry(*job);
            self->connect(job, reason);
        }, std::min(kRetryDelay << std::min(job->failures - 1, 3), options.keep_trying ? kMaxRetryDelay : kRetryDelay), 0);
    }

    // Sends go on at once. An open connection may still work, as Windows also reports VPNs and new IPv6 addresses: it is asked
    // for a sign of life, and replaced when none comes.
    void network_changed() {
        if (stopping) return;
        for (const auto& job : std::vector(jobs)) {
            job->failures = 0;
            if (!job->retry) continue;  // Connected, or connecting
            const std::string reason = job->retry->reason;
            stop_retry(*job);
            connect(job, reason);
        }
        bool asked = false;
        for (const auto& link : links) {
            if (!link->job || link->state == Link::State::Ending) continue;
            link->silent = asked = true;
            // An empty message is a keep-alive, and the other PC confirms it like any other.
            const uint8_t nothing = 0;
            auto* weak = new std::weak_ptr(link);
            if (hyperdht_stream_write_with_drain(link->stream, &nothing, 0, [](hyperdht_stream_t*, void* data) {
                    const std::unique_ptr<std::weak_ptr<Link>> weak(static_cast<std::weak_ptr<Link>*>(data));
                    if (const auto link = weak->lock()) link->silent = false;
                }, weak) < 0) delete weak;
        }
        if (asked) uv_timer_start(&path_check, [](uv_timer_t* timer) { static_cast<Impl*>(timer->data)->replace_silent(); }, kPathCheck, 0);
    }

    void replace_silent() {
        for (const auto& link : std::vector(links))
            if (link->silent && link->stream) hyperdht_stream_destroy(link->stream);  // on_closed connects again.
    }

    static void stop_retry(Job& job) {
        if (!job.retry) return;
        uv_close(reinterpret_cast<uv_handle_t*>(&std::exchange(job.retry, nullptr)->timer),
                 [](uv_handle_t* handle) { delete static_cast<Retry*>(handle->data); });
    }

    void finish(const std::shared_ptr<Job>& job, Event::Kind kind, std::string reason = {}) {
        std::erase(jobs, job);
        emit(*job, kind, std::move(reason));
    }

    void open_link(const hyperdht_connection_t* connection, std::shared_ptr<Job> job) {
        auto link = std::make_shared<Link>();
        link->node = this;
        link->job = job;
        link->id = job ? job->id : next_id();
        std::memcpy(link->peer.data(), connection->remote_public_key, link->peer.size());
        link->meter.local = on_this_network(connection->peer_host);
        links.push_back(link);
        // Must happen inside the callback that handed us the connection.
        link->stream = hyperdht_stream_open(dht, connection,
            [](void* data) {
                auto* link = static_cast<Link*>(data);
                link->node->emit(*link, Event::Kind::Connected);
                if (!link->job) return;
                if (link->job->probe) return link->node->probe(*link);
                link->node->send_plan(*link);
                link->node->offer_next(*link);
            },
            [](const uint8_t* bytes, size_t size, void* data) {
                const auto link = static_cast<Link*>(data)->shared_from_this();
                if (link->tunnel) link->tunnel->on_message({bytes, size});
                else if (link->clips) Clips::on_message(*link->clips, {bytes, size});
                else if (link->state != Link::State::Ending) link->node->on_message(*link, bytes, size);
            },
            [](void* data) {
                const auto link = static_cast<Link*>(data)->shared_from_this();
                link->node->on_closed(link);
            },
            link.get());
        if (!link->stream) {
            std::erase(links, link);
            if (job) retry(job, "cannot open the connection");
        }
    }

    void probe(Link& link) {
        struct Ping {
            std::weak_ptr<Link> link;
            uint64_t sent;
        };
        auto* ping = new Ping{link.weak_from_this(), uv_hrtime()};
        const uint8_t nothing = 0;
        if (hyperdht_stream_write_with_drain(link.stream, &nothing, 0, [](hyperdht_stream_t*, void* data) {
                const std::unique_ptr<Ping> ping(static_cast<Ping*>(data));
                const auto link = ping->link.lock();
                if (!link || !link->stream || link->state == Link::State::Ending) return;
                link->state = Link::State::Ending;
                link->node->emit(*link, Event::Kind::Summary, std::string(link->meter.local ? "on this network" : "over the internet") + ", " + delay_text((uv_hrtime() - ping->sent) / 1'000'000));
                link->node->finish(link->job, Event::Kind::SendFinished);
                hyperdht_stream_close(link->stream);
            }, ping) < 0) delete ping;
    }

    void measure(Link& link, size_t bytes) {
        Meter& meter = link.meter;
        meter.ended = uv_hrtime();
        if (meter.began == 0) meter.began = meter.ended;
        meter.bytes += bytes;
        if (!link.stream || hyperdht_stream_stats(link.stream, &meter.stats) != 0) return;
        ++meter.samples;
        meter.window += meter.stats.cwnd_bytes > meter.stats.send_window_bytes;
    }

    // Once per connection, before the event that ends it.
    void summarize(Link& link) {
        if (link.meter.bytes >= kWorthMeasuring) emit(link, Event::Kind::Summary, summary(link.meter, link.job != nullptr));
        link.meter = {.local = link.meter.local};
    }

    void on_closed(const std::shared_ptr<Link>& link) {
        link->stream = nullptr;
        summarize(*link);
        if (receiving(*link)) lose(*link);
        else if (link->resumed) remember(std::move(*link->resumed));  // Lost again before that file came.
        link->file.close();
        link->hashing.request_stop();
        link->awake.set(false);
        if (link->tunnel) link->tunnel->closed();
        if (link->clips) Clips::closed(*link->clips);
        std::erase(links, link);
        if (!link->job) emit(*link, Event::Kind::Disconnected);
        if (!link->job || link->state == Link::State::Ending) return;
        if (link->cancelled) answered(*link->job);  // Its failure was reported.
        if (link->silent && !stopping) return connect(link->job, "the network changed");
        // The answer to a Verify comes at once, except from a beam that does not know it.
        if (link->job->verify && link->state == Link::State::Offered)
            return finish(link->job, Event::Kind::SendFailed, "the other PC does not answer; it needs the newest beam too");
        retry(link->job, "the connection was lost");
    }

    void write(Link& link, const Writer& message) {
        if (link.stream) hyperdht_stream_write(link.stream, message.data().data(), message.data().size());
    }

    // The other side broke the protocol, or its version is newer.
    void fail_link(Link& link, std::string reason) {
        link.file.close();
        link.state = Link::State::Ending;
        if (link.job) finish(link.job, Event::Kind::SendFailed, std::move(reason));
        else emit(link, Event::Kind::FileFailed, std::move(reason));
        if (link.stream) hyperdht_stream_close(link.stream);
    }

    void hash_file(Link& link, File file, uint64_t size, Hasher from, std::function<void(std::optional<Hasher>)> done) {
        link.state = Link::State::Hashing;
        link.hashing.request_stop();
        link.hashing = {};
        in_background(&loop, [file = std::move(file), size, from, stop = link.hashing.get_token()]() mutable { return hash_prefix(std::move(file), size, from, stop); },
                      [link = link.shared_from_this(), stop = link.hashing.get_token(), done = std::move(done)](std::optional<Hasher> hash) {
            if (link->stream && link->state == Link::State::Hashing && !stop.stop_requested()) done(hash);
        });
    }

    void on_message(Link& link, const uint8_t* data, size_t size) {
        link.silent = false;
        if (size == 0) return;  // Keep-alive
        Reader reader({data + 1, size - 1});
        const bool ok = link.job ? on_answer(link, Type(data[0]), reader)
                                 : on_request(link, Type(data[0]), reader);
        if (!ok && link.state != Link::State::Ending) fail_link(link, "unexpected message (is beam the same version on both PCs?)");
    }

    // Sending

    void send_plan(Link& link) {
        const Job& job = *link.job;
        if (job.verify || job.index >= job.files.size()) return;
        uint64_t total = 0;
        for (size_t i = job.index; i < job.files.size(); ++i) total += job.files[i].size;
        for (size_t i = job.index; i < job.files.size();) {
            Writer files(uint8_t(0));  // Its first byte is not sent.
            for (; i < job.files.size() && files.data().size() < kChunk / 2; ++i) {
                const SourceFile& file = job.files[i];
                files.u64(file.size).u64(file.modified).u16(uint16_t(file.name.size())).text(file.name);
            }
            write(link, Writer(Type::Begin).u8(i == job.files.size()).u64(total).bytes(files.data().data() + 1, files.data().size() - 1));
        }
    }

    void offer_next(Link& link) {
        Job& job = *link.job;
        link.file.close();
        link.hashing.request_stop();
        link.awake.set(job.index < job.files.size());
        for (; job.index < job.files.size(); answered(job)) {
            const SourceFile& source = job.files[job.index];
            Opened opened = open_source(source);
            if (opened.problem.empty()) return offer(link, source, std::move(opened));
            link.name = source.name;
            link.info = {source.size, 0};
            link.offset = 0;
            emit(link, Event::Kind::FileFailed, std::move(opened.problem));
        }
        link.state = Link::State::Ending;
        summarize(link);
        finish(link.job, Event::Kind::SendFinished);
        hyperdht_stream_close(link.stream);
    }

    struct Opened {
        File file;
        FileInfo info;
        std::string problem;
    };
    static Opened open_source(const SourceFile& source) {
        Opened opened{File::open_read(source.path), {}, {}};
        if (!opened.file) opened.problem = last_error_text(GetLastError());
        else if (const auto info = opened.file.info()) opened.info = *info;
        else opened.problem = "cannot read it";
        return opened;
    }

    void offer(Link& link, const SourceFile& source, Opened opened) {
        link.name = source.name;
        link.info = opened.info;
        link.file = std::move(opened.file);
        link.stamp = link.file.stamp();
        link.cancelled = false;
        link.offset = 0;
        link.state = Link::State::Offered;
        link.hashed = false;
        link.ours.reset();
        link.theirs.reset();
        write(link, Writer(link.job->verify ? Type::Verify : Type::Offer).u8(kVersion).u64(link.info.size).u64(link.info.modified).text(link.name));
    }

    // After the End of a small file: saves waiting for its answer. Its bytes need no second look when the connection is lost.
    void offer_ahead(Link& link) {
        const Job& job = *link.job;
        if (link.info.size > kSmall || job.index + 1 >= job.files.size()) return;
        const SourceFile& next = job.files[job.index + 1];
        Opened opened = open_source(next);
        if (!opened.problem.empty()) return;  // offer_next reports it in its turn.
        link.before = {link.name, link.info};
        offer(link, next, std::move(opened));
    }

    void before_answered(Link& link, Event::Kind kind, std::string text = {}) {
        const Link::Sent sent = *std::exchange(link.before, std::nullopt);
        link.job->failures = 0;
        answered(*link.job);
        Event event = event_of(link, kind, std::move(text));
        event.file = sent.name;
        event.done = event.size = sent.info.size;
        emit(std::move(event));
    }

    static void answered(Job& job) {
        ++job.index;
        job.points.clear();
    }

    void next_file(Link& link) {
        link.job->failures = 0;
        answered(*link.job);
        offer_next(link);
    }

    bool on_answer(Link& link, Type type, Reader& reader) {
        const bool verify = link.job->verify;
        if (verify && (type == Type::Accept || type == Type::Have || type == Type::Stored)) return false;
        if (link.before && type != Type::Stored && type != Type::Refuse) return false;
        switch (type) {
            case Type::Full:
                fail_link(link, reader.text());
                return true;
            case Type::Checking: {
                const uint64_t size = reader.u64();
                if (!reader.complete() || link.state != Link::State::Offered || size > link.info.size) return false;
                emit_checking(link, verify ? link.info.size : size);  // Also when we know our half: the other PC reads for a while.
                check(link, verify ? link.info.size : size, true);    // Both PCs read it at the same time.
                return true;
            }
            case Type::Sum:
                if (!verify || link.state != Link::State::Hashing || link.theirs) return false;
                link.theirs = reader.hash();
                if (!reader.complete()) return false;
                compare(link);
                return true;
            case Type::Accept: {
                const uint64_t offset = reader.u64();
                const Hash theirs = reader.hash();
                const bool checking = link.state == Link::State::Hashing && !link.theirs;
                if (!reader.complete() || (link.state != Link::State::Offered && !checking) || offset > link.info.size) return false;
                if (offset == 0) {
                    begin_sending(link, {});
                    return true;
                }
                if (!checking) check(link, offset, false);  // No Checking came: it is an older beam, or knew the hash.
                else if (offset != link.checked) return false;
                link.theirs = theirs;
                compare(link);
                return true;
            }
            case Type::Have:
                if (!reader.complete() || link.state != Link::State::Offered) return false;
                emit(link, Event::Kind::FileSkipped);
                next_file(link);
                return true;
            case Type::Stored:
                if (link.before && reader.complete()) {
                    before_answered(link, Event::Kind::FileDone);
                    return true;
                }
                if (!reader.complete() || link.state != Link::State::Idle || link.cancelled) return false;
                emit(link, Event::Kind::FileDone);
                next_file(link);
                return true;
            case Type::Refuse:
                if (link.before) {
                    before_answered(link, Event::Kind::FileFailed, reader.text());
                    return true;
                }
                if (!link.cancelled) emit(link, Event::Kind::FileFailed, reader.text());
                next_file(link);
                return true;
            default:
                return false;
        }
    }

    // Our half of the comparison. Only what was not read before is read.
    void check(Link& link, uint64_t size, bool said) {
        const Job& job = *link.job;
        Hasher from;
        if (link.stamp && link.stamp == job.stamp)
            for (const Hasher& point : job.points)
                if (point.size() <= size) from = point;
        if (!said && from.size() == 0) emit_checking(link, size);
        link.checked = size;
        hash_file(link, job.verify ? std::move(link.file) : File::open_read(job.files[job.index].path), size, from, [this, &link](std::optional<Hasher> hash) {
            link.hashed = true;
            link.ours = hash;
            compare(link);
        });
    }

    void compare(Link& link) {
        if (!link.hashed || !link.theirs) return;
        const bool same = link.ours && link.ours->hash() == link.theirs;
        if (!link.job->verify) return begin_sending(link, same ? *link.ours : Hasher());
        if (same) emit(link, Event::Kind::FileDone);
        else emit(link, Event::Kind::FileFailed, link.ours ? "its contents are different there" : "cannot read it");
        next_file(link);
    }

    void begin_sending(Link& link, const Hasher& before) {
        link.hashing.request_stop();
        link.hash = before;
        link.offset = before.size();
        link.job->points = {before};
        link.job->stamp = link.stamp;
        link.state = Link::State::Moving;
        write(link, Writer(Type::Begin).u64(link.offset));
        emit(link, Event::Kind::FileStarted);
        if (!link.file.seek(link.offset)) {
            cancel_file(link, "cannot read it");
            return;
        }
        pump(link);
    }

    void cancel_file(Link& link, std::string reason) {
        link.cancelled = true;
        link.state = Link::State::Idle;
        write(link, Writer(Type::Cancel));
        emit(link, Event::Kind::FileFailed, std::move(reason));
    }

    void pump(Link& link) {
        static thread_local std::vector<uint8_t> chunk(kChunk + 1);
        chunk[0] = uint8_t(Type::Data);
        while (link.state == Link::State::Moving && link.offset < link.info.size && link.in_flight < kWindow) {
            const size_t wanted = size_t(std::min<uint64_t>(kChunk, link.info.size - link.offset));
            const uint64_t before = uv_hrtime();
            const long long count = link.file.read(chunk.data() + 1, wanted);
            link.meter.drive += uv_hrtime() - before;
            if (count <= 0) {
                cancel_file(link, "it changed while it was being sent");
                return;
            }
            struct Sent {
                std::weak_ptr<Link> link;
                size_t size;
            };
            auto* sent = new Sent{link.weak_from_this(), size_t(count)};
            const int result = hyperdht_stream_write_with_drain(link.stream, chunk.data(), size_t(count) + 1,
                [](hyperdht_stream_t*, void* data) {
                    const std::unique_ptr<Sent> sent(static_cast<Sent*>(data));
                    const auto link = sent->link.lock();
                    if (!link || !link->stream) return;
                    link->in_flight -= sent->size;
                    link->node->measure(*link, sent->size);
                    link->silent = false;
                    link->job->failures = 0;
                    link->job->moved = true;
                    // Idle: waiting for Stored.
                    if (link->state == Link::State::Moving || (link->state == Link::State::Idle && !link->cancelled)) {
                        Event event = link->node->event_of(*link, Event::Kind::FileArrived);
                        event.done -= std::min<uint64_t>(event.done, link->in_flight);
                        link->node->emit(std::move(event));
                    }
                    if (link->state == Link::State::Moving) {
                        link->node->emit(*link, Event::Kind::FileProgress);
                        // In one window the parts can be confirmed in any order: the other PC has everything before it.
                        auto& points = link->job->points;
                        const uint64_t confirmed = link->offset - std::min<uint64_t>(link->offset, link->in_flight);
                        while (points.size() > 1 && points[1].size() + kWindow <= confirmed) points.pop_front();
                        link->node->pump(*link);
                    }
                }, sent);
            if (result < 0) {
                delete sent;
                return;  // The stream is closing; on_closed retries.
            }
            link.offset += uint64_t(count);
            link.in_flight += size_t(count);
            link.hash.add(chunk.data() + 1, size_t(count));
            if (link.offset - link.job->points.back().size() >= kPointEvery) link.job->points.push_back(link.hash);
        }
        if (link.state != Link::State::Moving || link.offset < link.info.size) return;
        if (link.file.info() != link.info) {
            cancel_file(link, "it changed while it was being sent");
            return;
        }
        link.state = Link::State::Idle;
        write(link, Writer(Type::End));
        offer_ahead(link);
    }

    // Receiving

    static bool receiving(const Link& link) {
        return !link.job && !link.name.empty() && link.state != Link::State::Idle && link.state != Link::State::Ending;
    }

    static std::optional<FileStamp> stamp_of(const fs::path& path) {
        const File file = File::open_read(path);
        return file ? file.stamp() : std::nullopt;
    }

    void remember(Lost one) {
        if (lost.size() >= kMaxLost) lost.erase(lost.begin());
        lost.push_back(std::move(one));
    }

    void end_row(Link& link) {
        link.state = Link::State::Ending;
        summarize(link);
        emit(link, Event::Kind::Disconnected);
        link.id = next_id();  // What still comes of this connection belongs to no row.
    }

    void lose(Link& link) {
        link.file.close();
        link.hashing.request_stop();
        emit(link, Event::Kind::FileLost);
        remember({link.id, link.peer, link.name, link.info, link.hash, stamp_of(link.partial)});
        end_row(link);
    }

    // For a file that the sender is about to offer. Only the first one of a connection can take over the number of a lost one.
    void take_over(Link& link, const std::string& name, const FileInfo& info) {
        const auto same = [&](const auto& one) { return one.peer == link.peer && one.name == name && one.info == info; };
        // After a lost connection the sender can be back before we notice the old one is dead.
        for (const auto& other : links) {
            if (other.get() == &link || !receiving(*other) || !same(*other)) continue;
            lose(*other);
            hyperdht_stream_close(other->stream);
        }
        const auto it = std::ranges::find_if(lost, same);
        if (it == lost.end()) return;
        if (link.name.empty()) link.id = it->id;
        link.resumed = std::move(*it);
        lost.erase(it);
    }

    bool open_tunnel(Link& link, Reader& reader) {
        const uint8_t version = reader.u8();
        if (link.state != Link::State::Idle || !link.name.empty() || version != kTunnelVersion || !reader.complete()) return false;
        const size_t open = size_t(std::ranges::count_if(links, [](const auto& other) { return other->tunnel != nullptr; }));
        link.state = Link::State::Ending;  // No files on this one.
        if (options.may_use_ssh && options.may_use_ssh(link.peer) && open < kMaxTunnels) {
            link.tunnel = beam::Tunnel::to_port(&loop, link.stream, options.ssh_port);
            return true;
        }
        write(link, Writer(TunnelType::Refused).text(open < kMaxTunnels ? "that PC does not let this one use SSH" : "too many SSH connections"));
        hyperdht_stream_close(link.stream);
        return true;
    }

    bool on_request(Link& link, Type type, Reader& reader) {
        switch (type) {
            case Type::Tunnel:
                return open_tunnel(link, reader);
            case Type::Clips:
                if (link.state != Link::State::Idle || !link.name.empty()) return false;
                link.state = Link::State::Ending;  // No files on this one.
                link.clips = clips->accept(link.stream, link.peer, reader);
                return true;
            case Type::Offer: {
                if (link.state != Link::State::Idle) return false;
                const uint8_t version = reader.u8();
                const uint64_t file_size = reader.u64();
                const uint64_t modified = reader.u64();
                std::string name = reader.text();
                if (version != kVersion || !reader.complete()) return false;
                take_over(link, name, {file_size, modified});
                link.name = std::move(name);
                link.info = {file_size, modified};
                link.offset = 0;
                on_offer(link);
                return true;
            }
            case Type::Verify: {
                if (link.state != Link::State::Idle) return false;
                const uint8_t version = reader.u8();
                const uint64_t file_size = reader.u64();
                const uint64_t modified = reader.u64();
                const std::string name = reader.text();
                if (version != kVersion || !reader.complete()) return false;
                on_verify(link, name, {file_size, modified});
                return true;
            }
            case Type::Begin: {
                if (link.state == Link::State::Idle) return !link.name.empty() || on_plan(link, reader);
                const uint64_t offset = reader.u64();
                if (!reader.complete() || link.state != Link::State::WaitingForBegin) return false;
                if (offset != 0 && offset != link.hash.size()) return false;
                if (offset == 0 && link.hash.size() > 0) {
                    link.hash = {};
                    delete_part_note(link.partial);
                }
                link.saved = offset == 0 ? 0 : std::min(offset, safe_size(link.partial).value_or(0));
                link.offset = offset;
                link.state = Link::State::Moving;
                emit(link, Event::Kind::FileStarted);
                if (!link.file.truncate(offset)) refuse(link, last_error_text(GetLastError()));
                return true;
            }
            case Type::Data: {
                const auto bytes = reader.rest();
                if (link.state == Link::State::Idle) return true;  // The rest of a refused file.
                if (link.state != Link::State::Moving || bytes.size() > link.info.size - link.offset) return false;
                const uint64_t before = uv_hrtime();
                const bool written = link.file.write(bytes.data(), bytes.size());
                link.meter.drive += uv_hrtime() - before;
                if (!written) {
                    refuse(link, last_error_text(GetLastError()));
                    return true;
                }
                link.offset += bytes.size();
                measure(link, bytes.size());
                link.hash.add(bytes.data(), bytes.size());
                if (!link.saving && link.offset - link.saved >= kSaveEvery) save(link);
                emit(link, Event::Kind::FileProgress);
                return true;
            }
            case Type::End:
                if (link.state == Link::State::Idle) return true;
                if (link.state != Link::State::Moving || link.offset != link.info.size) return false;
                store(link);
                return true;
            case Type::Cancel: {
                if (link.state == Link::State::Idle) return true;
                const bool all = reader.u8() == 1;
                refuse(link, all ? "it was cancelled on the other PC" : "the other PC stopped sending it");
                if (!all) return true;
                end_row(link);  // At once: a connection takes seconds to end.
                hyperdht_stream_close(link.stream);
                return true;
            }
            default:
                return false;
        }
    }

    void refuse(Link& link, std::string reason) {
        link.file.close();
        link.hashing.request_stop();
        link.state = Link::State::Idle;
        write(link, Writer(Type::Refuse).text(reason));
        emit(link, Event::Kind::FileFailed, std::move(reason));
    }

    // Whether all of a send fits, so that it does not end hours later for want of space.
    bool on_plan(Link& link, Reader& reader) {
        const bool last = reader.u8() != 0;
        const uint64_t total = reader.u64();
        int place = link.planned ? 2 : 0;
        link.planned = true;
        const fs::path folder = long_path(options.folder(link.peer));
        std::error_code error;
        fs::create_directories(folder, error);
        const fs::space_info space = fs::space(folder, error);
        const bool tight = !error && total > space.available;
        while (reader.more()) {
            FileInfo info{reader.u64(), 0};
            info.modified = reader.u64();
            const uint16_t length = reader.u16();
            const std::string name = reader.text(length);
            // The lost file, or the one after it: the answer to the one before may have been lost too.
            if (place++ < 2) take_over(link, name, info);
            const std::optional<fs::path> relative = tight ? safe_relative_path(name) : std::nullopt;
            if (!relative || file_info(folder / *relative) == info) continue;
            const uint64_t present = file_info(partial_path(folder, link.peer, info, name)).value_or(FileInfo{}).size;
            link.needed = saturating_add(link.needed, info.size - std::min(present, info.size));
            if (link.first_needed.empty()) link.first_needed = name;
        }
        if (!reader.complete()) return false;
        if (!last || !tight || link.needed <= space.available) return true;
        const std::string reason = "not enough disk space: " + size_text(double(link.needed)) + " needed, " + size_text(double(space.available)) + " free";
        link.name = link.first_needed;
        link.state = Link::State::Ending;
        write(link, Writer(Type::Full).text(reason));
        emit(link, Event::Kind::FileFailed, reason);
        hyperdht_stream_close(link.stream);
        return true;
    }

    void on_verify(Link& link, const std::string& name, const FileInfo& info) {
        link.awake.set(true);
        const auto no = [&](const char* reason) { write(link, Writer(Type::Refuse).text(reason)); };
        const std::optional<fs::path> relative = safe_relative_path(name);
        if (!relative) return no("Windows does not allow this file name");
        const fs::path folder = long_path(options.folder(link.peer));
        // It has another name when its own was taken.
        bool other = false;
        for (int copy = 1; copy <= kMaxCopies; ++copy) {
            const fs::path path = copy_name(*relative, copy);
            const std::optional<FileInfo> here = file_info(folder / path);
            if (!here && copy > 1) break;
            other = other || here;
            if (here != info) continue;
            std::string text = to_utf8(path.native());
            std::ranges::replace(text, '\\', '/');
            File file = open_inside(folder, text);
            if (!file) return no("it cannot be read there");
            write(link, Writer(Type::Checking).u64(info.size));
            return hash_file(link, std::move(file), info.size, {}, [this, &link](std::optional<Hasher> hash) {
                link.state = Link::State::Idle;
                write(link, hash ? Writer(Type::Sum).bytes(hash->hash().data(), sizeof(Hash)) : Writer(Type::Refuse).text("it cannot be read there"));
            });
        }
        no(other ? "it was changed there or here" : "it is not there");
    }

    void on_offer(Link& link) {
        link.awake.set(true);
        const std::optional<fs::path> relative = safe_relative_path(link.name);
        if (!relative) return refuse(link, "Windows does not allow this file name");
        const fs::path folder = long_path(options.folder(link.peer));
        link.target = folder / *relative;
        if (file_info(link.target) == link.info) {
            write(link, Writer(Type::Have));
            emit(link, Event::Kind::FileSkipped);
            return;
        }

        link.partial = partial_path(folder, link.peer, link.info, link.name);

        std::optional<Lost> before;
        if (link.resumed && link.resumed->name == link.name && link.resumed->info == link.info) before = std::exchange(link.resumed, std::nullopt);
        std::error_code error;
        fs::create_directories(link.partial.parent_path(), error);
        link.file = File::open_write(link.partial, true);  // save() has it open too.
        if (!link.file || !link.file.lock()) return refuse(link, last_error_text(GetLastError()));
        uint64_t present = link.file.info().value_or(FileInfo{}).size;
        if (present > link.info.size) present = 0;
        const fs::space_info space = fs::space(folder, error);
        if (!error && space.available < link.info.size - present) return refuse(link, "not enough disk space");

        // Known, when the partial file is exactly as we left it.
        const bool known = before && before->hash.size() == present && before->stamp && before->stamp == link.file.stamp();
        link.hash = known ? before->hash : Hasher();
        if (!known) present = std::min(present, safe_size(link.partial).value_or(present));  // No note: a small one, or from beam 0.1.5
        if (known || present == 0) return accept(link);
        emit_checking(link, present);
        if (link.planned) write(link, Writer(Type::Checking).u64(present));
        hash_file(link, File::open_read(link.partial), present, {}, [this, &link](std::optional<Hasher> hash) {
            link.hash = hash.value_or(Hasher());
            accept(link);
        });
    }

    void accept(Link& link) {
        const Hash hash = link.hash.hash();
        link.state = Link::State::WaitingForBegin;
        write(link, Writer(Type::Accept).u64(link.hash.size()).bytes(hash.data(), hash.size()));
    }

    void save(Link& link) {
        link.saved = link.offset;
        link.saving = true;
        in_background(&loop, [part = link.partial, entry = Entry{link.name, link.info}, size = link.offset] { return save_part(part, entry, size); },
                      [link = link.shared_from_this(), part = link.partial](bool) {
            link->saving = false;
            if (file_info(part)) return;
            delete_part_note(part);  // It was finished meanwhile.
            RemoveDirectoryW(part.parent_path().c_str());
        });
    }

    void store(Link& link) {
        link.file.set_modified(link.info.modified);
        link.file.close();
        link.state = Link::State::Idle;
        const fs::path stored = move_into_place(link.partial, link.target);
        if (stored.empty()) return refuse(link, last_error_text(GetLastError()));
        if (link.info.size >= kSaveEvery) delete_part_note(link.partial);
        RemoveDirectoryW(link.partial.parent_path().c_str());  // Fails while other partial files are there.
        write(link, Writer(Type::Stored));
        emit(link, Event::Kind::FileDone, to_utf8(stored.native()));
    }
};

Node::Node(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

std::unique_ptr<Node> Node::start(NodeOptions options, std::string& error) {
    auto impl = std::make_unique<Impl>();
    impl->options = std::move(options);
    if (!impl->open(error)) {
        impl->drain();
        if (!impl->closed) impl.release();  // The loop still points at it.
        return nullptr;
    }
    impl->thread = std::thread([self = impl.get()] { self->run(); });
    return std::unique_ptr<Node>(new Node(std::move(impl)));
}

Node::~Node() {
    stop();
    impl_->thread.join();
    if (!impl_->closed) impl_.release();
}

uint64_t Node::send(const Key& peer, std::vector<SourceFile> files) { return add_job(peer, std::move(files), false); }

uint64_t Node::verify(const Key& peer, std::vector<SourceFile> files) { return add_job(peer, std::move(files), true); }

uint64_t Node::probe(const Key& peer) { return add_job(peer, {}, false, true); }

Network Node::network() {
    auto answer = std::make_shared<std::promise<Network>>();
    auto result = answer->get_future();
    on_loop([answer](Impl& impl) {
        Network network;
        network.found = hyperdht_is_bootstrapped(impl.dht);
        network.answers = hyperdht_is_online(impl.dht);
        network.internet = !no_internet(network.answers);
        switch (hyperdht_nat_type(impl.dht)) {
            case HYPERDHT_FIREWALL_OPEN: network.nat = Network::Nat::Open; break;
            case HYPERDHT_FIREWALL_CONSISTENT: network.nat = Network::Nat::Normal; break;
            case HYPERDHT_FIREWALL_RANDOM: network.nat = Network::Nat::Hidden; break;
            default: break;
        }
        answer->set_value(network);
    });
    return result.get();
}

uint64_t Node::add_job(const Key& peer, std::vector<SourceFile> files, bool verify, bool probe) {
    auto job = std::make_shared<Job>();
    job->probe = probe;
    job->verify = verify;
    job->peer = peer;
    job->files = std::move(files);
    for (const SourceFile& file : job->files) job->total_size += file.size;
    const uint64_t id = job->id = impl_->next_id();
    {
        std::lock_guard lock(impl_->mutex);
        impl_->new_jobs.push_back(std::move(job));
    }
    uv_async_send(&impl_->wake);
    return id;
}

void Node::cancel(uint64_t transfer) {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->cancelled.push_back(transfer);
    }
    uv_async_send(&impl_->wake);
}

void Node::set_folders(std::vector<FolderSpec> folders) {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->new_folders = std::move(folders);
    }
    uv_async_send(&impl_->wake);
}

void Node::sync_folder(const Key& id) {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->to_sync.push_back(id);
    }
    uv_async_send(&impl_->wake);
}

void Node::set_clip_peers(std::vector<Key> peers) {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->new_clip_peers = std::move(peers);
    }
    uv_async_send(&impl_->wake);
}

void Node::send_clip(Clip clip) {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->new_clip = std::make_shared<const Clip>(std::move(clip));
    }
    uv_async_send(&impl_->wake);
}

void Node::on_loop(std::function<void(Impl&)> call) {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->calls_for_loop.push_back(std::move(call));
    }
    uv_async_send(&impl_->wake);
}

void Node::host_invite(std::optional<Invite> invite, std::string name) {
    on_loop([invite, name = std::move(name)](Impl& impl) { impl.invites->host(invite, {impl.own_key, name}); });
}

void Node::answer_invite(bool yes) {
    on_loop([yes](Impl& impl) { impl.invites->answer(yes); });
}

void Node::join_invite(std::optional<Invite> invite, std::string name) {
    on_loop([invite, name = std::move(name)](Impl& impl) { impl.invites->join(invite, {impl.own_key, name}); });
}

void Node::stop() {
    {
        std::lock_guard lock(impl_->mutex);
        if (std::exchange(impl_->stop_requested, true)) return;
    }
    uv_async_send(&impl_->wake);
}

}  // namespace beam
