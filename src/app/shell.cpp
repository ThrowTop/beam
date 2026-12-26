#include "shell.h"

#include <windows.h>

#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>

#include "files.h"
#include "folder_files.h"

namespace beam::shell {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

std::wstring program() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), DWORD(path.size())));
    return path;
}

namespace {

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr size_t kMaxRequest = 16 << 20;
std::atomic<bool> leaving = false;

std::wstring pipe_name(const std::string& name) { return L"\\\\.\\pipe\\beam-" + to_wide(name); }

// The kind, the PC, then one path per line. None can contain a line break.
std::string encode(const Request& request) {
    std::string text = std::to_string(int(request.kind)) + "\n" + request.peer;
    for (const std::string& path : request.paths) text += "\n" + path;
    return text + "\n";
}

Request decode(const std::string& text) {
    std::vector<std::string> lines;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        lines.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    Request request;
    if (lines.size() < 2 || lines[0].size() != 1 || lines[0][0] < '0' || lines[0][0] > '7') return request;
    request.kind = Request::Kind(lines[0][0] - '0');
    request.peer = std::move(lines[1]);
    request.paths.assign(std::make_move_iterator(lines.begin() + 2), std::make_move_iterator(lines.end()));
    return request;
}

void launch(const std::wstring& path, const std::wstring& arguments) {
    std::wstring line = L"\"" + path + L"\"" + arguments;
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(path.c_str(), line.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr, &startup, &process)) return;
    AllowSetForegroundWindow(process.dwProcessId);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
}

std::wstring without_prefix(std::wstring path) { return path.starts_with(L"\\\\?\\") ? path.substr(4) : path; }

}  // namespace

bool become_only_instance(const std::string& name, const Request& request) {
    const std::wstring mutex_name = L"Local\\beam-" + to_wide(name);
    // The other one may still be starting, or be quitting: then this one takes its place.
    for (int attempt = 0; attempt < 100; ++attempt) {
        const HANDLE mutex = CreateMutexW(nullptr, FALSE, mutex_name.c_str());
        if (GetLastError() != ERROR_ALREADY_EXISTS) return true;  // Never closed: it names this process until it ends.
        CloseHandle(mutex);
        if (hand_over(name, request)) return false;
        Sleep(100);
    }
    show_error("beam is already running but does not answer.");
    return false;
}

bool hand_over(const std::string& name, const Request& request) {
    AllowSetForegroundWindow(ASFW_ANY);
    const HANDLE pipe = CreateFileW(pipe_name(name).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return false;
    const std::string text = encode(request);
    DWORD written = 0;
    const bool sent = WriteFile(pipe, text.data(), DWORD(text.size()), &written, nullptr) && written == text.size();
    CloseHandle(pipe);
    return sent;
}

bool quit_running(const std::string& name) {
    const std::wstring mutex_name = L"Local\\beam-" + to_wide(name);
    for (int attempt = 0; attempt < 150; ++attempt) {
        const HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, mutex_name.c_str());
        if (!mutex) return true;
        CloseHandle(mutex);
        hand_over(name, {Request::Kind::Quit, "", {}});
        Sleep(100);
    }
    return false;
}

void listen(const std::string& name, std::function<void(Request)> on_request) {
    std::thread([pipe = pipe_name(name), on_request = std::move(on_request)] {
        // The default access lets only this user (and administrators) write.
        const HANDLE handle = CreateNamedPipeW(pipe.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                               PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0, 65536, 0, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return;
        for (;;) {
            if ((!ConnectNamedPipe(handle, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) || leaving) {
                CloseHandle(handle);
                return;
            }
            std::string text;
            char buffer[65536];
            DWORD count = 0;
            while (text.size() < kMaxRequest && ReadFile(handle, buffer, sizeof buffer, &count, nullptr) && count > 0)
                text.append(buffer, count);
            DisconnectNamedPipe(handle);
            if (text.ends_with('\n')) on_request(decode(text));
        }
    }).detach();
}

void stop_listening(const std::string& name) {
    leaving = true;
    const HANDLE pipe = CreateFileW(pipe_name(name).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);  // Wakes the thread.
    if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
}

bool recycle_elsewhere(const std::vector<fs::path>& paths, const fs::path& list) {
    std::string text;
    for (const fs::path& path : paths) text += to_utf8(path.native()) + "\n";
    if (!write_all(list, text)) return false;
    std::wstring line = L"\"" + program() + L"\" --recycle \"" + list.native() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    const bool started = CreateProcessW(program().c_str(), line.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr, &startup, &process);
    if (started) {
        WaitForSingleObject(process.hProcess, INFINITE);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    DeleteFileW(list.c_str());
    return started;
}

void do_recycle(const std::string& list) {
    const std::string text = read_all(to_wide(list)).value_or("");
    std::vector<fs::path> paths;
    for (size_t at = 0, end; (end = text.find('\n', at)) != std::string::npos; at = end + 1) paths.emplace_back(to_wide(text.substr(at, end - at)));
    recycle(paths);
}

void open_folder(const std::string& path) { run_self({"--open", path}); }

void show_in_folder(const std::string& path) {
    const std::wstring file = without_prefix(to_wide(path));
    wchar_t windows[MAX_PATH];
    GetWindowsDirectoryW(windows, MAX_PATH);
    launch(std::wstring(windows) + L"\\explorer.exe", L" /select,\"" + file + L"\"");
}

void run_self(const std::vector<std::string>& arguments) {
    std::wstring line;
    for (const std::string& argument : arguments) {
        std::wstring text = to_wide(argument);
        // A backslash before the closing quote would hide it.
        if (text.ends_with(L'\\')) text += L'\\';
        line += L" \"" + text + L"\"";
    }
    launch(program(), line);
}

void do_open_folder(const std::string& path) {
    const std::wstring folder = without_prefix(to_wide(path));
    std::error_code error;
    fs::create_directories(folder, error);
    ShellExecuteW(nullptr, nullptr, folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

std::vector<std::string> choose(bool folder, void* owner) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.GetAddressOf())))) return {};
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | (folder ? FOS_PICKFOLDERS : FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST));
    ComPtr<IShellItemArray> items;
    if (FAILED(dialog->Show(static_cast<HWND>(owner))) || FAILED(dialog->GetResults(items.GetAddressOf()))) return {};
    return paths_of(items.Get());
}

std::vector<std::string> paths_of(IShellItemArray* items) {
    std::vector<std::string> paths;
    DWORD count = 0;
    if (!items || FAILED(items->GetCount(&count))) return paths;
    for (DWORD i = 0; i < count; ++i) {
        ComPtr<IShellItem> item;
        wchar_t* text = nullptr;
        if (SUCCEEDED(items->GetItemAt(i, item.GetAddressOf())) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &text)))
            paths.push_back(to_utf8(text));
        CoTaskMemFree(text);
    }
    return paths;
}

void copy_text(const std::string& text) {
    const std::wstring wide = to_wide(text);
    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    const size_t size = (wide.size() + 1) * sizeof(wchar_t);
    if (const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size)) {
        std::memcpy(GlobalLock(memory), wide.c_str(), size);
        GlobalUnlock(memory);
        if (!SetClipboardData(CF_UNICODETEXT, memory)) GlobalFree(memory);
    }
    CloseClipboard();
}

namespace {
std::mutex post_mutex;
std::vector<std::function<void()>> posted;
HWND post_window = nullptr;
constexpr UINT kPosted = WM_APP;
}  // namespace

void post(std::function<void()> work) {
    std::lock_guard lock(post_mutex);
    posted.push_back(std::move(work));
    if (posted.size() == 1 && post_window) PostMessageW(post_window, kPosted, 0, 0);
}

void start_posting() {
    WNDCLASSW type{};
    type.lpfnWndProc = [](HWND window, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
        if (message != kPosted) return DefWindowProcW(window, message, wparam, lparam);
        std::vector<std::function<void()>> work;
        {
            std::lock_guard lock(post_mutex);
            work.swap(posted);
        }
        for (const auto& one : work) one();
        return 0;
    };
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpszClassName = L"beam-post";
    RegisterClassW(&type);
    const HWND window = CreateWindowExW(0, type.lpszClassName, nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, type.hInstance, nullptr);
    std::lock_guard lock(post_mutex);
    post_window = window;
    if (!posted.empty()) PostMessageW(window, kPosted, 0, 0);
}

bool starts_at_sign_in() {
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"beam", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

void set_starts_at_sign_in(bool on) {
    if (!on) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, L"beam");
        return;
    }
    const std::wstring command = L"\"" + program() + L"\" --background";
    RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, L"beam", REG_SZ, command.c_str(), DWORD((command.size() + 1) * sizeof(wchar_t)));
}

std::vector<std::string> arguments() {
    int count = 0;
    wchar_t** list = CommandLineToArgvW(GetCommandLineW(), &count);
    std::vector<std::string> result;
    for (int i = 1; i < count; ++i) result.push_back(to_utf8(list[i]));
    LocalFree(list);
    return result;
}

void show_error(const std::string& text) { MessageBoxW(nullptr, to_wide(text).c_str(), L"beam", MB_OK | MB_ICONERROR); }

void show_message(const std::string& text) { MessageBoxW(nullptr, to_wide(text).c_str(), L"beam", MB_OK | MB_ICONINFORMATION); }

}  // namespace beam::shell
