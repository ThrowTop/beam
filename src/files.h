#pragma once
// File access for transfers: paths from the other PC, partial files and prefix hashes.

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace beam {

using Hash = std::array<uint8_t, 32>;

std::string to_utf8(std::wstring_view text);
std::wstring to_wide(std::string_view text);  // Empty when the text is not valid UTF-8.
std::string last_error_text(unsigned long code);
std::string size_text(double bytes);  // "12.3 MB"
std::string time_text(double seconds);  // "45 s left"

// The absolute path with the \\?\ prefix, so its length is not limited to 260 characters.
std::filesystem::path long_path(const std::filesystem::path& path);

// A relative path the other PC sent ("photos/a.jpg"), or nothing when it could leave the receive
// folder or name something Windows treats specially.
std::optional<std::filesystem::path> safe_relative_path(std::string_view utf8);

struct SourceFile {
    std::filesystem::path path;
    std::string name;  // UTF-8, '/' separated, starting at the dropped item's own name.
    uint64_t size = 0;
    uint64_t modified = 0;  // FILETIME
};

// Expands files and folders. Links and empty folders are left out.
std::vector<SourceFile> collect(const std::vector<std::filesystem::path>& items, std::vector<std::string>& errors);

struct FileInfo {
    uint64_t size = 0;
    uint64_t modified = 0;  // FILETIME
    bool operator==(const FileInfo&) const = default;
};

std::optional<FileInfo> file_info(const std::filesystem::path& path);

class File {
public:
    File() = default;
    File(File&& other) noexcept;
    File& operator=(File&& other) noexcept;
    ~File() { close(); }

    static File open_read(const std::filesystem::path& path);
    // Opens or creates, keeping the contents. Only one writer at a time, unless it is `shared`.
    static File open_write(const std::filesystem::path& path, bool shared = false);

    explicit operator bool() const { return handle_ != nullptr; }
    void* handle() const { return handle_; }
    std::optional<FileInfo> info() const;
    bool seek(uint64_t offset);
    bool truncate(uint64_t size);  // Also moves to the end.
    long long read(void* data, size_t size);  // -1 on failure.
    bool write(const void* data, size_t size);
    bool set_modified(uint64_t filetime);
    bool flush();  // Waits until the drive has it, so that not even a power cut takes it away.
    void close();

private:
    void* handle_ = nullptr;
};

std::optional<std::string> read_all(const std::filesystem::path& path);
// Through a temporary file, so a crash never leaves half a file.
bool write_all(const std::filesystem::path& path, std::string_view text);

// BLAKE2b-256 of the first `size` bytes; nothing when they cannot all be read, or when it was stopped.
std::optional<Hash> hash_prefix(File file, uint64_t size, std::stop_token stop = {});

// The names a file gets when its own is taken: "a.txt", "a (2).txt", "a (3).txt"
std::filesystem::path copy_name(const std::filesystem::path& path, int number);
// Moves a finished file into place without overwriting: "a.txt" becomes "a (2).txt" when taken.
// Returns where it went, or an empty path.
std::filesystem::path move_into_place(const std::filesystem::path& from, const std::filesystem::path& to);

}  // namespace beam
