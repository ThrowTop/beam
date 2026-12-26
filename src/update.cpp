#include "update.h"

#include <windows.h>

#include <winhttp.h>

#include <charconv>
#include <functional>
#include <memory>
#include <vector>

#include "files.h"

namespace beam {

namespace fs = std::filesystem;

namespace {

constexpr wchar_t kNewest[] = L"https://github.com/ThrowTop/beam/releases/latest/download/beam.exe";
constexpr uint64_t kMaxSize = 200 << 20;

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

std::string text_of(const std::array<int, 3>& version) {
    return std::to_string(version[0]) + "." + std::to_string(version[1]) + "." + std::to_string(version[2]);
}

std::wstring header(const Internet& request, DWORD which) {
    std::wstring text(4096, L'\0');
    DWORD size = DWORD(text.size() * sizeof(wchar_t));
    if (!WinHttpQueryHeaders(request.get(), which, WINHTTP_HEADER_NAME_BY_INDEX, text.data(), &size, WINHTTP_NO_HEADER_INDEX)) return {};
    text.resize(size / sizeof(wchar_t));
    return text;
}

// With `leads_to`, only asks where the address leads. Otherwise it goes there, but never away from https, and takes the file.
// Returns what went wrong.
std::string get(const std::wstring& address, std::wstring* leads_to, const Sink& sink) {
    const std::string unreachable = "GitHub could not be reached";
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof parts;
    parts.dwHostNameLength = parts.dwUrlPathLength = DWORD(-1);
    if (!WinHttpCrackUrl(address.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) return "The address of the newest version is wrong";
    const Internet internet(WinHttpOpen(L"beam", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0));
    if (!internet) return unreachable;
    WinHttpSetTimeouts(internet.get(), 15000, 15000, 30000, 30000);
    const Internet server(WinHttpConnect(internet.get(), std::wstring(parts.lpszHostName, parts.dwHostNameLength).c_str(), parts.nPort, 0));
    if (!server) return unreachable;
    const Internet request(WinHttpOpenRequest(server.get(), L"GET", parts.lpszUrlPath, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              WINHTTP_FLAG_SECURE));
    DWORD stay = WINHTTP_DISABLE_REDIRECTS;
    if (!request || (leads_to && !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &stay, sizeof stay)) ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(request.get(), nullptr))
        return unreachable;
    const std::string status = to_utf8(header(request, WINHTTP_QUERY_STATUS_CODE));
    if (leads_to) *leads_to = header(request, WINHTTP_QUERY_LOCATION);
    if (status != (leads_to ? "302" : "200")) return "GitHub answered with error " + status;
    if (leads_to) return {};

    // The whole file or nothing: a connection can end early.
    uint64_t left = 0;
    const std::string length = to_utf8(header(request, WINHTTP_QUERY_CONTENT_LENGTH));
    std::string_view rest = length;
    if (!take_number(rest, left) || !rest.empty() || left == 0 || left > kMaxSize) return "The download has no usable size";
    std::vector<char> buffer(65536);
    for (;;) {
        DWORD count = 0;
        if (!WinHttpReadData(request.get(), buffer.data(), DWORD(buffer.size()), &count)) return "The download was interrupted";
        if (count == 0) return left ? "The download was interrupted" : "";
        if (count > left || !sink(buffer.data(), count)) return "The update could not be saved";
        left -= count;
    }
}

fs::path with(const fs::path& program, const std::wstring& ending) { return program.native() + ending; }

bool move(const fs::path& from, const fs::path& to) { return MoveFileExW(from.c_str(), to.c_str(), 0) != 0; }

bool take_place(const fs::path& newer, const fs::path& program) {
    for (int number = 1; number < 10; ++number) {
        const fs::path old = with(program, L".old" + std::to_wstring(number));
        if (!move(program, old)) continue;  // An older one can still run under this name.
        if (move(newer, program)) return true;
        move(old, program);
        return false;
    }
    return false;
}

}  // namespace

std::optional<std::array<int, 3>> version_of(std::string_view text) {
    std::array<int, 3> version{};
    for (size_t i = 0; i < version.size(); ++i) {
        if (i && !text.starts_with('.')) return {};
        if (i) text.remove_prefix(1);
        if (!take_number(text, version[i])) return {};
    }
    return text.empty() ? std::optional(version) : std::nullopt;
}

std::optional<std::array<int, 3>> version_in(std::string_view address) {
    constexpr std::string_view kEnd = "/beam.exe";
    if (!address.ends_with(kEnd)) return {};
    address.remove_suffix(kEnd.size());
    const size_t start = address.rfind("/v");
    return start == std::string_view::npos ? std::nullopt : version_of(address.substr(start + 2));
}

UpdateResult update(const fs::path& program, const std::string& version, const fs::path& test_place) {
    const HANDLE turn = CreateMutexW(nullptr, FALSE, L"Local\\beam-update");
    WaitForSingleObject(turn, INFINITE);
    const std::unique_ptr<void, void (*)(void*)> release_turn(turn, [](void* handle) {
        ReleaseMutex(handle);
        CloseHandle(handle);
    });
    UpdateResult result{version, {}};
    std::wstring address;
    std::error_code error;
    if (test_place.empty()) {
        result.problem = get(kNewest, &address, {});
    } else {
        const fs::directory_iterator first(test_place, error);
        if (first != fs::directory_iterator()) address = first->path().generic_wstring() + L"/beam.exe";
    }
    if (!result.problem.empty()) return result;
    const auto newest = version_in(to_utf8(address)), now = version_of(version);
    if (!newest || !now) {
        result.problem = "The newest version is not known";
        return result;
    }
    if (*newest <= *now) return result;

    const fs::path newer = with(program, L".new");
    DeleteFileW(newer.c_str());
    if (test_place.empty()) {
        File file = File::open_write(newer);
        if (!file) {
            result.problem = "beam may not write to its own folder";
            return result;
        }
        result.problem = get(address, nullptr, [&](const char* data, size_t size) { return file.write(data, size); });
    } else if (!CopyFileW(address.c_str(), newer.c_str(), TRUE)) {
        result.problem = "The update cannot be read";
    }
    if (result.problem.empty() && !take_place(newer, program)) result.problem = "beam could not replace its program";
    if (result.problem.empty()) result.version = text_of(*newest);
    else DeleteFileW(newer.c_str());
    return result;
}

void remove_old_program(const fs::path& program) {
    for (int number = 1; number < 10; ++number) DeleteFileW(with(program, L".old" + std::to_wstring(number)).c_str());
}

}  // namespace beam
