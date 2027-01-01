#include "files.h"

#include <windows.h>

#include <sodium.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace beam {

namespace fs = std::filesystem;

std::string to_utf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size_t(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring to_wide(std::string_view text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), nullptr, 0);
    std::wstring result(size_t(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), result.data(), size);
    return result;
}

std::string last_error_text(unsigned long code) {
    wchar_t* text = nullptr;
    const DWORD size = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::wstring_view view(text ? text : L"", size);
    while (!view.empty() && view.back() <= L' ') view.remove_suffix(1);
    std::string result = view.empty() ? "Windows error " + std::to_string(code) : to_utf8(view);
    LocalFree(text);
    return result;
}

std::string time_text(double seconds) {
    const auto up = [](double value) { return std::to_string(std::max<long long>(1, (long long)(std::ceil(value)))); };
    if (seconds < 60) return up(seconds) + " s left";
    if (seconds < 3600) return up(seconds / 60) + " min left";
    if (seconds < 360000) return up(seconds / 3600) + " h left";
    return "days left";
}

std::string size_text(double bytes) {
    const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    int unit = 0;
    while (bytes >= 1000 && unit < 4) bytes /= 1000, ++unit;
    char text[32];
    std::snprintf(text, sizeof text, unit ? "%.1f %s" : "%.0f %s", bytes, units[unit]);
    return text;
}

fs::path long_path(const fs::path& path) {
    std::error_code error;
    const fs::path absolute = fs::absolute(path, error).lexically_normal();
    const std::wstring& text = absolute.native();
    if (error || text.starts_with(L"\\\\?\\")) return absolute;
    if (text.starts_with(L"\\\\")) return L"\\\\?\\UNC\\" + text.substr(2);
    return L"\\\\?\\" + text;
}

namespace {

bool is_device_name(std::wstring_view part) {
    std::wstring stem(part.substr(0, part.find(L'.')));
    while (!stem.empty() && stem.back() == L' ') stem.pop_back();
    for (wchar_t& c : stem) c = c >= L'a' && c <= L'z' ? wchar_t(c - 32) : c;
    for (const wchar_t* name : {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"})
        if (stem == name) return true;
    if (stem.size() != 4 || !(stem.starts_with(L"COM") || stem.starts_with(L"LPT"))) return false;
    const wchar_t digit = stem[3];
    return (digit >= L'0' && digit <= L'9') || digit == L'\u00b9' || digit == L'\u00b2' || digit == L'\u00b3';
}

bool is_safe_part(std::wstring_view part) {
    if (part.empty() || part.size() > 255) return false;
    // Covers "." and ".." too; Windows drops trailing dots and spaces.
    if (part.back() == L'.' || part.back() == L' ') return false;
    for (const wchar_t c : part)
        if (c < 32 || std::wstring_view(L"<>:\"/\\|?*").contains(c)) return false;
    return !is_device_name(part);
}

// The standard library counts from 1601 in 100 ns too.
uint64_t filetime(fs::file_time_type time) { return uint64_t(time.time_since_epoch().count()); }

}  // namespace

std::optional<fs::path> safe_relative_path(std::string_view utf8) {
    const std::wstring text = to_wide(utf8);
    if (text.empty() || text.size() > 4096) return std::nullopt;
    fs::path result;
    std::wstring_view rest = text;
    for (;;) {
        const size_t slash = rest.find(L'/');
        const std::wstring_view part = rest.substr(0, slash);
        if (!is_safe_part(part)) return std::nullopt;
        // Ours: partial files live there.
        if (result.empty() && CompareStringOrdinal(part.data(), int(part.size()), L".beam", 5, TRUE) == CSTR_EQUAL)
            return std::nullopt;
        result /= part;
        if (slash == std::wstring_view::npos) return result;
        rest.remove_prefix(slash + 1);
    }
}

std::vector<SourceFile> collect(const std::vector<fs::path>& items, std::vector<std::string>& errors) {
    std::vector<SourceFile> files;
    for (const fs::path& item : items) {
        const fs::path root = long_path(item);
        std::error_code error;
        const fs::file_status status = fs::status(root, error);
        const std::string name = to_utf8((root.has_filename() ? root : root.parent_path()).filename().native());
        if (error || !fs::exists(status)) {
            errors.push_back(to_utf8(item.native()) + ": not found");
        } else if (name.empty()) {
            errors.push_back(to_utf8(item.native()) + ": a whole drive cannot be sent");
        } else if (fs::is_regular_file(status)) {
            files.push_back({root, name, fs::file_size(root, error), filetime(fs::last_write_time(root, error))});
        } else if (fs::is_directory(status)) {
            const fs::path base = root.has_filename() ? root : root.parent_path();
            fs::recursive_directory_iterator it(base, error), end;
            while (!error && it != end) {
                std::error_code entry_error;
                const DWORD attributes = GetFileAttributesW(it->path().c_str());
                if (attributes == INVALID_FILE_ATTRIBUTES) {
                    errors.push_back(to_utf8(it->path().native()) + ": " + last_error_text(GetLastError()));
                } else if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) && it->is_directory(entry_error)) {
                    it.disable_recursion_pending();  // A junction can point back at its parent.
                } else if (it->is_regular_file(entry_error)) {
                    std::string relative = name + "/" + to_utf8(it->path().native().substr(base.native().size() + 1));
                    std::ranges::replace(relative, '\\', '/');
                    files.push_back({it->path(), std::move(relative), it->file_size(entry_error), filetime(it->last_write_time(entry_error))});
                }
                it.increment(error);
            }
            if (error) errors.push_back(to_utf8(item.native()) + ": " + last_error_text(DWORD(error.value())));
        } else {
            errors.push_back(to_utf8(item.native()) + ": not a file or folder");
        }
    }
    return files;
}

std::optional<FileInfo> file_info(const fs::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return std::nullopt;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return std::nullopt;
    return FileInfo{uint64_t(data.nFileSizeHigh) << 32 | data.nFileSizeLow,
                    uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32 | data.ftLastWriteTime.dwLowDateTime};
}

File::File(File&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}

File& File::operator=(File&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
}

File File::open_read(const fs::path& path) {
    File file;
    const HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle != INVALID_HANDLE_VALUE) file.handle_ = handle;
    return file;
}

File File::open_write(const fs::path& path, bool shared) {
    File file;
    const HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | (shared ? FILE_SHARE_WRITE | FILE_SHARE_DELETE : 0), nullptr, OPEN_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE) file.handle_ = handle;
    return file;
}

std::optional<FileInfo> File::info() const {
    BY_HANDLE_FILE_INFORMATION data;
    if (!GetFileInformationByHandle(handle_, &data)) return std::nullopt;
    return FileInfo{uint64_t(data.nFileSizeHigh) << 32 | data.nFileSizeLow,
                    uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32 | data.ftLastWriteTime.dwLowDateTime};
}

std::optional<FileStamp> File::stamp() const {
    BY_HANDLE_FILE_INFORMATION data;
    FILE_BASIC_INFO times;
    const std::optional<FileInfo> now = info();
    if (!now || !GetFileInformationByHandle(handle_, &data) || !GetFileInformationByHandleEx(handle_, FileBasicInfo, &times, sizeof times) ||
        times.ChangeTime.QuadPart == 0) return std::nullopt;
    return FileStamp{*now, uint64_t(data.nFileIndexHigh) << 32 | data.nFileIndexLow, times.ChangeTime.QuadPart};
}

bool File::seek(uint64_t offset) {
    LARGE_INTEGER position;
    position.QuadPart = LONGLONG(offset);
    return SetFilePointerEx(handle_, position, nullptr, FILE_BEGIN);
}

bool File::truncate(uint64_t size) { return seek(size) && SetEndOfFile(handle_); }

long long File::read(void* data, size_t size) {
    DWORD count = 0;
    return ReadFile(handle_, data, DWORD(size), &count, nullptr) ? (long long)count : -1;
}

bool File::write(const void* data, size_t size) {
    DWORD count = 0;
    return WriteFile(handle_, data, DWORD(size), &count, nullptr) && count == size;
}

bool File::set_modified(uint64_t filetime) {
    const FILETIME time{DWORD(filetime), DWORD(filetime >> 32)};
    return SetFileTime(handle_, nullptr, nullptr, &time);
}

bool File::lock() {
    OVERLAPPED far_away{};  // Behind the end of any file, so that it stops nothing but the next lock.
    far_away.OffsetHigh = 0x7fff'ffff;
    return LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &far_away) || GetLastError() != ERROR_LOCK_VIOLATION;
}

bool File::flush() { return FlushFileBuffers(handle_); }

void File::close() {
    if (handle_) CloseHandle(std::exchange(handle_, nullptr));
}

Hash Hasher::hash() const {
    crypto_generichash_state state = state_;  // Finishing ends it.
    Hash hash;
    crypto_generichash_final(&state, hash.data(), hash.size());
    return hash;
}

std::optional<Hasher> hash_prefix(File file, uint64_t size, Hasher from, std::stop_token stop) {
    if (!file || !file.seek(from.size())) return std::nullopt;
    std::vector<uint8_t> buffer(1 << 20);
    while (from.size() < size) {
        const long long count = file.read(buffer.data(), size_t(std::min<uint64_t>(size - from.size(), buffer.size())));
        if (count <= 0 || stop.stop_requested()) return std::nullopt;
        from.add(buffer.data(), size_t(count));
    }
    return from;
}

fs::path copy_name(const fs::path& path, int number) {
    if (number < 2) return path;
    return path.parent_path() / (path.stem().native() + L" (" + std::to_wstring(number) + L")" + path.extension().native());
}

fs::path move_into_place(const fs::path& from, const fs::path& to) {
    std::error_code error;
    fs::create_directories(to.parent_path(), error);
    for (int copy = 1; copy < 10000; ++copy) {
        const fs::path target = copy_name(to, copy);
        if (MoveFileExW(from.c_str(), target.c_str(), 0)) return target;
        const DWORD code = GetLastError();
        // Moving onto an existing folder reports access denied.
        const bool taken = GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES;
        if (code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS && !taken) {
            SetLastError(code);
            return {};
        }
    }
    return {};
}

std::optional<std::string> read_all(const std::filesystem::path& path) {
    File file = File::open_read(path);
    if (!file) return std::nullopt;
    std::string text;
    char buffer[4096];
    for (;;) {
        const long long count = file.read(buffer, sizeof buffer);
        if (count < 0) return std::nullopt;
        if (count == 0) return text;
        text.append(buffer, size_t(count));
    }
}

bool write_all(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::path temporary = path;
    temporary += L".new";
    {
        File file = File::open_write(temporary);
        if (!file || !file.truncate(0) || !file.write(text.data(), text.size()) || !file.flush()) return false;
    }
    return MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

}  // namespace beam
