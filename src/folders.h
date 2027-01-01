#pragma once
// Shared folders: one PC owns a folder, others keep a read-only copy of it.
//
// Every shared folder has a key and an entrance of its own, apart from the one paired PCs use. Its code holds the key and
// a secret; a PC without the secret is turned away in the handshake, before it can send a message. The owner's side
// understands one request, "send me number n of your list", so it never handles a name or data from a reader.

#include <uv.h>

#include <hyperdht/hyperdht.h>

#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "config.h"

namespace beam {

struct FolderSpec {
    bool mine = false;
    FolderCode code;
    Key seed{};  // Mine: of the folder's key
    std::filesystem::path path;
};

struct FolderState {
    enum class Status {
        Starting,
        Waiting,   // Reading: the owner is not reachable now.
        Copying,
        Ready,
        Problem,
    } status = Status::Starting;
    Key id{};
    std::string problem{};
    uint64_t files = 0, size = 0;      // The shared folder
    uint64_t left = 0, left_size = 0;  // Reading: still to come
    uint64_t failed = 0;               // Reading: files that could not be copied
    int readers = 0;                   // Mine: connected now
    double speed = 0;                  // Reading: bytes a second; 0 when not known yet
    uint64_t seconds_left = 0;         // Reading: 0 when not known yet
    struct Sending {
        std::string name;
        uint64_t done = 0, size = 0;  // Of this file; the other PC confirmed `done`
        uint64_t place = 0;           // In the order of the names, which readers follow; 0: too many files to count
        double speed = 0;
        uint64_t seconds_left = 0;    // For this file and all after it, as if the reader had none of them; 0: not known
        bool operator==(const Sending&) const = default;
    };
    std::vector<Sending> sending{};  // Mine: one for each reader that is getting a file now. What it has already, only the reader knows.
    bool operator==(const FolderState&) const = default;
};

// Lives on the network thread.
class Folders {
public:
    using OnState = std::function<void(const FolderState&)>;
    using Recycle = std::function<bool(const std::vector<std::filesystem::path>&)>;  // On a worker thread

    Folders(uv_loop_t* loop, hyperdht_t* dht, OnState on_state, Recycle recycle);
    ~Folders();  // Everything still running ends by itself while the loop runs on.

    void set(std::vector<FolderSpec> wanted);  // Starts, stops and keeps folders to match.
    void sync(const Key& id);                  // Compares everything again, or connects at once.
    void network_changed();

    struct Folder;

private:
    void start_missing();

    uv_loop_t* loop_;
    hyperdht_t* dht_;
    OnState on_state_;
    Recycle recycle_;
    std::vector<FolderSpec> wanted_;
    std::map<Key, std::shared_ptr<Folder>> running_;
    // A folder switched off and on again starts once its old entrance is closed.
    std::shared_ptr<std::map<Key, int>> closing_ = std::make_shared<std::map<Key, int>>();
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace beam
