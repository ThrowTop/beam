#pragma once
// The disk side of shared folders: what is in a folder, and what a reader's copy still needs.
// Nothing here knows about the network, so tests can call all of it.

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "files.h"

namespace beam {

constexpr size_t kMaxFolderFiles = 500'000;

struct Entry {
    std::string name;  // UTF-8, '/' separated, relative to the shared folder
    FileInfo info;
    bool operator==(const Entry&) const = default;
};

// Names that Windows takes for the same file have the same key.
std::string name_key(std::string_view name);

struct Listing {
    std::vector<Entry> files;
    bool whole = true;  // False when a part could not be read: then nothing may count as deleted.
};
// Everything below `below`, a name inside the root, or all of it. Leaves out links, whose target can be outside,
// system files, and names other PCs would refuse.
Listing list_folder(const std::filesystem::path& root, const std::string& below = {});

// What stands at a name now.
struct Look {
    enum class Kind { Nothing, File, Folder, Skipped, Unreadable } kind = Kind::Nothing;
    FileInfo info;
};
Look look_at(const std::filesystem::path& root, const std::string& name);

// Opens a file of a shared folder, or nothing when it is really somewhere else, through a link on the way.
File open_inside(const std::filesystem::path& root, const std::string& name);

// What a reader's copy looked like when beam wrote it. A file that differs from it was changed by its owner.
class Record {
public:
    static Record load(const std::filesystem::path& root);
    std::optional<FileInfo> find(const std::string& key) const;
    const std::map<std::string, Entry>& files() const { return files_; }
    void set(const std::string& key, Entry entry);
    void remove(const std::string& key);
    void flush();  // Appends what changed.

private:
    std::filesystem::path path_;
    std::map<std::string, Entry> files_;
    std::string pending_;
};

// One name to compare: how the shared folder has it, and how the record does.
struct Compare {
    std::string key;
    std::optional<Entry> shared, recorded;
};
struct Plan {
    std::vector<std::string> same, fetch, forget;  // Keys
    struct Removed { std::string key; std::filesystem::path path; };
    std::vector<Removed> removed;  // Not in the shared folder any more, and unchanged here
};
Plan make_plan(const std::filesystem::path& root, const std::vector<Compare>& names, bool whole);

// Puts a finished download in its place. A file its owner changed is first moved to "name (my copy).txt".
bool put_in_place(const std::filesystem::path& part, const std::filesystem::path& root, const Entry& entry,
                  const std::optional<FileInfo>& recorded);

// Downloads on their way, in the copy's hidden folder. After a power cut such a file can have its full length but not its
// contents, so a note beside it says how much of it the drive really has: only that much counts after a restart.
std::filesystem::path part_path(const std::filesystem::path& root, const Entry& entry);
bool save_part(const std::filesystem::path& part, const Entry& entry, uint64_t size);  // Can take seconds.
std::map<std::filesystem::path, Entry> load_parts(const std::filesystem::path& root);  // Deletes those without a note.
void delete_part(const std::filesystem::path& part);
void delete_part_note(const std::filesystem::path& part);
std::optional<uint64_t> safe_size(const std::filesystem::path& part);  // What its note says, if there is one
constexpr uint64_t kSaveEvery = 64 << 20;  // How much of a file a power cut or a restart can cost.

// Whether a file there keeps the time it is given. A USB stick rounds it, and every file would look changed.
bool keeps_exact_times(const std::filesystem::path& folder);
void mark_from_internet(const std::filesystem::path& path);  // Windows then warns before it runs a program.
void remove_empty_parents(const std::filesystem::path& root, const std::filesystem::path& file);
// To the Recycle Bin. Loads Explorer's libraries, so the app does it in another process.
bool recycle(const std::vector<std::filesystem::path>& paths);

}  // namespace beam
