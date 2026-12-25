#pragma once
// The icon in the notification area, its menu and its notifications. Main thread only.

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace beam {

struct MenuItem {
    std::wstring text;  // Empty: a line between items
    std::function<void()> action;
    bool checked = false;
};

// Shows a menu at a screen position and runs what was chosen after it closed.
void show_menu(HWND owner, POINT at, const std::vector<MenuItem>& items, UINT align = TPM_LEFTALIGN);

class Tray {
public:
    Tray(std::function<void()> on_open, std::function<std::vector<MenuItem>()> menu, std::function<void()> on_quit);
    ~Tray();

    void set_tip(const std::wstring& tip);
    void notify(const std::string& title, const std::string& text, std::function<void()> on_click);

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    void show(DWORD message);

    std::function<void()> on_open_, on_quit_, on_click_;
    std::function<std::vector<MenuItem>()> menu_;
    std::wstring tip_ = L"beam";
    HWND window_ = nullptr;
    HICON icon_ = nullptr;
    UINT taskbar_created_ = 0;
};

}  // namespace beam
