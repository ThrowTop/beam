// The sending side of the beam page. Its protocol is described in the site's src/beam/core.js (the
// code in the link and the encryption), worker/signal.js (the server that introduces the two sides)
// and src/beam/link.js (the data channel); change both ends together.

#include "web_link.h"

#include <windows.h>

#include <winhttp.h>

#include <nlohmann/json.hpp>
#include <rtc/rtc.hpp>
#include <sodium.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include "awake.h"

namespace beam {

namespace {

using nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr wchar_t kHost[] = L"throwtop.dev";
constexpr char kPage[] = "https://throwtop.dev/beam/#";
constexpr size_t kPiece = 64 * 1024;
constexpr size_t kRead = 1024 * 1024;
constexpr size_t kMaxBuffered = 4 * kRead;              // In the library's send queue
constexpr uint64_t kMaxUnwritten = 32 * uint64_t(kRead);  // On its way to the receiver's disk
constexpr size_t kListPart = 48 * 1024;  // Browsers take messages up to 256 KB.
constexpr size_t kMaxFiles = 100000;     // The page refuses more.
constexpr auto kConnectTimeout = 25s;
constexpr auto kLostTimeout = 15s;
constexpr auto kPing = 30s;
constexpr auto kShowEvery = 200ms;

using Bytes = std::vector<uint8_t>;

std::string to_base64(const uint8_t* data, size_t size) {
    std::string text(sodium_base64_encoded_len(size, sodium_base64_VARIANT_URLSAFE_NO_PADDING), '\0');
    sodium_bin2base64(text.data(), text.size(), data, size, sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    text.pop_back();  // The terminator
    return text;
}

// JavaScript's time; a FILETIME is more than its numbers can hold.
int64_t unix_ms(uint64_t filetime) { return int64_t(filetime / 10000) - 11'644'473'600'000; }

std::optional<Bytes> from_base64(const std::string& text) {
    Bytes bytes(text.size());
    size_t size = 0;
    if (sodium_base642bin(bytes.data(), bytes.size(), text.data(), text.size(), nullptr, &size, nullptr,
                          sodium_base64_VARIANT_URLSAFE_NO_PADDING) != 0)
        return std::nullopt;
    bytes.resize(size);
    return bytes;
}

std::string dump(const json& value) { return value.dump(-1, ' ', false, json::error_handler_t::replace); }

// What the link's secret gives: the room name the server sees, and the key it does not.
class Secret {
public:
    explicit Secret(const std::array<uint8_t, 16>& secret) {
        std::ranges::copy(secret, secret_);
        unsigned char prk[crypto_kdf_hkdf_sha256_KEYBYTES], room[16];
        crypto_kdf_hkdf_sha256_extract(prk, nullptr, 0, secret_, sizeof secret_);
        crypto_kdf_hkdf_sha256_expand(room, sizeof room, "beam room", 9, prk);
        crypto_kdf_hkdf_sha256_expand(key_, sizeof key_, "beam signal", 11, prk);
        room_ = to_base64(room, sizeof room);
        sodium_memzero(prk, sizeof prk);
    }
    std::string code() const { return to_base64(secret_, sizeof secret_); }
    const std::string& room() const { return room_; }

    std::string seal(const json& value) const {
        const std::string text = dump(value);
        Bytes bytes(kIv + text.size() + crypto_aead_aes256gcm_ABYTES);
        randombytes_buf(bytes.data(), kIv);
        crypto_aead_aes256gcm_encrypt(bytes.data() + kIv, nullptr, reinterpret_cast<const uint8_t*>(text.data()), text.size(),
                                      reinterpret_cast<const uint8_t*>("host"), 4, nullptr, bytes.data(), key_);
        return to_base64(bytes.data(), bytes.size());
    }
    // Nothing for a message that a holder of the link did not write.
    std::optional<json> open(const std::string& sealed) const {
        const std::optional<Bytes> bytes = from_base64(sealed);
        if (!bytes || bytes->size() < kIv + crypto_aead_aes256gcm_ABYTES) return std::nullopt;
        std::string text(bytes->size() - kIv - crypto_aead_aes256gcm_ABYTES, '\0');
        if (crypto_aead_aes256gcm_decrypt(reinterpret_cast<uint8_t*>(text.data()), nullptr, nullptr, bytes->data() + kIv,
                                          bytes->size() - kIv, reinterpret_cast<const uint8_t*>("guest"), 5, bytes->data(), key_) != 0)
            return std::nullopt;
        json value = json::parse(text, nullptr, false);
        if (!value.is_object()) return std::nullopt;
        return value;
    }

private:
    static constexpr size_t kIv = crypto_aead_aes256gcm_NPUBBYTES;
    uint8_t secret_[16];
    uint8_t key_[crypto_aead_aes256gcm_KEYBYTES];
    std::string room_;
};

// Work for the Share's own thread. Callbacks of the library and of the server connection hold it, so
// one that comes late finds it closed instead of a Share that is gone.
class Queue {
public:
    void post(std::function<void()> work) {
        std::lock_guard lock(mutex_);
        if (closed_) return;
        work_.push_back(std::move(work));
        changed_.notify_one();
    }
    void close() {
        std::lock_guard lock(mutex_);
        closed_ = true;
        work_.clear();
        changed_.notify_one();
    }
    // Waits for work until then. False once closed.
    bool take(std::deque<std::function<void()>>& out, Clock::time_point until) {
        std::unique_lock lock(mutex_);
        changed_.wait_until(lock, until, [&] { return closed_ || !work_.empty(); });
        out.swap(work_);
        return !closed_;
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<std::function<void()>> work_;
    bool closed_ = false;
};

// The WebSocket to the server, which comes back by itself.
class Signal {
public:
    struct Events {
        std::function<void(bool)> connected;
        std::function<void(std::string)> message;
    };
    Signal(std::string path, Events events) : path_(to_wide(path)), events_(std::move(events)), thread_([this] { run(); }) {}
    ~Signal() {
        stop();
        thread_.join();
    }
    void stop() {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        // Also ends a call the thread is blocked in.
        if (handle_) WinHttpCloseHandle(std::exchange(handle_, nullptr));
        socket_ = false;
        wake_.notify_one();
    }
    void send(const std::string& text) {
        std::lock_guard lock(mutex_);
        if (socket_) WinHttpWebSocketSend(handle_, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, const_cast<char*>(text.data()), DWORD(text.size()));
    }

private:
    void run() {
        auto delay = 1000ms;
        for (;;) {
            if (session()) delay = 1000ms;
            events_.connected(false);
            std::unique_lock lock(mutex_);
            if (wake_.wait_for(lock, delay, [&] { return stopping_; })) return;
            delay = std::min(delay * 2, 30000ms);
        }
    }

    // Hands the handle to stop(), or closes it when that came first.
    bool adopt(HINTERNET handle, bool socket) {
        std::lock_guard lock(mutex_);
        if (stopping_) {
            WinHttpCloseHandle(handle);
            return false;
        }
        handle_ = handle;
        socket_ = socket;
        return true;
    }
    void drop() {
        std::lock_guard lock(mutex_);
        socket_ = false;
        if (handle_) WinHttpCloseHandle(std::exchange(handle_, nullptr));
    }

    // One connection, until it ends. True when it was established.
    bool session() {
        const HINTERNET internet = WinHttpOpen(L"beam", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
        if (!internet) return false;
        WinHttpSetTimeouts(internet, 10000, 10000, 10000, 10000);
        const HINTERNET server = WinHttpConnect(internet, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0);
        bool established = false;
        if (const HINTERNET socket = server ? upgrade(server) : nullptr) {
            established = true;
            events_.connected(true);
            receive(socket);
            drop();
        }
        if (server) WinHttpCloseHandle(server);
        WinHttpCloseHandle(internet);
        return established;
    }

    HINTERNET upgrade(HINTERNET server) {
        const HINTERNET request = WinHttpOpenRequest(server, L"GET", path_.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                     WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (!request || !adopt(request, false)) return nullptr;
        HINTERNET socket = nullptr;
        if (WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) &&
            WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr))
            socket = WinHttpWebSocketCompleteUpgrade(request, 0);
        drop();
        if (!socket) return nullptr;
        // Every ping is answered, so silence means the connection is dead.
        DWORD timeout = 75000;
        WinHttpSetOption(socket, WINHTTP_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof timeout);
        return adopt(socket, true) ? socket : nullptr;
    }

    void receive(HINTERNET socket) {
        std::string message;
        char buffer[8192];
        for (;;) {
            DWORD count = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
            if (WinHttpWebSocketReceive(socket, buffer, sizeof buffer, &count, &type) != NO_ERROR) return;
            if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) return;
            message.append(buffer, count);
            if (message.size() > 256 * 1024) return;
            if (type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) continue;
            events_.message(std::exchange(message, {}));
        }
    }

    std::wstring path_;
    Events events_;
    std::mutex mutex_;  // Guards the four below.
    std::condition_variable wake_;
    HINTERNET handle_ = nullptr;  // The request, then the WebSocket
    bool socket_ = false;
    bool stopping_ = false;
    std::thread thread_;
};

using Receiver = ShareState::Receiver;

struct Guest {
    std::string id;     // The server's
    uint64_t serial = 0;  // Ours: a reconnecting guest gets a new one.
    Receiver shown;
    std::shared_ptr<rtc::PeerConnection> peer;
    std::shared_ptr<rtc::DataChannel> channel;
    std::vector<rtc::Candidate> early;  // Before its answer
    bool answered = false;
    std::optional<Clock::time_point> deadline;  // To connect, or to come back

    // What it asked for
    std::deque<size_t> wanted;
    File file;
    bool open = false;      // The front of `wanted` was announced.
    uint64_t position = 0;  // In that file
    uint64_t sent = 0;

    Clock::time_point measured_at;
    uint64_t measured = 0;
};

}  // namespace

struct Share::Impl {
    explicit Impl(const LinkKey& key) : secret(key.secret) {}
    Secret secret;
    std::string url;
    std::vector<SourceFile> files;
    std::vector<std::string> list;  // The messages that carry the file list
    std::function<void(const ShareState&)> on_change;
    std::shared_ptr<Queue> queue = std::make_shared<Queue>();
    std::unique_ptr<Signal> signal;
    std::thread thread;

    // The rest is used on the thread only.
    ShareState::Status status = ShareState::Status::Connecting;
    std::vector<std::unique_ptr<Guest>> guests;
    uint64_t last_serial = 0;
    int last_number = 0;
    std::vector<char> block = std::vector<char>(kRead);
    ShareState shown;
    Clock::time_point shown_at{};
    Awake awake;

    void run() {
        auto next_ping = Clock::now() + kPing;
        std::deque<std::function<void()>> work;
        bool busy = false;
        for (;;) {
            auto until = next_ping;
            for (const auto& guest : guests) {
                if (guest->deadline) until = std::min(until, *guest->deadline);
                if (guest->shown.state == Receiver::State::Receiving) until = std::min(until, Clock::now() + kShowEvery);
            }
            if (!queue->take(work, busy ? Clock::now() : until)) break;
            for (; !work.empty(); work.pop_front()) work.front()();

            const auto now = Clock::now();
            if (now >= next_ping) {
                if (signal) signal->send("ping");
                next_ping = now + kPing;
            }
            for (const auto& guest : guests)
                if (guest->deadline && now >= *guest->deadline) end(*guest);
            busy = false;
            for (const auto& guest : guests) busy = pump(*guest) || busy;
            show(now);
        }
        for (const auto& guest : guests) close(*guest);
        awake.set(false);  // On this thread
    }

    void show(Clock::time_point now) {
        ShareState state{status, {}};
        bool receiving = false;
        for (const auto& guest : guests) {
            Receiver& receiver = guest->shown;
            if (receiver.state == Receiver::State::Receiving) {
                receiving = true;
                if (const std::chrono::duration<double> passed = now - guest->measured_at; passed >= 1s) {
                    const double speed = double(receiver.written - guest->measured) / passed.count();
                    receiver.speed = receiver.speed == 0 ? speed : receiver.speed * 0.6 + speed * 0.4;
                    guest->measured_at = now;
                    guest->measured = receiver.written;
                }
            }
            if (receiver.state != Receiver::State::Left || receiver.total > 0) state.receivers.push_back(receiver);
        }
        awake.set(receiving);
        if (state == shown) return;
        // Progress alone can wait a moment.
        const bool same_people = state.status == shown.status && std::ranges::equal(state.receivers, shown.receivers, {}, &Receiver::state, &Receiver::state);
        if (same_people && now - shown_at < kShowEvery) return;
        shown = std::move(state);
        shown_at = now;
        on_change(shown);
    }

    // The server

    void send(const Guest& guest, const json& value) {
        if (signal) signal->send(dump({{"to", guest.id}, {"data", secret.seal(value)}}));
    }

    void signalled(const std::string& text) {
        const json message = json::parse(text, nullptr, false);
        if (!message.is_object()) return;  // "pong"
        if (message.contains("refused")) {
            status = ShareState::Status::Refused;
            signal->stop();
            return;
        }
        if (const auto left = message.find("left"); left != message.end() && left->is_string()) {
            // Connected ones no longer need the server.
            Guest* guest = find(left->get<std::string>());
            if (guest && guest->shown.state == Receiver::State::Connecting) end(*guest, Receiver::State::Left);
            return;
        }
        const auto from = message.find("from"), data = message.find("data");
        if (from == message.end() || data == message.end() || !from->is_string() || !data->is_string()) return;
        const std::optional<json> inner = secret.open(data->get<std::string>());
        if (!inner) return;
        const std::string id = from->get<std::string>();
        if (inner->contains("hello")) return offer(id);
        Guest* guest = find(id);
        if (!guest || !guest->peer) return;
        // The other side can write anything here; the library throws on what it cannot use.
        try {
            if (const auto answer = inner->find("answer"); answer != inner->end()) {
                guest->peer->setRemoteDescription({answer->at("sdp").get<std::string>(), "answer"});
                guest->answered = true;
                for (rtc::Candidate& candidate : guest->early) guest->peer->addRemoteCandidate(std::move(candidate));
                guest->early.clear();
            }
            if (const auto found = inner->find("candidate"); found != inner->end()) {
                const std::string line = found->at("candidate").get<std::string>();
                if (line.empty()) return;  // There are no more.
                rtc::Candidate candidate(line, found->value("sdpMid", "0"));
                if (guest->answered) guest->peer->addRemoteCandidate(std::move(candidate));
                else if (guest->early.size() < 64) guest->early.push_back(std::move(candidate));
            }
        } catch (const std::exception&) {
        }
    }

    // Receivers

    Guest* find(const std::string& id) {
        const auto it = std::ranges::find(guests, id, &Guest::id);
        return it == guests.end() ? nullptr : it->get();
    }

    // Runs on our thread, if that guest's connection is still the same one.
    auto later(uint64_t serial, auto work) {
        return [this, queue = queue, serial, work] {
            queue->post([this, serial, work] {
                const auto it = std::ranges::find(guests, serial, &Guest::serial);
                if (it != guests.end() && (*it)->peer) work(**it);
            });
        };
    }

    void offer(const std::string& id) {
        Guest* guest = find(id);
        if (!guest) {
            guest = guests.emplace_back(std::make_unique<Guest>()).get();
            guest->shown.number = ++last_number;
        } else {
            close(*guest);
            const int number = guest->shown.number;
            *guest = Guest();
            guest->shown.number = number;
        }
        guest->id = id;
        const uint64_t serial = guest->serial = ++last_serial;
        guest->deadline = Clock::now() + kConnectTimeout;

        rtc::Configuration configuration;
        configuration.iceServers.emplace_back("stun:stun.cloudflare.com:3478");
        configuration.iceServers.emplace_back("stun:stun.l.google.com:19302");
        try {
            guest->peer = std::make_shared<rtc::PeerConnection>(configuration);
            guest->peer->onLocalDescription([this, serial](rtc::Description description) {
                later(serial, [this, type = description.typeString(), sdp = std::string(description)](Guest& guest) {
                    send(guest, {{"offer", {{"type", type}, {"sdp", sdp}}}});
                })();
            });
            guest->peer->onLocalCandidate([this, serial](rtc::Candidate candidate) {
                later(serial, [this, line = candidate.candidate(), mid = candidate.mid()](Guest& guest) {
                    send(guest, {{"candidate", {{"candidate", line}, {"sdpMid", mid}}}});
                })();
            });
            guest->peer->onStateChange([this, serial](rtc::PeerConnection::State state) {
                later(serial, [this, state](Guest& guest) { state_changed(guest, state); })();
            });
            guest->channel = guest->peer->createDataChannel("beam");
            guest->channel->setBufferedAmountLowThreshold(kMaxBuffered / 2);
            guest->channel->onOpen(later(serial, [this](Guest& guest) {
                guest.shown.state = Receiver::State::Looking;
                for (const std::string& part : list) guest.channel->send(part);
            }));
            guest->channel->onClosed(later(serial, [this](Guest& guest) { end(guest); }));
            guest->channel->onBufferedAmountLow(later(serial, [](Guest&) {}));  // Only wakes the thread.
            guest->channel->onMessage([](rtc::binary) {}, [this, serial](std::string text) {
                later(serial, [this, text = std::move(text)](Guest& guest) { asked(guest, text); })();
            });
        } catch (const std::exception&) {
            end(*guest);
        }
    }

    void state_changed(Guest& guest, rtc::PeerConnection::State state) {
        using State = rtc::PeerConnection::State;
        if (state == State::Connected) guest.deadline.reset();
        if (state == State::Disconnected) guest.deadline = Clock::now() + kLostTimeout;
        if (state == State::Failed || state == State::Closed) end(guest);
    }

    void end(Guest& guest) {
        end(guest, guest.shown.state == Receiver::State::Connecting ? Receiver::State::Failed : Receiver::State::Left);
    }
    void end(Guest& guest, Receiver::State state) {
        if (guest.shown.state != Receiver::State::Done) guest.shown.state = state;
        close(guest);
    }

    static void close(Guest& guest) {
        guest.deadline.reset();
        guest.wanted.clear();
        guest.file.close();
        if (guest.channel) guest.channel->resetCallbacks();
        if (guest.peer) {
            guest.peer->resetCallbacks();
            guest.peer->close();
        }
        guest.channel.reset();
        guest.peer.reset();
    }

    // Files

    void asked(Guest& guest, const std::string& text) {
        const json message = json::parse(text, nullptr, false);
        if (!message.is_object()) return;
        const auto number = [&](const char* name) -> std::optional<uint64_t> {
            const auto it = message.find(name);
            if (it == message.end() || !it->is_number_unsigned()) return std::nullopt;
            return it->get<uint64_t>();
        };
        std::deque<size_t> wanted;
        // "get" is from pages opened before 2026-12-25, "from" and "to" from newer ones.
        if (const auto get = message.find("get"); get != message.end() && get->is_array()) {
            for (const json& index : *get) {
                if (!index.is_number_unsigned() || index.get<uint64_t>() >= files.size() || wanted.size() == files.size()) return end(guest);
                wanted.push_back(index.get<size_t>());
            }
        } else if (const auto from = number("from"), to = number("to"); from && to) {
            if (*from >= *to || *to > files.size()) return end(guest);
            for (size_t i = *from; i < *to; ++i) wanted.push_back(i);
        }
        if (!wanted.empty()) {
            const uint64_t offset = number("offset").value_or(0);
            if (offset > files[wanted.front()].size) return end(guest);
            uint64_t total = 0;
            for (const size_t index : wanted) total += files[index].size;
            guest.file.close();
            guest.wanted = std::move(wanted);
            guest.open = false;
            guest.position = offset;
            guest.sent = 0;
            guest.shown.state = Receiver::State::Receiving;
            guest.shown.written = 0;
            guest.shown.total = total - offset;
            guest.shown.speed = 0;
            guest.measured = 0;
            guest.measured_at = Clock::now();
        }
        if (const auto ack = number("ack")) guest.shown.written = std::min({*ack, guest.sent, guest.shown.total});
        if (message.contains("done") && guest.shown.state == Receiver::State::Receiving) {
            guest.shown.state = Receiver::State::Done;
            guest.shown.written = guest.shown.total;
        }
    }

    // Sends the next block. False when there is nothing to send now.
    bool pump(Guest& guest) {
        if (guest.wanted.empty() || !guest.channel || !guest.channel->isOpen()) return false;
        if (guest.channel->bufferedAmount() > kMaxBuffered || guest.sent - guest.shown.written > kMaxUnwritten) return false;
        const size_t index = guest.wanted.front();
        const SourceFile& source = files[index];
        try {
            if (!guest.open) {
                guest.open = true;
                guest.channel->send(dump({{"file", index}}));
                guest.file = File::open_read(source.path);
                const std::optional<FileInfo> info = guest.file ? guest.file.info() : std::nullopt;
                // Changed since the link was made: the receiver was promised another size.
                if (!info || info->size != source.size || !guest.file.seek(guest.position) ||
                    (guest.position > 0 && info->modified != source.modified)) return next(guest, "failed");
            }
            const size_t size = size_t(std::min<uint64_t>(kRead, source.size - guest.position));
            for (size_t filled = 0; filled < size;) {
                const long long count = guest.file.read(block.data() + filled, size - filled);
                if (count <= 0) return next(guest, "failed");
                filled += size_t(count);
            }
            for (size_t at = 0; at < size; at += kPiece)
                guest.channel->send(reinterpret_cast<const rtc::byte*>(block.data() + at), std::min(kPiece, size - at));
            guest.position += size;
            guest.sent += size;
            return guest.position < source.size || next(guest, "end");
        } catch (const std::exception&) {  // It closed meanwhile.
            end(guest);
            return false;
        }
    }

    bool next(Guest& guest, const char* result) {
        guest.channel->send(dump({{result, guest.wanted.front()}}));
        guest.file.close();
        guest.wanted.pop_front();
        guest.open = false;
        guest.position = 0;
        return true;
    }

    void make_list() {
        json part = json::array();
        size_t size = 0;
        const auto flush = [&](bool last) {
            json message{{"files", std::move(part)}};
            if (!last) message["more"] = true;
            list.push_back(dump(message));
            part = json::array();
            size = 0;
        };
        for (const SourceFile& file : files) {
            json entry{{"path", file.name}, {"size", file.size}, {"modified", unix_ms(file.modified)}};
            const size_t length = dump(entry).size() + 1;
            if (size && size + length > kListPart) flush(false);
            part.push_back(std::move(entry));
            size += length;
        }
        flush(true);
    }
};

Share::Share(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

std::unique_ptr<Share> Share::start(std::vector<SourceFile> files, std::function<void(const ShareState&)> on_change, std::string& error,
                                    std::optional<LinkKey> key) {
    if (files.empty()) error = "there are no files in it";
    else if (files.size() > kMaxFiles) error = "a link can have up to 100,000 files; put them in a zip file";
    else if (sodium_init() < 0 || !crypto_aead_aes256gcm_is_available()) error = "this processor has no AES instructions";
    if (!error.empty()) return nullptr;
    static const bool once = [] {
        rtc::SetThreadPoolSize(4);
        return true;
    }();
    (void)once;

    if (!key) {
        key.emplace();
        randombytes_buf(key->secret.data(), key->secret.size());
        randombytes_buf(key->host.data(), key->host.size());
    }
    auto impl = std::make_unique<Impl>(*key);
    impl->url = kPage + impl->secret.code();
    impl->files = std::move(files);
    impl->make_list();
    impl->on_change = std::move(on_change);
    Impl* self = impl.get();
    // After this thread: the queue keeps what arrives before it runs.
    impl->signal = std::make_unique<Signal>("/beam/signal/" + impl->secret.room() + "?host=" + to_base64(key->host.data(), key->host.size()),
        Signal::Events{
            [self, queue = impl->queue](bool connected) {
                queue->post([self, connected] {
                    if (self->status != ShareState::Status::Refused)
                        self->status = connected ? ShareState::Status::Ready : ShareState::Status::Connecting;
                });
            },
            [self, queue = impl->queue](std::string text) {
                queue->post([self, text = std::move(text)] { self->signalled(text); });
            },
        });
    impl->thread = std::thread([self] { self->run(); });
    return std::unique_ptr<Share>(new Share(std::move(impl)));
}

Share::~Share() {
    impl_->queue->close();
    impl_->thread.join();
    impl_->signal.reset();
}

const std::string& Share::url() const { return impl_->url; }

}  // namespace beam
