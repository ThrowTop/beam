#include "folders.h"

#include <sodium.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <set>

#include "awake.h"
#include "background.h"
#include "folder_files.h"
#include "wire.h"

namespace beam {

namespace fs = std::filesystem;

namespace {

// Wire format, version 1; one message is one encrypted frame. The owner's list gives every file a number. A changed file
// gets a new one. Answers come in the order of the requests: Data..., then End, or Stop when the file changed or cannot be read.
constexpr uint8_t kVersion = 1;
enum class Type : uint8_t {
    Hello = 1,  // version u8; the owner's first message
    Files = 2,  // repeated: number u64, size u64, modified u64, length u16, name (UTF-8)
    Gone = 3,   // repeated: number u64
    Ready = 4,  // whole u8. The list is complete up to here; 0: a part of the folder could not be read
    Data = 5,   // bytes
    End = 6,
    Stop = 7,
    Get = 16,   // number u64, offset u64; the only thing a reader sends
};

constexpr size_t kChunk = 64 * 1024;
constexpr size_t kWindow = 8 * 1024 * 1024;  // Unacknowledged bytes; above libudx's 4 MiB window.
constexpr size_t kAnswerCost = 256;          // What even an empty message takes in memory.
constexpr size_t kAhead = 32;                // Requests on their way, so small files do not wait for each other.
constexpr int kMaxReaders = 32;
constexpr uint64_t kSettle = 700;            // Changes often come in bursts.
constexpr uint64_t kLongestSettle = 5000;
constexpr uint64_t kFirstRetry = 2000, kLastRetry = 10 * 60 * 1000;
constexpr uint64_t kShowEvery = 200;
constexpr uint64_t kMeasureEvery = 500;
constexpr size_t kCountUpTo = 10'000;        // Files. Finding the place of one among more takes too long for every kShowEvery.
constexpr uint64_t kStayAwake = 16 << 20;    // Without a break. Small changes now and then must not keep a PC from sleeping.
constexpr uint64_t kFileCost = 4096;         // What a file counts for that, however small it is.

// Fires once, unless it is stopped or destroyed before.
class Timer {
public:
    Timer(uv_loop_t* loop, std::function<void()> run) : inner_(new Inner{{}, std::move(run)}) {
        uv_timer_init(loop, &inner_->timer);
        inner_->timer.data = inner_;
    }
    ~Timer() {
        uv_close(reinterpret_cast<uv_handle_t*>(&inner_->timer), [](uv_handle_t* handle) { delete static_cast<Inner*>(handle->data); });
    }
    Timer(const Timer&) = delete;
    Timer& operator=(const Timer&) = delete;
    void start(uint64_t ms) {
        uv_timer_start(&inner_->timer, [](uv_timer_t* timer) { static_cast<Inner*>(timer->data)->run(); }, ms, 0);
    }
    void stop() { uv_timer_stop(&inner_->timer); }

private:
    struct Inner {
        uv_timer_t timer;
        std::function<void()> run;
    };
    Inner* inner_;
};

// Windows reports changes below a folder. `name` is null when there were too many to list.
class Watch {
public:
    using Run = std::function<void(const char* name, bool added_or_removed, bool failed)>;
    Watch(uv_loop_t* loop, const fs::path& folder, Run run) : inner_(new Inner{{}, std::move(run)}) {
        uv_fs_event_init(loop, &inner_->event);
        inner_->event.data = inner_;
        ok_ = uv_fs_event_start(&inner_->event, [](uv_fs_event_t* event, const char* name, int events, int status) {
            static_cast<Inner*>(event->data)->run(name, events & UV_RENAME, status < 0);
        }, to_utf8(folder.native()).c_str(), UV_FS_EVENT_RECURSIVE) == 0;
    }
    ~Watch() {
        uv_close(reinterpret_cast<uv_handle_t*>(&inner_->event), [](uv_handle_t* handle) { delete static_cast<Inner*>(handle->data); });
    }
    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;
    bool ok() const { return ok_; }

private:
    struct Inner {
        uv_fs_event_t event;
        Run run;
    };
    Inner* inner_;
    bool ok_ = false;
};

struct Speed {
    double now = 0;  // Bytes a second
    uint64_t since = 0, bytes = 0;
    void add(uint64_t count, uint64_t time) {
        if (since == 0) since = time;
        bytes += count;
        if (time - since < kMeasureEvery) return;
        const double latest = double(bytes) * 1000 / double(time - since);
        now = now == 0 ? latest : now * 0.7 + latest * 0.3;
        since = time;
        bytes = 0;
    }
};

uint64_t saturating_add(uint64_t a, uint64_t b) { return a + b < a ? UINT64_MAX : a + b; }

}  // namespace

struct Folders::Folder {
    uv_loop_t* loop;
    hyperdht_t* dht;
    FolderSpec spec;
    fs::path root;
    OnState on_state;
    FolderState state;
    uint64_t shown_at = 0;
    bool closed = false;

    Folder(uv_loop_t* loop, hyperdht_t* dht, FolderSpec given, OnState on_state)
        : loop(loop), dht(dht), spec(std::move(given)), root(long_path(spec.path)), on_state(std::move(on_state)) {
        state.id = spec.code.key;
    }
    virtual ~Folder() = default;
    virtual void start() = 0;
    virtual void sync() = 0;
    virtual void network_changed() {}
    virtual void close(std::function<void()> done) = 0;

    void show(bool progress = false) {
        if (closed) return;
        const uint64_t now = uv_now(loop);
        if (progress && now - shown_at < kShowEvery) return;
        shown_at = now;
        on_state(state);
    }
    void fail(std::string problem) {
        state.status = FolderState::Status::Problem;
        state.problem = std::move(problem);
        show();
    }
};

namespace {

using Status = FolderState::Status;

// The owner's side

struct Mine : Folders::Folder, std::enable_shared_from_this<Mine> {
    using Folder::Folder;

    struct Wanted {
        uint64_t number, offset;
    };
    struct Link : std::enable_shared_from_this<Link> {
        std::shared_ptr<Mine> folder;
        hyperdht_stream_t* stream = nullptr;  // Null once closed.
        bool open = false, listed = false, ending = false;
        std::deque<Wanted> wanted;
        File file;
        FileInfo info;
        std::string name;
        uint64_t offset = 0;
        size_t in_flight = 0;
        uint64_t busy = 0;  // Sent since it last had nothing to do
        bool sending = false;  // It is in state.sending
        Speed speed;
        Awake awake;
    };
    struct Shared {
        uint64_t number;
        Entry entry;
        bool refused = false;  // A reader did not get it: when it changes in any way, it gets a new number.
    };

    hyperdht_server_t* server = nullptr;
    std::vector<std::shared_ptr<Link>> links;
    std::map<std::string, Shared> files;  // By name_key
    std::map<uint64_t, std::string> numbers;
    uint64_t last_number = 0;
    bool whole = true, scanned = false, working = false, rescan = true;
    std::map<std::string, bool> changes;  // Name, and whether it was added or removed
    std::unique_ptr<Watch> watch;
    std::unique_ptr<Timer> settle;
    uint64_t changing_since = 0;

    void start() override {
        settle = std::make_unique<Timer>(loop, [this] { look(); });
        hyperdht_keypair_t keys;
        hyperdht_keypair_from_seed(&keys, spec.seed.data());
        server = hyperdht_server_create(dht);
        hyperdht_server_set_firewall(server, [](const uint8_t* key, const char*, uint16_t, void* data) {
            auto* self = static_cast<Mine*>(data);
            const Key reader = reader_key(self->spec.code.secret);
            return self->closed || self->links.size() >= kMaxReaders || sodium_memcmp(key, reader.data(), reader.size()) != 0 ? 1 : 0;
        }, this);
        const int result = hyperdht_server_listen(server, &keys, [](const hyperdht_connection_t* connection, void* data) {
            static_cast<Mine*>(data)->open_link(connection);
        }, this);
        hyperdht_keypair_zero(&keys);
        if (result != 0) return fail("cannot listen");
        look();
    }

    void sync() override {
        rescan = true;
        look();
    }

    void close(std::function<void()> done) override {
        closed = true;
        watch.reset();
        settle.reset();
        for (const auto& link : std::vector(links)) drop(*link);
        if (!server) return done();
        // Its callbacks point here until it is closed.
        auto* last = new std::pair{shared_from_this(), std::move(done)};
        hyperdht_server_close(std::exchange(server, nullptr), [](void* data) {
            const std::unique_ptr<std::pair<std::shared_ptr<Mine>, std::function<void()>>> last(static_cast<decltype(last.get())>(data));
            last->second();
        }, last);
    }

    // What is in the folder

    void changed(const char* name, bool added_or_removed, bool failed) {
        if (!name || failed) {
            rescan = true;
        } else {
            std::string text = name;
            std::ranges::replace(text, '\\', '/');
            if (!safe_relative_path(text)) return;
            changes[text] |= added_or_removed;
        }
        settle_soon();
        if (failed) watch.reset();
    }

    // After a quiet moment, but not never when something in the folder changes all the time.
    void settle_soon() {
        const uint64_t now = uv_now(loop);
        if (!changing_since) changing_since = now;
        if (now - changing_since < kLongestSettle) settle->start(kSettle);
    }

    struct Found {
        std::vector<std::string> looked;  // Names that were looked at. What `files` has at or below them and is not in `now` is gone.
        std::vector<Entry> now;
        bool all = false, whole = true, there = true;
    };

    void look() {
        if (closed || working || (!rescan && changes.empty())) return;
        working = true;
        changing_since = 0;
        const bool all = std::exchange(rescan, false);
        // Before the look, so no change falls between the two.
        if (all && (!watch || !watch->ok()))
            watch = std::make_unique<Watch>(loop, root, [this](const char* name, bool moved, bool failed) { changed(name, moved, failed); });
        in_background(loop, [root = root, all, names = std::exchange(changes, {})] {
            Found found;
            found.all = all;
            if (all) {
                Listing list = list_folder(root);
                found.now = std::move(list.files);
                found.whole = list.whole;
                found.there = GetFileAttributesW(root.c_str()) != INVALID_FILE_ATTRIBUTES;
                return found;
            }
            for (const auto& [name, moved] : names) {
                const Look look = look_at(root, name);
                if (look.kind == Look::Kind::Unreadable) continue;
                if (look.kind == Look::Kind::Folder && !moved) continue;  // Something in it changed, which is reported too.
                found.looked.push_back(name);
                if (look.kind == Look::Kind::File) found.now.push_back({name, look.info});
                if (look.kind != Look::Kind::Folder) continue;
                Listing list = list_folder(root, name);
                if (!list.whole) found.whole = false;
                std::ranges::move(list.files, std::back_inserter(found.now));
            }
            return found;
        }, [self = weak_from_this()](Found found) {
            const auto mine = self.lock();
            if (!mine || mine->closed) return;
            mine->working = false;
            mine->apply(std::move(found));
            if (mine->rescan || !mine->changes.empty()) mine->settle_soon();
        });
    }

    void apply(Found found) {
        // Readers keep what they have: a folder on a drive that was pulled out has not been emptied.
        if (!found.there) {
            scanned = false;
            return fail("The folder is not there");
        }
        whole = found.all ? found.whole : whole && found.whole;

        std::map<std::string, const Entry*> now;
        for (const Entry& entry : found.now) now[name_key(entry.name)] = &entry;
        std::vector<uint64_t> gone, added;
        const auto remove = [&](std::map<std::string, Shared>::iterator it) {
            gone.push_back(it->second.number);
            numbers.erase(it->second.number);
            return files.erase(it);
        };
        // Where a part could not be read, nothing counts as deleted.
        if (found.all && found.whole) {
            for (auto it = files.begin(); it != files.end();) it = now.contains(it->first) ? std::next(it) : remove(it);
        } else if (!found.all && found.whole) {
            for (const std::string& name : found.looked) {
                const std::string key = name_key(name), below = key + "/";
                if (const auto it = files.find(key); it != files.end() && !now.contains(key)) remove(it);
                for (auto it = files.lower_bound(below); it != files.end() && it->first.starts_with(below);)
                    it = now.contains(it->first) ? std::next(it) : remove(it);
            }
        }
        for (const auto& [key, entry] : now) {
            const auto it = files.find(key);
            if (it != files.end()) {
                if (it->second.entry.info == entry->info && !it->second.refused) continue;
                remove(it);
            }
            files[key] = {++last_number, *entry};
            numbers[last_number] = key;
            added.push_back(last_number);
        }
        scanned = files.size() <= kMaxFolderFiles;
        if (!scanned) {
            for (const auto& link : std::vector(links)) drop(*link);
            return fail("Too many files, more than 500,000");
        }
        state.status = Status::Ready;
        state.problem = whole ? "" : "Some of it cannot be read";
        state.files = files.size();
        state.size = 0;
        for (const auto& [key, file] : files) state.size += file.entry.info.size;
        show();
        if (watch && !watch->ok()) fail("Windows cannot watch this folder. Use Sync after changes.");

        for (const auto& link : links) {
            if (!link->open || link->ending) continue;
            if (!link->listed) send_list(*link);
            else if (!gone.empty() || !added.empty()) send_changes(*link, gone, added);
        }
    }

    // Talking to a reader

    void open_link(const hyperdht_connection_t* connection) {
        if (closed) return;
        auto link = std::make_shared<Link>();
        link->folder = shared_from_this();
        links.push_back(link);
        link->stream = hyperdht_stream_open(dht, connection, [](void* data) {
            auto* link = static_cast<Link*>(data);
            Mine& self = *link->folder;
            if (self.closed) return;
            link->open = true;
            self.count();
            self.write(*link, Writer(Type::Hello).u8(kVersion));
            if (self.scanned) self.send_list(*link);
        }, [](const uint8_t* bytes, size_t size, void* data) {
            const auto link = static_cast<Link*>(data)->shared_from_this();
            if (size > 0 && link->stream && !link->ending) link->folder->on_message(*link, {bytes, size});
        }, [](void* data) {
            const auto link = static_cast<Link*>(data)->shared_from_this();
            const auto self = link->folder;
            link->stream = nullptr;
            link->file.close();
            link->awake.set(false);
            link->open = false;
            std::erase(self->links, link);
            self->count();
        }, link.get());
        if (!link->stream) std::erase(links, link);
    }

    void count() {
        state.readers = int(std::ranges::count(links, true, &Link::open));
        list_sending();
        show();
    }

    void list_sending() {
        state.sending.clear();
        for (const auto& link : links) {
            if (!link->open || !link->sending) continue;
            const auto at = files.size() <= kCountUpTo ? files.find(name_key(link->name)) : files.end();
            state.sending.push_back({link->name, link->offset - std::min<uint64_t>(link->offset, link->in_flight), link->info.size,
                                     at == files.end() ? 0 : uint64_t(std::distance(files.begin(), at)) + 1, link->speed.now});
        }
    }

    void arrived(Link& link, size_t bytes) {
        link.speed.add(bytes, uv_now(loop));
        const bool before = std::exchange(link.sending, link.file || !link.wanted.empty() || link.in_flight > 0);
        if (!link.sending) link.speed = {};
        if (before == link.sending && uv_now(loop) - shown_at < kShowEvery) return;
        list_sending();
        show();
    }

    // For one that breaks the rules: a polite close would wait for it. Its on_close can run in here.
    void drop(Link& link) {
        const auto held = link.shared_from_this();
        link.ending = true;
        link.file.close();
        link.wanted.clear();
        link.awake.set(false);
        if (link.stream) hyperdht_stream_destroy(link.stream);
    }

    void write(Link& link, const Writer& message) {
        if (link.stream) hyperdht_stream_write(link.stream, message.data().data(), message.data().size());
    }

    void send_list(Link& link) {
        link.listed = true;
        std::vector<uint64_t> all;
        for (const auto& [number, key] : numbers) all.push_back(number);
        send_changes(link, {}, all);
    }

    void send_changes(Link& link, const std::vector<uint64_t>& gone, const std::vector<uint64_t>& added) {
        for (size_t at = 0; at < gone.size();) {
            Writer message(Type::Gone);
            for (; at < gone.size() && message.data().size() < kChunk - 8; ++at) message.u64(gone[at]);
            write(link, message);
        }
        for (size_t at = 0; at < added.size();) {
            Writer message(Type::Files);
            for (; at < added.size() && message.data().size() < kChunk / 2; ++at) {
                const Entry& entry = files.at(numbers.at(added[at])).entry;
                message.u64(added[at]).u64(entry.info.size).u64(entry.info.modified).u16(uint16_t(entry.name.size())).text(entry.name);
            }
            write(link, message);
        }
        write(link, Writer(Type::Ready).u8(whole));
    }

    void on_message(Link& link, std::span<const uint8_t> message) {
        Reader reader(message.subspan(1));
        const Wanted wanted{reader.u64(), reader.u64()};
        if (Type(message[0]) != Type::Get || !reader.complete() || !link.listed || link.wanted.size() >= 2 * kAhead) return drop(link);
        link.wanted.push_back(wanted);
        if (!link.file) serve(link);
    }

    void serve(Link& link) {
        while (!link.wanted.empty() && !link.file && !link.ending && link.in_flight < kWindow) {
            const Wanted wanted = link.wanted.front();
            link.wanted.pop_front();
            const auto known = numbers.find(wanted.number);
            if (known == numbers.end()) {
                answer(link, Writer(Type::Stop).data());
                continue;
            }
            const Entry& entry = files.at(known->second).entry;
            link.file = open_inside(root, entry.name);
            if (!link.file || link.file.info() != entry.info || wanted.offset > entry.info.size || !link.file.seek(wanted.offset)) {
                stop(link, std::string(entry.name));
                continue;
            }
            link.name = entry.name;
            link.info = entry.info;
            link.offset = wanted.offset;
            link.busy += kFileCost;
            pump(link);
        }
        if (link.wanted.empty() && !link.file && link.in_flight == 0) link.busy = 0;
        link.awake.set(link.busy >= kStayAwake && !link.ending);
    }

    void stop(Link& link, const std::string& name) {
        answer(link, Writer(Type::Stop).data());
        if (const auto it = files.find(name_key(name)); it != files.end()) it->second.refused = true;
        if (!link.file) return;  // Some program keeps it for itself. Asking again and again would not help.
        link.file.close();
        changes[name];
        settle_soon();
    }

    // Counts until the reader has it, so one that asks faster than it takes answers has to wait, and is dropped if it does not.
    bool answer(Link& link, std::span<const uint8_t> message) {
        struct Sent {
            std::weak_ptr<Link> link;
            size_t size;
        };
        auto* sent = new Sent{link.weak_from_this(), message.size() + kAnswerCost};
        const int result = hyperdht_stream_write_with_drain(link.stream, message.data(), message.size(), [](hyperdht_stream_t*, void* data) {
            const std::unique_ptr<Sent> sent(static_cast<Sent*>(data));
            const auto link = sent->link.lock();
            if (!link || !link->stream) return;
            link->in_flight -= sent->size;
            if (link->ending) return;
            if (link->file) link->folder->pump(*link);
            link->folder->serve(*link);
            link->folder->arrived(*link, sent->size - kAnswerCost);
        }, sent);
        if (result >= 0) {
            link.in_flight += sent->size;
            return true;
        }
        delete sent;  // The stream is closing.
        link.file.close();
        link.wanted.clear();
        return false;
    }

    void pump(Link& link) {
        static thread_local std::vector<uint8_t> chunk(kChunk + 1);
        chunk[0] = uint8_t(Type::Data);
        while (link.offset < link.info.size && link.in_flight < kWindow) {
            const long long count = link.file.read(chunk.data() + 1, size_t(std::min<uint64_t>(kChunk, link.info.size - link.offset)));
            if (count <= 0) return stop(link, std::string(link.name));
            if (!answer(link, {chunk.data(), size_t(count) + 1})) return;
            link.offset += uint64_t(count);
            link.busy += uint64_t(count);
        }
        if (link.offset < link.info.size) return;
        if (link.file.info() != link.info) return stop(link, std::string(link.name));
        link.file.close();
        answer(link, Writer(Type::End).data());
    }
};

// The reader's side

struct Copy : Folders::Folder, std::enable_shared_from_this<Copy> {
    Folders::Recycle recycle;

    Copy(uv_loop_t* loop, hyperdht_t* dht, FolderSpec spec, Folders::OnState on_state, Folders::Recycle recycle)
        : Folder(loop, dht, std::move(spec), std::move(on_state)), recycle(std::move(recycle)) {}

    struct Shared {
        uint64_t number;
        Entry entry;
    };
    struct Link : std::enable_shared_from_this<Link> {
        std::shared_ptr<Copy> folder;
        hyperdht_stream_t* stream = nullptr;
        bool ending = false;
    };
    struct Asked {
        std::string key;
        Entry entry;
        fs::path part;
        uint64_t offset;
    };

    std::shared_ptr<Link> link;
    std::unique_ptr<Timer> timer;
    uint64_t wait = kFirstRetry;
    bool ready = false, dialing = false, greeted = false, listed = false, whole = false, planning = false, no_room = false;
    std::map<std::string, Shared> files;  // By name_key
    std::map<uint64_t, std::string> numbers;
    Record record;
    std::set<std::string> touched;  // Keys that changed since the last Ready
    std::set<std::string> dirty;    // Keys to compare with the disk
    std::set<std::string> fetch;
    uint64_t fetch_size = 0;
    std::deque<Asked> asked;
    std::set<std::string> failed;
    File file;                 // The one at the front of `asked`
    std::map<fs::path, Entry> parts;  // Files that have arrived in part
    uint64_t saved = 0;               // Of the one at the front: noted as safe on the drive, or about to be
    bool saving = false;
    uint64_t busy = 0;  // Received since there was last nothing to copy
    Speed speed;
    Awake awake;

    fs::path hidden() const { return root / L".beam"; }

    struct Loaded {
        std::map<fs::path, Entry> parts;
        Record record;
        bool exact_times = false;
    };

    void start() override {
        timer = std::make_unique<Timer>(loop, [this] { connect(); });
        in_background(loop, [root = root, hidden = hidden()] {
            std::error_code error;
            fs::create_directories(hidden, error);
            SetFileAttributesW(hidden.c_str(), FILE_ATTRIBUTE_HIDDEN);
            return Loaded{load_parts(root), Record::load(root), keeps_exact_times(hidden)};
        }, [self = weak_from_this()](Loaded loaded) {
            const auto copy = self.lock();
            if (!copy || copy->closed) return;
            if (!loaded.exact_times) return copy->fail("beam cannot keep a copy on this drive. Choose a folder on a normal Windows drive.");
            copy->parts = std::move(loaded.parts);
            copy->record = std::move(loaded.record);
            copy->ready = true;
            copy->connect();
        });
    }

    void sync() override {
        if (listed) {
            compare_all();
        } else if (!ready) {
            start();
        } else if (!link && !dialing) {
            wait = kFirstRetry;
            timer->start(0);
        }
    }

    void network_changed() override {
        if (!listed) sync();
    }

    void close(std::function<void()> done) override {
        closed = true;
        timer.reset();
        record.flush();
        file.close();
        awake.set(false);
        if (link && link->stream) {
            link->ending = true;
            hyperdht_stream_close(link->stream);
        }
        done();
    }

    // The connection

    void connect() {
        if (closed || dialing || link) return;
        dialing = true;
        hyperdht_keypair_t keys;
        const Key seed = reader_seed(spec.code.secret);
        hyperdht_keypair_from_seed(&keys, seed.data());
        hyperdht_connect_opts_t options;
        hyperdht_connect_opts_default(&options);
        options.keypair = &keys;
        auto* self = new std::weak_ptr(weak_from_this());
        const int result = hyperdht_connect_ex(dht, spec.code.key.data(), &options, [](int error, const hyperdht_connection_t* connection, void* data) {
            const std::unique_ptr<std::weak_ptr<Copy>> weak(static_cast<std::weak_ptr<Copy>*>(data));
            const auto self = weak->lock();
            if (!self || self->closed) return;
            self->dialing = false;
            if (error == 0) self->open_link(connection);
            else self->retry();
        }, self);
        hyperdht_keypair_zero(&keys);
        if (result == 0) return;
        delete self;
        dialing = false;
        retry();
    }

    void retry() {
        if (closed) return;
        state.status = Status::Waiting;
        show();
        timer->start(wait);
        wait = std::min(2 * wait, kLastRetry);
    }

    void open_link(const hyperdht_connection_t* connection) {
        link = std::make_shared<Link>();
        link->folder = shared_from_this();
        link->stream = hyperdht_stream_open(dht, connection, [](void*) {}, [](const uint8_t* bytes, size_t size, void* data) {
            const auto link = static_cast<Link*>(data)->shared_from_this();
            Copy& self = *link->folder;
            if (size == 0 || !link->stream || link->ending) return;
            if (!self.on_message({bytes, size})) {
                link->ending = true;
                self.wait = kLastRetry;  // It breaks the rules, or is newer: no use asking often.
                hyperdht_stream_destroy(link->stream);
            }
        }, [](void* data) {
            const auto link = static_cast<Link*>(data)->shared_from_this();
            link->stream = nullptr;
            const auto self = std::exchange(link->folder, nullptr);
            self->disconnected();
        }, link.get());
        if (!link->stream) {
            link.reset();
            retry();
        }
    }

    void disconnected() {
        link.reset();
        file.close();
        busy = 0;
        awake.set(false);
        record.flush();
        files.clear();
        numbers.clear();
        touched.clear();
        dirty.clear();
        fetch.clear();
        asked.clear();
        broken = false;
        speed = {};
        state.speed = 0;
        state.files = state.size = 0;
        greeted = listed = false;
        retry();
    }

    // Messages from the owner. False: it breaks the rules.

    bool on_message(std::span<const uint8_t> message) {
        Reader reader(message.subspan(1));
        const Type type = Type(message[0]);
        if (!greeted) {
            greeted = type == Type::Hello && reader.u8() == kVersion;
            state.problem = greeted ? "" : "The other PC has another version of beam";
            return greeted;
        }
        switch (type) {
            case Type::Files:
                while (reader.more()) {
                    Shared one{reader.u64(), {}};
                    one.entry.info = {reader.u64(), 0};
                    one.entry.info.modified = reader.u64();
                    const uint16_t length = reader.u16();
                    one.entry.name = reader.text(length);
                    if (one.entry.name.size() != length || numbers.contains(one.number) || files.size() >= kMaxFolderFiles) return false;
                    if (!safe_relative_path(one.entry.name)) continue;
                    const std::string key = name_key(one.entry.name);
                    if (const auto old = files.find(key); old != files.end()) {
                        numbers.erase(old->second.number);
                        state.size -= old->second.entry.info.size;
                    }
                    state.size += one.entry.info.size;
                    numbers[one.number] = key;
                    files[key] = std::move(one);
                    touched.insert(key);
                }
                return reader.complete();
            case Type::Gone:
                while (reader.more()) {
                    const auto it = numbers.find(reader.u64());
                    if (it == numbers.end()) continue;
                    touched.insert(it->second);
                    state.size -= files.at(it->second).entry.info.size;
                    files.erase(it->second);
                    numbers.erase(it);
                }
                return reader.complete();
            case Type::Ready:
                whole = reader.u8() != 0;
                if (!reader.complete()) return false;
                wait = kFirstRetry;
                dirty.merge(std::exchange(touched, {}));
                if (!std::exchange(listed, true)) compare_all();
                else plan();
                return true;
            case Type::Data: return on_data(reader.rest());
            case Type::End: return reader.complete() && on_end();
            case Type::Stop:
                if (!reader.complete() || asked.empty()) return false;
                file.close();
                drop_part(asked.front().part);
                give_up();
                return true;
            default: return false;
        }
    }

    // What to copy

    void compare_all() {
        for (const auto& [key, shared] : files) dirty.insert(key);
        for (const auto& [key, entry] : record.files()) dirty.insert(key);
        failed.clear();
        no_room = false;
        plan();
    }

    struct Planned {
        Plan plan;
        std::vector<std::string> kept;  // Could not be moved to the Recycle Bin
        uint64_t space = UINT64_MAX;
        bool there = true;
    };

    void plan() {
        if (planning || !listed) return;
        if (dirty.empty()) return progress();
        planning = true;
        std::vector<Compare> names;
        for (const std::string& key : std::exchange(dirty, {})) {
            // Those on their way are compared again if they change meanwhile.
            if (std::ranges::contains(asked, key, &Asked::key) && files.contains(key)) {
                const auto on_its_way = std::ranges::find(asked, key, &Asked::key);
                if (on_its_way->entry == files[key].entry) continue;
            }
            Compare one{key, {}, {}};
            if (const auto it = files.find(key); it != files.end()) one.shared = it->second.entry;
            if (const auto it = record.files().find(key); it != record.files().end()) one.recorded = it->second;
            if (one.shared || one.recorded) names.push_back(std::move(one));
        }
        in_background(loop, [root = root, names = std::move(names), whole = whole, recycle = recycle] {
            Planned result;
            std::error_code error;
            fs::create_directories(root, error);
            result.there = fs::is_directory(root, error);
            if (!result.there) return result;
            result.plan = make_plan(root, names, whole);
            if (!result.plan.removed.empty()) {
                std::vector<fs::path> paths;
                for (const auto& one : result.plan.removed) paths.push_back(one.path);
                recycle(paths);
                for (const auto& one : result.plan.removed) {
                    if (file_info(one.path)) {
                        result.kept.push_back(one.key);
                        continue;
                    }
                    result.plan.forget.push_back(one.key);
                    remove_empty_parents(root, one.path);
                }
            }
            if (const fs::space_info space = fs::space(root, error); !error) result.space = space.available;
            return result;
        }, [weak = weak_from_this(), of = std::weak_ptr(link)](Planned planned) {
            const auto self = weak.lock();
            if (!self || self->closed) return;
            self->planning = false;
            for (const std::string& key : planned.plan.forget) self->record.remove(key);
            const auto link = of.lock();
            if (!link || link != self->link) return self->plan();  // Connected anew meanwhile.
            self->planned(std::move(planned));
        });
    }

    void planned(Planned result) {
        if (!result.there) return fail("The folder cannot be opened");
        for (const std::string& key : result.plan.same)
            if (const auto it = files.find(key); it != files.end() && !dirty.contains(key)) record.set(key, it->second.entry);
        for (const std::string& key : result.plan.forget) failed.erase(key);
        for (std::string& key : result.kept) failed.insert(std::move(key));
        for (std::string& key : result.plan.fetch)
            fetch.insert(std::move(key));
        fetch_size = 0;
        for (const std::string& key : fetch)
            if (const auto it = files.find(key); it != files.end()) fetch_size = saturating_add(fetch_size, it->second.entry.info.size);
        count_left();
        no_room = state.left_size - std::min(state.left_size, sort_parts(result.plan.same)) > result.space;
        if (no_room) fetch.clear(), fetch_size = 0;
        if (!dirty.empty()) return plan();
        ask();
    }

    // Drops partial files that nothing will continue. Returns how much of what is still to come the others have already.
    uint64_t sort_parts(const std::vector<std::string>& same) {
        uint64_t present = 0;
        for (auto it = parts.begin(); it != parts.end();) {
            const auto& [part, entry] = *it++;  // drop_part takes it out.
            if (std::ranges::contains(asked, part, &Asked::part)) continue;
            const std::string key = name_key(entry.name);
            const auto shared = files.find(key);
            const bool old = shared == files.end() ? whole : shared->second.entry != entry || std::ranges::contains(same, key);
            if (old) drop_part(fs::path(part));
            else if (fetch.contains(key)) present = saturating_add(present, std::min(file_info(part).value_or(FileInfo{}).size, entry.info.size));
        }
        return present;
    }

    void drop_part(const fs::path& part) {
        delete_part(part);
        parts.erase(part);
    }

    void count_left() {
        state.left = fetch.size() + asked.size();
        state.left_size = fetch_size;
        for (const Asked& one : asked) state.left_size = saturating_add(state.left_size, one.entry.info.size - one.offset);
    }

    void ask() {
        while (!fetch.empty() && asked.size() < kAhead) {
            const std::string key = std::move(fetch.extract(fetch.begin()).value());
            const auto it = files.find(key);
            if (it == files.end() || !link || !link->stream) continue;
            const Entry& entry = it->second.entry;
            fetch_size -= std::min(fetch_size, entry.info.size);
            Asked one{key, entry, part_path(root, entry), 0};
            if (parts.contains(one.part)) one.offset = std::min(file_info(one.part).value_or(FileInfo{}).size, entry.info.size);
            const Writer message = Writer(Type::Get).u64(it->second.number).u64(one.offset);
            asked.push_back(std::move(one));
            hyperdht_stream_write(link->stream, message.data().data(), message.data().size());
        }
        progress();
    }

    void progress() {
        state.files = files.size();
        count_left();
        state.failed = failed.size();
        if (asked.empty()) busy = 0, speed = {};
        state.speed = speed.now;
        awake.set(busy >= kStayAwake);
        if (state.left > 0 || planning) {
            const bool first = state.status != Status::Copying;
            state.status = Status::Copying;
            return show(!first);
        }
        record.flush();
        if (no_room) return fail("Not enough disk space");
        state.status = Status::Ready;
        state.problem.clear();
        show();
    }

    // The file at the front

    bool open_front() {
        if (file) return true;
        Asked& one = asked.front();
        std::error_code error;
        fs::create_directories(hidden(), error);
        file = File::open_write(one.part, true);  // save() has it open too.
        if (!file || !file.truncate(one.offset)) {
            file.close();
            return false;
        }
        parts[one.part] = one.entry;
        saved = one.offset;
        return true;
    }

    void save(const Asked& one) {
        saved = one.offset;
        saving = true;
        in_background(loop, [part = one.part, entry = one.entry, size = one.offset] {
            save_part(part, entry, size);
            return part;
        }, [weak = weak_from_this()](const fs::path& part) {
            const auto self = weak.lock();
            if (!self) return;
            self->saving = false;
            if (!self->parts.contains(part)) delete_part_note(part);  // It was finished meanwhile.
        });
    }

    bool on_data(std::span<const uint8_t> bytes) {
        if (asked.empty()) return false;
        Asked& one = asked.front();
        if (bytes.empty() || bytes.size() > one.entry.info.size - one.offset) return false;
        // At the offset before these bytes. When it fails, the rest still arrives.
        if (!broken && (!open_front() || !file.write(bytes.data(), bytes.size()))) broken = true;
        one.offset += bytes.size();
        if (file && !broken && !saving && one.offset - saved >= kSaveEvery) save(one);
        busy += bytes.size();
        if (busy >= kStayAwake) awake.set(true);
        state.left_size -= std::min<uint64_t>(state.left_size, bytes.size());
        speed.add(bytes.size(), uv_now(loop));
        state.speed = speed.now;
        show(true);
        return true;
    }
    bool broken = false;  // The front file cannot be written here.

    bool on_end() {
        if (asked.empty()) return false;
        const Asked one = asked.front();
        if (one.offset != one.entry.info.size) return false;
        bool stored = !broken && open_front();
        if (stored) {
            mark_from_internet(one.part);
            stored = file.set_modified(one.entry.info.modified) && file.info() == one.entry.info;
            broken = !stored;
        }
        file.close();
        // A copy of an older version may have arrived while the list changed: it is fetched again then.
        stored = stored && put_in_place(one.part, root, one.entry, record.find(one.key));
        if (!stored) {
            if (broken) drop_part(one.part);
            give_up();
            return true;
        }
        parts.erase(one.part);
        if (one.entry.info.size >= kSaveEvery) delete_part_note(one.part);
        busy += kFileCost;
        failed.erase(one.key);
        record.set(one.key, one.entry);
        asked.pop_front();
        ask();
        return true;
    }

    void give_up() {
        broken = false;
        const auto it = files.find(asked.front().key);
        if (it != files.end() && it->second.entry == asked.front().entry) failed.insert(it->first);
        asked.pop_front();
        ask();
    }
};

}  // namespace

Folders::Folders(uv_loop_t* loop, hyperdht_t* dht, OnState on_state, Recycle recycle)
    : loop_(loop), dht_(dht), on_state_(std::move(on_state)), recycle_(std::move(recycle)) {}

Folders::~Folders() {
    *alive_ = false;
    for (const auto& [id, folder] : running_) folder->close([] {});
}

void Folders::set(std::vector<FolderSpec> wanted) {
    wanted_ = std::move(wanted);
    for (auto it = running_.begin(); it != running_.end();) {
        const FolderSpec& now = it->second->spec;
        if (std::ranges::any_of(wanted_, [&](const FolderSpec& one) { return one.code == now.code && one.path == now.path && one.mine == now.mine; })) {
            ++it;
            continue;
        }
        const Key id = it->first;
        ++(*closing_)[id];
        it->second->close([this, id, alive = alive_, closing = closing_, held = it->second] {
            if (--(*closing)[id] == 0) closing->erase(id);
            if (*alive) start_missing();
        });
        it = running_.erase(it);
    }
    start_missing();
}

void Folders::start_missing() {
    for (const FolderSpec& spec : wanted_) {
        const Key& id = spec.code.key;
        if (running_.contains(id) || closing_->contains(id)) continue;
        std::shared_ptr<Folder> folder;
        if (spec.mine) folder = std::make_shared<Mine>(loop_, dht_, spec, on_state_);
        else folder = std::make_shared<Copy>(loop_, dht_, spec, on_state_, recycle_);
        running_[id] = folder;
        folder->show();
        folder->start();
    }
}

void Folders::sync(const Key& id) {
    if (const auto it = running_.find(id); it != running_.end()) it->second->sync();
}

void Folders::network_changed() {
    for (const auto& [id, folder] : running_) folder->network_changed();
}

}  // namespace beam
