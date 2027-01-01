#include "folder_files.h"

#include <windows.h>

#include <sodium.h>

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <charconv>

#include "config.h"

namespace beam {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

fs::path record_path(const fs::path& root) { return root / L".beam" / L"copy.txt"; }

fs::path inside(const fs::path& root, const std::string& name) {
    const auto relative = safe_relative_path(name);
    return relative ? root / *relative : fs::path{};
}

FileInfo info_of(const WIN32_FIND_DATAW& data) {
    return {uint64_t(data.nFileSizeHigh) << 32 | data.nFileSizeLow,
            uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32 | data.ftLastWriteTime.dwLowDateTime};
}

// Files kept in a cloud are reparse points too, but they are the folder's own; links and junctions point elsewhere.
bool leaves_out(const WIN32_FIND_DATAW& data) {
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(data.dwReserved0)) return true;
    return !(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (data.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM);
}

std::wstring final_path(HANDLE handle) {
    std::wstring path(32768, L'\0');
    const DWORD size = GetFinalPathNameByHandleW(handle, path.data(), DWORD(path.size()), FILE_NAME_NORMALIZED);
    path.resize(size < path.size() ? size : 0);
    return path;
}

std::string line(const FileInfo& info, const std::string& name) {
    return std::to_string(info.size) + " " + std::to_string(info.modified) + " " + name + "\n";
}

// Takes a number and the space after it off the front.
std::optional<uint64_t> take_number(std::string_view& text) {
    uint64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    const size_t used = size_t(result.ptr - text.data());
    if (result.ec != std::errc{} || used == text.size() || text[used] != ' ') return std::nullopt;
    text.remove_prefix(used + 1);
    return value;
}

// What line() wrote, without the line end.
std::optional<Entry> read_line(std::string_view text) {
    const auto size = take_number(text);
    const auto modified = size ? take_number(text) : std::nullopt;
    if (!modified || !safe_relative_path(text)) return std::nullopt;
    return Entry{std::string(text), {*size, *modified}};
}

fs::path note_path(const fs::path& part) { return fs::path(part).replace_extension(L".safe"); }

}  // namespace

std::string name_key(std::string_view name) {
    const std::wstring wide = to_wide(name);
    if (wide.empty()) return {};
    std::wstring upper(wide.size(), L'\0');
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, wide.data(), int(wide.size()), upper.data(), int(upper.size()), nullptr, nullptr, 0);
    return to_utf8(upper);
}

Listing list_folder(const fs::path& root, const std::string& below) {
    Listing result;
    std::vector<std::string> folders = {below};
    while (!folders.empty()) {
        const std::string folder = std::move(folders.back());
        folders.pop_back();
        const fs::path path = folder.empty() ? root : inside(root, folder);
        WIN32_FIND_DATAW data;
        const HANDLE search = FindFirstFileExW((path / L"*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (search == INVALID_HANDLE_VALUE) {
            const DWORD code = GetLastError();  // A folder below that is gone by now is simply gone.
            if (folder.empty() || (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND)) result.whole = false;
            continue;
        }
        do {
            const std::wstring_view part = data.cFileName;
            if (part == L"." || part == L".." || leaves_out(data)) continue;
            std::string name = (folder.empty() ? "" : folder + "/") + to_utf8(part);
            if (!safe_relative_path(name)) continue;
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) folders.push_back(std::move(name));
            else result.files.push_back({std::move(name), info_of(data)});
        } while (result.files.size() <= kMaxFolderFiles && FindNextFileW(search, &data));
        if (GetLastError() != ERROR_NO_MORE_FILES) result.whole = false;
        FindClose(search);
        if (result.files.size() > kMaxFolderFiles) break;
    }
    return result;
}

Look look_at(const fs::path& root, const std::string& name) {
    const fs::path path = inside(root, name);
    if (path.empty()) return {Look::Kind::Skipped, {}};
    WIN32_FIND_DATAW data;
    const HANDLE search = FindFirstFileExW(path.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
    if (search == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        const bool gone = code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
        // When the whole folder went away, nothing in it was deleted.
        if (gone && GetFileAttributesW(root.c_str()) != INVALID_FILE_ATTRIBUTES) return {};
        return {Look::Kind::Unreadable, {}};
    }
    FindClose(search);
    if (leaves_out(data)) return {Look::Kind::Skipped, {}};
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return {Look::Kind::Folder, {}};
    // The folder's own list can lag behind while a program still has the file open.
    return {Look::Kind::File, file_info(path).value_or(info_of(data))};
}

File open_inside(const fs::path& root, const std::string& name) {
    const fs::path path = inside(root, name);
    if (path.empty()) return {};
    File file = File::open_read(path);
    if (!file) return {};
    const HANDLE folder = CreateFileW(root.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (folder == INVALID_HANDLE_VALUE) return {};
    std::wstring base = final_path(folder);
    CloseHandle(folder);
    const std::wstring real = final_path(file.handle());
    if (base.empty() || real.empty()) return {};
    if (!base.ends_with(L'\\')) base += L'\\';
    return real.starts_with(base) ? std::move(file) : File{};
}

// Lines of "<size> <modified> <name>" or "- <name>"; a later line wins.
Record Record::load(const fs::path& root) {
    Record record;
    record.path_ = record_path(root);
    const std::string text = read_all(record.path_).value_or("");
    size_t lines = 0;
    for (size_t at = 0; at < text.size(); ++lines) {
        const size_t end = text.find('\n', at);
        if (end == std::string::npos) break;  // Cut off by a crash.
        const std::string_view one(text.data() + at, end - at);
        at = end + 1;
        if (one.starts_with("- ")) {
            record.files_.erase(name_key(one.substr(2)));
            continue;
        }
        if (auto entry = read_line(one)) {
            std::string key = name_key(entry->name);
            record.files_[std::move(key)] = std::move(*entry);
        }
    }
    if (lines > 2 * record.files_.size() + 1000) {
        std::string shorter;
        for (const auto& [key, entry] : record.files_) shorter += line(entry.info, entry.name);
        write_all(record.path_, shorter);
    }
    return record;
}

std::optional<FileInfo> Record::find(const std::string& key) const {
    const auto it = files_.find(key);
    return it == files_.end() ? std::nullopt : std::optional(it->second.info);
}

void Record::set(const std::string& key, Entry entry) {
    Entry& known = files_[key];
    if (known == entry) return;
    known = std::move(entry);
    pending_ += line(known.info, known.name);
    if (pending_.size() > 65536) flush();
}

void Record::remove(const std::string& key) {
    const auto it = files_.find(key);
    if (it == files_.end()) return;
    pending_ += "- " + it->second.name + "\n";
    files_.erase(it);
}

void Record::flush() {
    if (pending_.empty()) return;
    std::error_code error;
    if (fs::create_directories(path_.parent_path(), error)) SetFileAttributesW(path_.parent_path().c_str(), FILE_ATTRIBUTE_HIDDEN);
    File file = File::open_write(path_);
    const auto info = file ? file.info() : std::nullopt;
    // Not written: the files are then compared with the shared folder again after a restart.
    if (info && file.seek(info->size)) file.write(pending_.data(), pending_.size());
    pending_.clear();
}

Plan make_plan(const fs::path& root, const std::vector<Compare>& names, bool whole) {
    Plan plan;
    for (const Compare& one : names) {
        const fs::path path = inside(root, one.shared ? one.shared->name : one.recorded ? one.recorded->name : "");
        if (path.empty()) continue;
        const auto here = file_info(path);
        if (one.shared) {
            (here == one.shared->info ? plan.same : plan.fetch).push_back(one.key);
        } else if (whole) {
            if (here && here == one.recorded->info) plan.removed.push_back({one.key, path});
            else plan.forget.push_back(one.key);
        }
    }
    return plan;
}

bool put_in_place(const fs::path& part, const fs::path& root, const Entry& entry, const std::optional<FileInfo>& recorded) {
    const fs::path target = inside(root, entry.name);
    if (target.empty()) return false;
    std::error_code error;
    fs::create_directories(target.parent_path(), error);
    const auto here = file_info(target);
    if (here && here != recorded && here != entry.info) {
        const fs::path aside = target.parent_path() / (target.stem().native() + L" (my copy)" + target.extension().native());
        if (move_into_place(target, aside).empty()) return false;
    }
    return MoveFileExW(part.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
}

fs::path part_path(const fs::path& root, const Entry& entry) {
    Hash id;
    crypto_generichash_state hash;
    crypto_generichash_init(&hash, nullptr, 0, id.size());
    crypto_generichash_update(&hash, reinterpret_cast<const uint8_t*>(&entry.info), sizeof entry.info);
    crypto_generichash_update(&hash, reinterpret_cast<const uint8_t*>(entry.name.data()), entry.name.size());
    crypto_generichash_final(&hash, id.data(), id.size());
    return root / L".beam" / (to_wide(to_code(id).substr(0, 32)) + L".part");
}

bool save_part(const fs::path& part, const Entry& entry, uint64_t size) {
    // A handle of its own, so that writing goes on meanwhile. Not when it is finished and moved away by now.
    if (!file_info(part)) return false;
    File file = File::open_write(part, true);
    return file && file.info().value_or(FileInfo{}).size >= size && file.flush() &&
           write_all(note_path(part), std::to_string(size) + " " + line(entry.info, entry.name));
}

std::map<fs::path, Entry> load_parts(const fs::path& root) {
    std::map<fs::path, Entry> kept;
    std::vector<fs::path> parts, notes;
    std::error_code error;
    for (fs::directory_iterator it(root / L".beam", error), end; !error && it != end; it.increment(error)) {
        if (it->path().extension() == L".part" || it->path().extension() == L".new") parts.push_back(it->path());
        if (it->path().extension() == L".safe") notes.push_back(it->path());
    }
    for (const fs::path& note : notes) {
        const std::string text = read_all(note).value_or("");
        std::string_view rest = text;
        const auto safe = take_number(rest);
        const auto entry = safe && rest.ends_with('\n') ? read_line(rest.substr(0, rest.size() - 1)) : std::nullopt;
        const fs::path part = entry ? part_path(root, *entry) : fs::path{};
        const bool ours = entry && note_path(part) == note && *safe <= entry->info.size && file_info(part).value_or(FileInfo{}).size >= *safe;
        if (File file = ours ? File::open_write(part) : File{}; file && file.truncate(*safe)) kept[part] = *entry;
        else DeleteFileW(note.c_str());
    }
    for (const fs::path& part : parts)
        if (!kept.contains(part)) DeleteFileW(part.c_str());
    return kept;
}

void delete_part(const fs::path& part) {
    DeleteFileW(part.c_str());
    delete_part_note(part);
}

void delete_part_note(const fs::path& part) { DeleteFileW(note_path(part).c_str()); }

std::optional<uint64_t> safe_size(const fs::path& part) {
    const std::string text = read_all(note_path(part)).value_or("");
    std::string_view rest = text;
    return take_number(rest);
}

bool keeps_exact_times(const fs::path& folder) {
    const fs::path path = folder / L"time.part";
    constexpr uint64_t kTime = 133'000'000'012'345'677;
    bool kept = false;
    if (File file = File::open_write(path)) kept = file.set_modified(kTime) && file.info().value_or(FileInfo{}).modified == kTime;
    DeleteFileW(path.c_str());
    return kept;
}

void mark_from_internet(const fs::path& path) {
    File mark = File::open_write(path.native() + L":Zone.Identifier");
    constexpr std::string_view kMark = "[ZoneTransfer]\r\nZoneId=3\r\n";
    if (mark) mark.write(kMark.data(), kMark.size());  // Drives without NTFS cannot keep it.
}

void remove_empty_parents(const fs::path& root, const fs::path& file) {
    for (fs::path folder = file.parent_path(); folder.native().size() > root.native().size(); folder = folder.parent_path())
        if (!RemoveDirectoryW(folder.c_str())) return;  // Something is still in it.
}

bool recycle(const std::vector<fs::path>& paths) {
    if (paths.empty()) return true;
    const HRESULT started = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool done = false;
    {
        ComPtr<IFileOperation> operation;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(operation.GetAddressOf())))) {
            operation->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOFX_RECYCLEONDELETE);
            for (const fs::path& path : paths) {
                const std::wstring& text = path.native();
                ComPtr<IShellItem> item;
                if (SUCCEEDED(SHCreateItemFromParsingName(text.starts_with(L"\\\\?\\UNC\\") ? (L"\\\\" + text.substr(8)).c_str()
                                                          : text.starts_with(L"\\\\?\\")    ? text.c_str() + 4
                                                                                            : text.c_str(),
                                                          nullptr, IID_PPV_ARGS(item.GetAddressOf()))))
                    operation->DeleteItem(item.Get(), nullptr);
            }
            done = SUCCEEDED(operation->PerformOperations());
        }
    }
    if (SUCCEEDED(started)) CoUninitialize();
    return done;
}

}  // namespace beam
