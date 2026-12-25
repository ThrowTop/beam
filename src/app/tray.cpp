#include "tray.h"

#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>

#include "files.h"

namespace beam {

namespace {

constexpr UINT kTrayMessage = WM_APP + 1;

// beam's sign, a source and its light, in one colour that fades out.
HICON draw_sign(int size, COLORREF color) {
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    DWORD* pixels = nullptr;
    const HBITMAP picture = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
    if (!picture) return nullptr;
    constexpr int kSamples = 8;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            float light = 0;
            for (int i = 0; i < kSamples * kSamples; ++i) {
                const float px = (float(x) + (float(i % kSamples) + 0.5f) / kSamples) / float(size) - 0.24f;
                const float py = (float(y) + (float(i / kSamples) + 0.5f) / kSamples) / float(size) - 0.76f;
                const float along = (px - py) * 0.7071f, across = std::abs(px + py) * 0.7071f;
                const float distance = std::sqrt(px * px + py * py);
                if (distance < 0.19f) light += 1;
                else if (distance > 0.27f && distance < 0.98f && along > 0 && across < 0.06f + 0.36f * along)
                    light += 0.9f - 0.65f * (distance - 0.27f) / 0.71f;
            }
            const DWORD alpha = DWORD(255 * light / (kSamples * kSamples) + 0.5f);
            pixels[y * size + x] = alpha << 24 | DWORD(GetRValue(color)) << 16 | DWORD(GetGValue(color)) << 8 | GetBValue(color);
        }
    }
    const HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO icon{TRUE, 0, 0, mask, picture};
    const HICON result = CreateIconIndirect(&icon);
    DeleteObject(mask);
    DeleteObject(picture);
    return result;
}

bool dark_taskbar() {
    DWORD light = 1, size = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme", RRF_RT_REG_DWORD,
                 nullptr, &light, &size);
    return light == 0;
}

}  // namespace

void show_menu(HWND owner, POINT at, const std::vector<MenuItem>& items, UINT align) {
    // Windows has no documented way to get dark menus; without these two they are light.
    static const HMODULE theme = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static const auto allow_dark = reinterpret_cast<int(WINAPI*)(int)>(theme ? GetProcAddress(theme, MAKEINTRESOURCEA(135)) : nullptr);
    static const auto refresh = reinterpret_cast<void(WINAPI*)()>(theme ? GetProcAddress(theme, MAKEINTRESOURCEA(136)) : nullptr);
    if (allow_dark) allow_dark(2);  // As dark as the window
    if (refresh) refresh();

    const HMENU menu = CreatePopupMenu();
    for (size_t i = 0; i < items.size(); ++i) {
        std::wstring text = items[i].text;
        for (size_t at_sign = 0; (at_sign = text.find(L'&', at_sign)) != std::wstring::npos; at_sign += 2) text.insert(at_sign, 1, L'&');
        AppendMenuW(menu, text.empty() ? MF_SEPARATOR : items[i].checked ? MF_CHECKED : MF_STRING, i + 1, text.c_str());
    }
    SetForegroundWindow(owner);  // Otherwise a click elsewhere does not close it.
    const int chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | align, at.x, at.y, 0, owner, nullptr);
    DestroyMenu(menu);
    if (chosen > 0 && items[size_t(chosen) - 1].action) items[size_t(chosen) - 1].action();
}

Tray::Tray(std::function<void()> on_open, std::function<std::vector<MenuItem>()> menu, std::function<void()> on_quit)
    : on_open_(std::move(on_open)), on_quit_(std::move(on_quit)), menu_(std::move(menu)) {
    taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW type{};
    type.lpfnWndProc = procedure;
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpszClassName = L"beam-tray";
    RegisterClassW(&type);
    window_ = CreateWindowExW(0, type.lpszClassName, L"beam", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, type.hInstance, this);
    show(NIM_ADD);
}

Tray::~Tray() {
    show(NIM_DELETE);
    DestroyWindow(window_);
    DestroyIcon(icon_);
}

void Tray::set_tip(const std::wstring& tip) {
    if (tip == tip_) return;
    tip_ = tip;
    show(NIM_MODIFY);
}

void Tray::show(DWORD message) {
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof data;
    data.hWnd = window_;
    data.uID = 1;
    if (message != NIM_DELETE) {
        const HICON old = icon_;
        icon_ = draw_sign(GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForWindow(window_)), dark_taskbar() ? RGB(255, 255, 255) : RGB(0, 0, 0));
        data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        data.uCallbackMessage = kTrayMessage;
        data.hIcon = icon_;
        wcsncpy_s(data.szTip, tip_.c_str(), _TRUNCATE);
        Shell_NotifyIconW(message, &data);
        if (old) DestroyIcon(old);
        data.uVersion = NOTIFYICON_VERSION_4;
        if (message == NIM_ADD) Shell_NotifyIconW(NIM_SETVERSION, &data);
    } else {
        Shell_NotifyIconW(NIM_DELETE, &data);
    }
}

void Tray::notify(const std::string& title, const std::string& text, std::function<void()> on_click) {
    on_click_ = std::move(on_click);
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof data;
    data.hWnd = window_;
    data.uID = 1;
    data.uFlags = NIF_INFO;
    data.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON | NIIF_RESPECT_QUIET_TIME;
    const int size = GetSystemMetrics(SM_CXICON);
    data.hBalloonIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), L"IDI_ICON1", IMAGE_ICON, size, size, LR_SHARED));
    wcsncpy_s(data.szInfoTitle, to_wide(title).c_str(), _TRUNCATE);
    wcsncpy_s(data.szInfo, to_wide(text).c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

LRESULT CALLBACK Tray::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE)
        SetWindowLongPtrW(window, GWLP_USERDATA, LONG_PTR(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams));
    auto* self = reinterpret_cast<Tray*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wparam, lparam);
    if (message == self->taskbar_created_) {  // Explorer started, or started again.
        self->show(NIM_ADD);
        return 0;
    }
    switch (message) {
        case kTrayMessage:
            switch (LOWORD(lparam)) {
                case NIN_SELECT:
                case NIN_KEYSELECT: self->on_open_(); break;
                case WM_CONTEXTMENU: show_menu(window, {GET_X_LPARAM(wparam), GET_Y_LPARAM(wparam)}, self->menu_(), TPM_BOTTOMALIGN); break;
                case NIN_BALLOONUSERCLICK:
                    if (self->on_click_) self->on_click_();
                    break;
            }
            return 0;
        case WM_SETTINGCHANGE:
            if (lparam && std::wstring_view(reinterpret_cast<const wchar_t*>(lparam)) == L"ImmersiveColorSet") self->show(NIM_MODIFY);
            break;
        case WM_DPICHANGED: self->show(NIM_MODIFY); break;
        case WM_CLOSE:
        case WM_ENDSESSION:
            if (message == WM_CLOSE || wparam) self->on_quit_();
            return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

}  // namespace beam
