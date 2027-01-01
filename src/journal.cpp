#include "journal.h"

#include <windows.h>

#include <cstdio>

namespace beam {

namespace {

constexpr size_t kTooLong = 64 * 1024;

std::filesystem::path journal_path(const std::filesystem::path& home) { return home / L"log.txt"; }

// The end of it, from the start of a line on
std::string_view tail(std::string_view text, size_t size) {
    if (text.size() <= size) return text;
    text.remove_prefix(text.size() - size);
    const size_t line = text.find('\n');
    return line == std::string_view::npos ? std::string_view() : text.substr(line + 1);
}

}  // namespace

Journal::Journal(const std::filesystem::path& home, std::function<std::string(const Key&)> name_of)
    : path_(journal_path(home)), name_of_(std::move(name_of)) {}

void Journal::add(const Event& event) {
    if (!event.incoming && event.total_files == 0) return;  // It only connects, to pair or to measure.
    using Kind = Event::Kind;
    std::string text;
    switch (event.kind) {
        case Kind::Connecting: {
            if (event.text.empty()) return;
            std::string& last = problems_[event.transfer];
            if (last == event.text) return;  // It tries again every few seconds.
            last = event.text;
            text = "no connection: " + event.text;
            break;
        }
        case Kind::Connected:
        case Kind::SendFinished: problems_.erase(event.transfer); return;
        case Kind::SendFailed:
            problems_.erase(event.transfer);
            text = "gave up: " + event.text;
            break;
        case Kind::FileLost: text = "the connection was lost while receiving"; break;
        case Kind::Summary: text = (event.incoming ? "received, " : "sent, ") + event.text; break;
        default: return;
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    char time[32];
    std::snprintf(time, sizeof time, "%04d-%02d-%02d %02d:%02d:%02d  ", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    if (const auto info = file_info(path_); info && info->size > kTooLong)
        write_all(path_, tail(read_all(path_).value_or(""), kTooLong / 2));
    // The app and a command can write at the same time: one call each, always at the end.
    const HANDLE file = CreateFileW(path_.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    const std::string line = time + name_of_(event.peer) + ": " + text + "\n";
    DWORD written;
    WriteFile(file, line.data(), DWORD(line.size()), &written, nullptr);
    CloseHandle(file);
}

std::string last_lines(const std::filesystem::path& home, size_t count) {
    const std::string text = read_all(journal_path(home)).value_or("");
    size_t from = text.size();
    for (size_t lines = 0; from > 0; --from)
        if (text[from - 1] == '\n' && lines++ == count) break;
    return text.substr(from);
}

}  // namespace beam
