#include "clipboard.h"

#include <windows.h>

#include <mutex>
#include <optional>
#include <string_view>
#include <thread>

#include "clip_image.h"
#include "files.h"

namespace beam {

namespace {

constexpr UINT kPut = WM_APP, kEnd = WM_APP + 1;

size_t hash_of(std::span<const uint8_t> bytes) {
    return std::hash<std::string_view>{}({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
}

// Only one program can have it open at a time.
bool open_clipboard(HWND window) {
    for (int i = 0; i < 20; ++i) {
        if (OpenClipboard(window)) return true;
        Sleep(25);
    }
    return false;
}

std::span<const uint8_t> locked(HANDLE memory) {
    const auto* data = memory ? static_cast<const uint8_t*>(GlobalLock(memory)) : nullptr;
    return data ? std::span(data, GlobalSize(memory)) : std::span<const uint8_t>();
}

// What Windows and password managers agreed on for tools like this one.
bool is_private() {
    if (IsClipboardFormatAvailable(RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing")) ||
        IsClipboardFormatAvailable(RegisterClipboardFormatW(L"Clipboard Viewer Ignore")))
        return true;
    for (const wchar_t* name : {L"CanUploadToCloudClipboard", L"CanIncludeInClipboardHistory"}) {
        const UINT format = RegisterClipboardFormatW(name);
        if (!IsClipboardFormatAvailable(format)) continue;
        const HANDLE memory = GetClipboardData(format);
        const auto value = locked(memory);
        const bool allowed = value.size() >= sizeof(DWORD) && (value[0] | value[1] | value[2] | value[3]) != 0;
        if (value.data()) GlobalUnlock(memory);
        if (!allowed) return true;
    }
    return false;
}

struct Copied {
    bool image = false;
    std::vector<uint8_t> bytes;
};

Copied read_open_clipboard() {
    // Files stay where they are: what comes with them is only their names.
    if (is_private() || IsClipboardFormatAvailable(CF_HDROP)) return {};
    const bool text = IsClipboardFormatAvailable(CF_UNICODETEXT);
    if (!text && !IsClipboardFormatAvailable(CF_DIB)) return {};
    const HANDLE memory = GetClipboardData(text ? CF_UNICODETEXT : CF_DIB);
    const auto data = locked(memory);
    if (!data.data()) return {};
    Copied copied{!text, {}};
    if (text) {
        const std::wstring_view all(reinterpret_cast<const wchar_t*>(data.data()), data.size() / sizeof(wchar_t));
        const std::wstring_view wide = all.substr(0, all.find(L'\0'));
        if (wide.size() <= kMaxClip) {
            const std::string utf8 = to_utf8(wide);
            copied.bytes.assign(utf8.begin(), utf8.end());
        }
    } else {
        copied.bytes = clean_image(data);
    }
    GlobalUnlock(memory);
    return copied;
}

}  // namespace

struct Clipboard::Shared {
    std::mutex mutex;
    std::function<void(Clip)> on_copy;  // Empty once the owner is gone
    std::optional<Clip> to_put;
    HWND window = nullptr;
    bool ended = false;

    size_t received = 0;  // What came last from another PC. This thread only

    void read() {
        Sleep(30);  // Programs often put several formats there one after the other, and some fail if it is taken from them then.
        MSG more;
        while (PeekMessageW(&more, window, WM_CLIPBOARDUPDATE, WM_CLIPBOARDUPDATE, PM_REMOVE)) {}
        if (GetClipboardOwner() == window || !open_clipboard(window)) return;
        Copied copied = read_open_clipboard();
        CloseClipboard();
        // Some tool put it there again: sending it back could go on forever.
        if (copied.bytes.empty() || hash_of(copied.bytes) == received) return;
        received = 0;
        Clip clip{copied.image ? Clip::Kind::Image : Clip::Kind::Text, {}};
        clip.bytes = copied.image ? pack_image(copied.bytes) : std::move(copied.bytes);
        if (clip.bytes.empty() || clip.bytes.size() > kMaxClip) return;
        std::lock_guard lock(mutex);
        if (on_copy) on_copy(std::move(clip));
    }

    void write() {
        std::optional<Clip> clip;
        {
            std::lock_guard lock(mutex);
            clip.swap(to_put);
        }
        if (!clip) return;
        UINT format = CF_DIB;
        std::vector<uint8_t> bytes;
        if (clip->kind == Clip::Kind::Image) {
            bytes = unpack_image(clip->bytes);
            received = hash_of(bytes);
        } else {
            const std::string_view utf8(reinterpret_cast<const char*>(clip->bytes.data()), clip->bytes.size());
            const std::wstring wide = to_wide(utf8.substr(0, utf8.find('\0')));
            if (wide.empty()) return;
            const auto* first = reinterpret_cast<const uint8_t*>(wide.c_str());
            bytes.assign(first, first + (wide.size() + 1) * sizeof(wchar_t));
            format = CF_UNICODETEXT;
            received = hash_of(clip->bytes);
        }
        if (bytes.empty()) return;
        const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
        if (!memory) return;
        std::memcpy(GlobalLock(memory), bytes.data(), bytes.size());
        GlobalUnlock(memory);
        if (open_clipboard(window)) {
            EmptyClipboard();
            const bool taken = SetClipboardData(format, memory) != nullptr;
            CloseClipboard();
            if (taken) return;
        }
        GlobalFree(memory);
    }

    void run() {
        const HWND made = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
        {
            std::lock_guard lock(mutex);
            window = made;
            if (!window || ended) {
                if (window) DestroyWindow(window);
                window = nullptr;
                return;
            }
        }
        AddClipboardFormatListener(window);
        write();  // It may have come before the window.
        MSG message;
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            if (message.message == WM_CLIPBOARDUPDATE) read();
            else if (message.message == kPut) write();
            else if (message.message == kEnd) break;
            else DispatchMessageW(&message);
        }
        RemoveClipboardFormatListener(window);
        DestroyWindow(window);
    }
};

Clipboard::Clipboard(std::function<void(Clip)> on_copy) : shared_(std::make_shared<Shared>()) {
    shared_->on_copy = std::move(on_copy);
    std::thread([shared = shared_] { shared->run(); }).detach();
}

// Does not wait for the thread: a program that hangs could keep it from ending.
Clipboard::~Clipboard() {
    std::lock_guard lock(shared_->mutex);
    shared_->on_copy = nullptr;
    shared_->ended = true;
    if (shared_->window) PostMessageW(shared_->window, kEnd, 0, 0);
}

void Clipboard::put(Clip clip) {
    std::lock_guard lock(shared_->mutex);
    shared_->to_put = std::move(clip);
    if (shared_->window) PostMessageW(shared_->window, kPut, 0, 0);
}

}  // namespace beam
