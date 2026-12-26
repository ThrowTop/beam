#include "tunnel.h"

#include <sodium.h>

#include <array>
#include <cstring>
#include <utility>
#include <vector>

#include "wire.h"

namespace beam {

namespace {

constexpr size_t kChunk = 64 * 1024;
// Bytes on their way that the other PC's local side has not taken yet. The stream's own pause does not hold the sender back.
constexpr size_t kWindow = 4 * 1024 * 1024;
constexpr size_t kReport = kWindow / 8;
constexpr uint64_t kConnectTime = 30000;

}  // namespace

struct Tunnel::Impl : std::enable_shared_from_this<Impl> {
    // libuv keeps using a handle until its close callback, so it lives apart. `owner` is null once we are done with it.
    struct Local {
        union {
            uv_handle_t handle;
            uv_stream_t stream;
            uv_tcp_t tcp;
            uv_pipe_t pipe;
        };
        Impl* owner;
        std::array<uint8_t, kChunk + 1> buffer;  // One byte in front for the message type
    };
    struct Write {
        uv_write_t request;
        std::weak_ptr<Impl> owner;
        std::vector<uint8_t> bytes;
    };

    uv_loop_t* loop;
    hyperdht_stream_t* stream;
    Local* in = nullptr;   // Read from here
    Local* out = nullptr;  // and written to here; the same one for a port.
    size_t in_flight = 0;  // Sent, not reported as taken
    size_t queued = 0;     // Received, not taken by the local side
    size_t taken = 0;      // and taken, but not reported
    bool server = false, ready = false, reading = false;
    bool ours_ended = false, theirs_ended = false, ended = false;
    std::string problem;

    ~Impl() { drop_local(); }

    Local* make_local() {
        auto* local = new Local;
        local->owner = this;
        return local;
    }

    void send(const Writer& message) {
        if (stream) hyperdht_stream_write(stream, message.data().data(), message.data().size());
    }

    void drop_local() {
        const auto drop = [](Local* local) {
            if (!local) return;
            local->owner = nullptr;
            uv_close(&local->handle, [](uv_handle_t* handle) { delete static_cast<Local*>(handle->data); });
        };
        if (out != in) drop(std::exchange(out, nullptr));
        drop(std::exchange(in, nullptr));
        out = nullptr;
    }

    void end(std::string reason, bool at_once = false) {
        if (std::exchange(ended, true)) return;
        problem = std::move(reason);
        drop_local();
        if (!stream) return;
        if (at_once) hyperdht_stream_destroy(stream);
        else hyperdht_stream_close(stream);
    }

    void refuse(const std::string& reason) {
        send(Writer(TunnelType::Refused).text(reason));
        end(reason);
    }

    void start_reading() {
        if (!in || reading || ours_ended || ended) return;
        reading = uv_read_start(&in->stream, [](uv_handle_t* handle, size_t, uv_buf_t* buffer) {
            auto* local = static_cast<Local*>(handle->data);
            *buffer = uv_buf_init(reinterpret_cast<char*>(local->buffer.data() + 1), unsigned(local->buffer.size() - 1));
        }, [](uv_stream_t* from, ssize_t count, const uv_buf_t*) {
            auto* local = static_cast<Local*>(from->data);
            if (!local->owner || count == 0) return;
            const auto self = local->owner->shared_from_this();
            if (count < 0) self->local_ended();
            else self->send_bytes(*local, size_t(count));
        }) == 0;
        if (!reading) end("cannot read from the local side");
    }

    void send_bytes(Local& local, size_t count) {
        local.buffer[0] = uint8_t(TunnelType::Data);
        if (!stream || hyperdht_stream_write(stream, local.buffer.data(), count + 1) < 0) return end("the connection was lost");
        in_flight += count;
        if (in_flight >= kWindow) {
            uv_read_stop(&in->stream);
            reading = false;
        }
    }

    void local_ended() {
        uv_read_stop(&in->stream);
        reading = false;
        ours_ended = true;
        send(Writer(TunnelType::End));
        finish_if_done();
    }

    void finish_if_done() {
        // The server's end is the end of a session, also when ssh keeps its side open.
        if (theirs_ended && queued == 0 && (ours_ended || !server)) return end({});
        if (server && ours_ended) return end({});
        if (server && theirs_ended && queued == 0 && out) {
            auto* request = new uv_shutdown_t;
            if (uv_shutdown(request, &out->stream, [](uv_shutdown_t* request, int) { delete request; }) != 0) delete request;
        }
    }

    void write_local(std::span<const uint8_t> bytes) {
        auto* write = new Write{{}, weak_from_this(), {bytes.begin(), bytes.end()}};
        write->request.data = write;
        const uv_buf_t buffer = uv_buf_init(reinterpret_cast<char*>(write->bytes.data()), unsigned(write->bytes.size()));
        if (uv_write(&write->request, &out->stream, &buffer, 1, [](uv_write_t* request, int status) {
                const std::unique_ptr<Write> write(static_cast<Write*>(request->data));
                const auto self = write->owner.lock();
                if (!self || self->ended) return;
                self->queued -= write->bytes.size();
                if (status != 0) return self->end("the local side has closed");
                self->taken += write->bytes.size();
                if (self->taken >= kReport) self->send(Writer(TunnelType::Taken).u64(std::exchange(self->taken, 0)));
                if (self->theirs_ended) self->finish_if_done();
            }) != 0) {
            delete write;
            return end("the local side has closed");
        }
        queued += bytes.size();
    }

    bool on_message(std::span<const uint8_t> message) {
        if (message.empty() || ended) return true;  // Keep-alive
        Reader reader(message.subspan(1));
        switch (TunnelType(message[0])) {
            case TunnelType::Ready:
                if (server || ready || !reader.complete()) return false;
                ready = true;
                start_reading();
                return true;
            case TunnelType::Refused:
                if (server || ready) return false;
                end(printable(reader.text()));
                return true;
            case TunnelType::Data:
                if (!ready || theirs_ended || !out || queued > kWindow + kChunk) return false;
                if (reader.more()) write_local(reader.rest());
                return true;
            case TunnelType::Taken: {
                const uint64_t bytes = reader.u64();
                if (!ready || !reader.complete() || bytes > in_flight) return false;
                in_flight -= size_t(bytes);
                if (in_flight < kWindow) start_reading();
                return true;
            }
            case TunnelType::End:
                if (!ready || theirs_ended || !reader.complete()) return false;
                theirs_ended = true;
                finish_if_done();
                return true;
            default:
                return false;
        }
    }

    // It is shown in a terminal, where control characters are commands.
    static std::string printable(std::string text) {
        text.resize(std::min(text.size(), size_t(200)));
        for (char& c : text)
            if (uint8_t(c) < 32 || c == 127) c = ' ';
        return text;
    }
};

Tunnel::Tunnel(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
Tunnel::~Tunnel() {
    impl_->stream = nullptr;
    impl_->drop_local();
}

std::unique_ptr<Tunnel> Tunnel::to_port(uv_loop_t* loop, hyperdht_stream_t* stream, uint16_t port) {
    auto impl = std::make_shared<Impl>();
    impl->loop = loop;
    impl->stream = stream;
    impl->server = true;
    impl->in = impl->out = impl->make_local();
    uv_tcp_init(loop, &impl->in->tcp);
    impl->in->handle.data = impl->in;
    uv_tcp_nodelay(&impl->in->tcp, 1);
    sockaddr_in address;
    uv_ip4_addr("127.0.0.1", port, &address);
    auto* request = new uv_connect_t;
    const int result = uv_tcp_connect(request, &impl->in->tcp, reinterpret_cast<const sockaddr*>(&address), [](uv_connect_t* request, int status) {
        const std::unique_ptr<uv_connect_t> done(request);
        auto* local = static_cast<Impl::Local*>(request->handle->data);
        if (!local->owner) return;
        const auto self = local->owner->shared_from_this();
        if (status != 0) return self->refuse("no SSH server answers on that PC");
        self->ready = true;
        self->send(Writer(TunnelType::Ready));
        self->start_reading();
    });
    if (result != 0) {
        delete request;
        impl->refuse("no SSH server answers on that PC");
    }
    return std::unique_ptr<Tunnel>(new Tunnel(std::move(impl)));
}

std::unique_ptr<Tunnel> Tunnel::to_files(uv_loop_t* loop, hyperdht_stream_t* stream, int in, int out) {
    auto impl = std::make_shared<Impl>();
    impl->loop = loop;
    impl->stream = stream;
    const auto open = [&](int file) {
        auto* local = impl->make_local();
        uv_pipe_init(loop, &local->pipe, 0);
        local->handle.data = local;
        if (uv_pipe_open(&local->pipe, file) != 0) impl->problem = "this is for ssh, as its ProxyCommand";
        return local;
    };
    impl->in = open(in);
    impl->out = open(out);
    if (!impl->problem.empty()) impl->end(impl->problem);
    else impl->send(Writer(TunnelType::Open).u8(kTunnelVersion));
    return std::unique_ptr<Tunnel>(new Tunnel(std::move(impl)));
}

bool Tunnel::on_message(std::span<const uint8_t> message) {
    const auto keep = impl_;
    if (keep->on_message(message)) return true;
    keep->end("unexpected message (is beam the same version on both PCs?)", true);
    return false;
}

void Tunnel::closed() {
    const auto keep = impl_;
    keep->stream = nullptr;
    if (busy()) return;  // Everything has arrived; the local side is still taking it.
    keep->end(keep->ready || keep->server ? "the connection was lost" : "that PC closed the connection (does it have the newest beam?)");
}

bool Tunnel::busy() const { return impl_->theirs_ended && impl_->queued > 0 && !impl_->ended; }

const std::string& Tunnel::problem() const { return impl_->problem; }

// The side with ssh

namespace {

struct Client {
    uv_loop_t loop{};
    uv_timer_t timer{};
    hyperdht_t* dht = nullptr;
    hyperdht_stream_t* stream = nullptr;
    std::unique_ptr<Tunnel> tunnel;
    int in, out;
    std::string problem;
    bool done = false;

    void finish(std::string why) {
        if (std::exchange(done, true)) return;
        problem = std::move(why);
        uv_stop(&loop);
    }

    void opened(const hyperdht_connection_t* connection) {
        stream = hyperdht_stream_open(dht, connection,
            [](void* data) {
                auto* self = static_cast<Client*>(data);
                uv_timer_stop(&self->timer);
                self->tunnel = Tunnel::to_files(&self->loop, self->stream, self->in, self->out);
            },
            [](const uint8_t* bytes, size_t size, void* data) {
                if (const auto& tunnel = static_cast<Client*>(data)->tunnel) tunnel->on_message({bytes, size});
            },
            [](void* data) {
                auto* self = static_cast<Client*>(data);
                self->stream = nullptr;
                if (self->tunnel) self->tunnel->closed();
                self->finish("the connection was lost");
            }, this);
        if (!stream) finish("cannot open the connection");
    }
};

}  // namespace

int ssh_pipe(const Key& seed, const Key& peer, int in, int out, std::string& error) {
    // Left to the end of the process: closing it properly would keep ssh waiting.
    auto& client = *new Client;
    client.in = in;
    client.out = out;
    uv_loop_init(&client.loop);
    hyperdht_opts_t options;
    hyperdht_opts_default(&options);
    options.use_public_bootstrap = 1;
    options.ephemeral = 2;
    std::memcpy(options.seed, seed.data(), seed.size());
    options.seed_is_set = 1;
    client.dht = hyperdht_create(&client.loop, &options);
    sodium_memzero(options.seed, sizeof options.seed);
    if (!client.dht || hyperdht_bind(client.dht, 0) != 0) {
        error = "cannot start the network";
        return 1;
    }
    uv_timer_init(&client.loop, &client.timer);
    client.timer.data = &client;
    uv_timer_start(&client.timer, [](uv_timer_t* timer) { static_cast<Client*>(timer->data)->finish("no answer"); }, kConnectTime, 0);
    const int result = hyperdht_connect(client.dht, peer.data(), [](int failed, const hyperdht_connection_t* connection, void* data) {
        auto* self = static_cast<Client*>(data);
        if (self->done) return;
        if (failed) self->finish("cannot reach that PC (is it on, with beam running, and paired?)");
        else self->opened(connection);
    }, &client);
    if (result != 0) client.finish("cannot connect");
    while (!client.done || (client.tunnel && client.tunnel->busy())) uv_run(&client.loop, UV_RUN_ONCE);
    error = client.tunnel ? client.tunnel->problem() : client.problem;
    return error.empty() ? 0 : 1;
}

}  // namespace beam
