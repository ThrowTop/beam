#include "update.h"

#include <windows.h>

#include <winhttp.h>

#include <sodium.h>

#include <charconv>
#include <functional>
#include <memory>
#include <vector>

namespace beam {

namespace fs = std::filesystem;

namespace {

constexpr wchar_t kReleases[] = L"https://github.com/ThrowTop/beam/releases";
constexpr std::string_view kReleaseKey = "09051ff068438d93326768e9680dc90ce921433071df6fb8adb162fa8d32e3fa";  // Its other half signs releases: tools/sign.cpp.
constexpr std::string_view kStart = "beam-update ";
constexpr uint64_t kMaxZip = 200 << 20;
constexpr std::array kFiles = {L"beam.exe", L"beam-app.exe", L"LICENSES.txt"};

struct Closer {
    void operator()(void* handle) const { WinHttpCloseHandle(handle); }
};
using Internet = std::unique_ptr<void, Closer>;
using Sink = std::function<bool(const char*, size_t)>;

template <class Number>
bool take_number(std::string_view& text, Number& number) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (error != std::errc() || text.empty() || text[0] == '-') return false;
    text.remove_prefix(size_t(end - text.data()));
    return true;
}

bool take_text(std::string_view& text, std::string_view start) {
    if (!text.starts_with(start)) return false;
    text.remove_prefix(start.size());
    return true;
}

std::string text_of(const std::array<int, 3>& version) {
    return std::to_string(version[0]) + "." + std::to_string(version[1]) + "." + std::to_string(version[2]);
}

// Follows redirects, but never away from https. Empty when it worked.
std::string download(const std::wstring& address, const Sink& sink) {
    const std::string unreachable = "GitHub could not be reached";
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof parts;
    parts.dwHostNameLength = parts.dwUrlPathLength = DWORD(-1);
    if (!WinHttpCrackUrl(address.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) return "The address of the releases is wrong";
    const Internet internet(WinHttpOpen(L"beam", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0));
    if (!internet) return unreachable;
    WinHttpSetTimeouts(internet.get(), 15000, 15000, 30000, 30000);
    const Internet server(WinHttpConnect(internet.get(), std::wstring(parts.lpszHostName, parts.dwHostNameLength).c_str(), parts.nPort, 0));
    if (!server) return unreachable;
    const Internet request(WinHttpOpenRequest(server.get(), L"GET", parts.lpszUrlPath, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              WINHTTP_FLAG_SECURE));
    if (!request || !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(request.get(), nullptr))
        return unreachable;
    DWORD status = 0, size = sizeof status;
    WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
    if (status != 200) return "GitHub answered with error " + std::to_string(status);
    std::vector<char> buffer(65536);
    for (;;) {
        DWORD count = 0;
        if (!WinHttpReadData(request.get(), buffer.data(), DWORD(buffer.size()), &count)) return "The download was interrupted";
        if (count == 0) return {};
        if (!sink(buffer.data(), count)) return "The download could not be used";
    }
}

std::string copy_from(const fs::path& path, const Sink& sink) {
    File file = File::open_read(path);
    if (!file) return "No update there";
    std::vector<char> buffer(65536);
    for (;;) {
        const long long count = file.read(buffer.data(), buffer.size());
        if (count < 0) return "The update cannot be read";
        if (count == 0) return {};
        if (!sink(buffer.data(), size_t(count))) return "The update could not be used";
    }
}

// With the tar.exe of Windows, which reads zip files.
bool unpack(const fs::path& zip, const fs::path& folder) {
    std::wstring system(MAX_PATH, L'\0');
    system.resize(GetSystemDirectoryW(system.data(), MAX_PATH));
    const std::wstring program = system + L"\\tar.exe";
    std::wstring line = L"\"" + program + L"\" -xf \"" + zip.native() + L"\" -C \"" + folder.native() + L"\"";
    for (const wchar_t* file : kFiles) line += std::wstring(L" ") + file;
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return false;
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD result = 1;
    GetExitCodeProcess(process.hProcess, &result);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return result == 0;
}

fs::path old_name(const fs::path& folder, const wchar_t* file, int number) { return folder / (std::wstring(file) + L".old" + std::to_wstring(number)); }

// All files or none.
bool put_in(const fs::path& from, const fs::path& folder) {
    struct Moved {
        fs::path now, before;  // before: where the old one is; empty when there was none
    };
    std::vector<Moved> moved;
    const auto move = [](const fs::path& a, const fs::path& b) { return MoveFileExW(a.c_str(), b.c_str(), 0) != 0; };
    const auto undo = [&] {
        for (auto one = moved.rbegin(); one != moved.rend(); ++one) {
            DeleteFileW(one->now.c_str());
            if (!one->before.empty()) move(one->before, one->now);
        }
        return false;
    };
    for (const wchar_t* file : kFiles) {
        Moved one{folder / file, {}};
        std::error_code error;
        if (fs::exists(one.now, error)) {
            for (int number = 1; number < 10 && one.before.empty(); ++number)
                if (const fs::path name = old_name(folder, file, number); move(one.now, name)) one.before = name;
            if (one.before.empty()) return undo();
        }
        moved.push_back(one);
        if (!move(from / file, one.now)) return undo();
    }
    return true;
}

}  // namespace

std::optional<std::array<int, 3>> version_of(std::string_view text) {
    std::array<int, 3> version{};
    for (size_t i = 0; i < version.size(); ++i)
        if ((i && !take_text(text, ".")) || !take_number(text, version[i])) return {};
    return text.empty() ? std::optional(version) : std::nullopt;
}

std::optional<Release> read_release(std::string_view text, const Key& key) {
    const size_t end = text.find('\n');
    if (end == std::string_view::npos) return {};
    std::string_view line = text.substr(0, end), rest = text.substr(end + 1);
    while (rest.ends_with('\n') || rest.ends_with('\r')) rest.remove_suffix(1);
    std::array<uint8_t, crypto_sign_BYTES> signature;
    size_t size = 0;
    if (sodium_init() < 0 || sodium_hex2bin(signature.data(), signature.size(), rest.data(), rest.size(), nullptr, &size, nullptr) != 0 || size != signature.size() ||
        crypto_sign_verify_detached(signature.data(), reinterpret_cast<const uint8_t*>(line.data()), line.size(), key.data()) != 0)
        return {};
    Release release;
    if (!take_text(line, kStart)) return {};
    const size_t space = line.find(' ');
    const auto version = version_of(line.substr(0, space));
    if (!version || space == std::string_view::npos) return {};
    release.version = *version;
    line.remove_prefix(space + 1);
    if (!take_number(line, release.size) || release.size == 0 || release.size > kMaxZip || !take_text(line, " ")) return {};
    const auto hash = from_code(line);
    if (!hash) return {};
    release.hash = *hash;
    return release;
}

UpdateSource update_source(const fs::path& test_place) {
    return {test_place.empty() ? kReleases : test_place.native(), from_code(kReleaseKey).value_or(Key{})};
}

UpdateResult update(const fs::path& folder, const std::string& version, const UpdateSource& source) {
    const HANDLE turn = CreateMutexW(nullptr, FALSE, L"Local\\beam-update");
    WaitForSingleObject(turn, INFINITE);
    const std::unique_ptr<void, void (*)(void*)> release_turn(turn, [](void* handle) {
        ReleaseMutex(handle);
        CloseHandle(handle);
    });
    const bool remote = source.place.starts_with(L"https://");
    const auto get = [&](const std::wstring& where, const std::wstring& file, const Sink& sink) {
        return remote ? download(source.place + where + file, sink) : copy_from(fs::path(source.place) / file, sink);
    };
    UpdateResult result{version, {}};
    std::string text;
    result.problem = get(L"/latest/download/", L"update.txt", [&](const char* data, size_t size) {
        text.append(data, size);
        return text.size() < 1000;
    });
    if (!result.problem.empty()) return result;
    const std::optional<Release> release = read_release(text, source.key);
    const auto now = version_of(version);
    if (!release || !now) {
        result.problem = "The newest release is not signed by beam's maker";
        return result;
    }
    if (release->version <= *now) return result;

    // In beam's own folder: the last step is then only a rename.
    const fs::path work = folder / L"beam-update";
    std::error_code error;
    fs::remove_all(work, error);
    if (!fs::create_directory(work, error)) {
        result.problem = "beam may not write to its own folder";
        return result;
    }
    const std::string newer = text_of(release->version);
    const std::wstring name = L"beam-" + to_wide(newer) + L"-windows-x64.zip";
    File file = File::open_write(work / name);
    uint64_t left = release->size;
    result.problem = get(L"/download/v" + to_wide(newer) + L"/", name, [&](const char* data, size_t size) {
        if (size > left || !file || !file.write(data, size)) return false;
        left -= size;
        return true;
    });
    file.close();
    if (result.problem.empty()) {
        if (left != 0 || hash_prefix(work / name, release->size) != release->hash) result.problem = "The download was damaged";
        else if (!unpack(work / name, work)) result.problem = "The update could not be unpacked";
        else if (!put_in(work, folder)) result.problem = "beam could not replace its programs";
        else result.version = newer;
    }
    fs::remove_all(work, error);
    return result;
}

void remove_old_programs(const fs::path& folder) {
    for (const wchar_t* file : kFiles)
        for (int number = 1; number < 10; ++number) DeleteFileW(old_name(folder, file, number).c_str());
}

}  // namespace beam
