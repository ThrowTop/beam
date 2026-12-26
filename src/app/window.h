#pragma once
// beam's window. It exists only while it is open. Main thread only.

#include <windows.h>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "canvas.h"
#include "model.h"

struct IDropTarget;

namespace beam {

enum class Page { Main, Add, Code, Join, Settings };

class Window {
public:
    // `test`: on the second monitor, and never in front.
    Window(Model& model, bool test) : model_(model), test_(test) {}
    ~Window() { close(); }

    void show();  // Opens it, or brings it to the front.
    void show_or_minimize();  // A click on the icon in the notification area
    void go(Page page);
    void close();
    void refresh();  // The model changed.
    bool in_front() const { return window_ && GetForegroundWindow() == window_; }
    bool take(const MSG& message);  // Keys that are the window's own, before Windows handles them.

private:
    struct Hit {
        Rect rect;
        std::string id;
        std::function<void()> action;
        std::function<void(POINT)> menu;  // Right click
    };
    struct Drop {
        Rect rect;
        std::string id, text;  // text: beside the pointer
        std::function<void(std::vector<std::string>)> action;
    };
    enum class Look { Plain, Primary, Danger };
    struct Fonts {
        HFONT body = nullptr, strong = nullptr, caption = nullptr, title = nullptr, sign = nullptr, mono = nullptr, number = nullptr, icon = nullptr,
              small_icon = nullptr, big_icon = nullptr;
    };

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam);
    void look_up_style();
    void drop_style();
    void paint(HDC target);
    void scroll_to(int position);
    void set_hover(const std::string& id);
    void move_focus(int step);
    void activate(const std::string& id);
    const Hit* hit(LPARAM lparam) const;
    const Drop* drop_at(POINT at) const;  // The nearest card: the whole window takes files

    // The pages. Each draws from y_ down and registers what can be clicked.
    void main_page();
    void add_page();
    void compare_page();
    void code_page();
    void join_page();
    void settings_page();

    float s(float value) const { return value * scale_; }
    void heading(const std::string& text, bool back);
    void paragraph(const std::string& text, HFONT font, COLORREF color, float gap = 12);
    // Both return the left edge, for what stands before them.
    float button(float right, float y, const std::string& id, const std::string& text, std::function<void()> action,
                 Look look = Look::Plain, bool enabled = true);
    float icon_button(float right, float y, const std::string& id, wchar_t icon, std::function<void()> action);
    void progress(Rect rect, double fraction);
    std::string pc_hint(const Peer& peer) const;
    void drop_card(const std::string& id, wchar_t icon, const std::string& title, const std::string& hint, const std::string& over,
                   shell::Request::Kind kind, const Peer* peer);
    void link_row(const LinkRow& row);
    void folder_section();
    void folder_row(const FolderRow& row);
    void transfer_row(const TransferRow& row);
    void update_card();
    void draw_switch(Rect track, bool on);
    void toggle(const std::string& id, const std::string& title, const std::string& detail, bool on, std::function<void(bool)> set);
    void folder_row(const std::string& id, const std::string& title, const Peer* peer, const std::filesystem::path& folder);
    void field(HWND edit, Rect rect);
    void focus_ring(const std::string& id, Rect rect);
    void panel(const std::string& id, Rect rect);  // id: lights up under the pointer
    void light(Canvas& canvas, int width, int height, bool bright);
    void menu_at(Rect rect, std::vector<struct MenuItem> items);

    void leave_page();
    void add_by_code();
    void join();
    std::string text_of(HWND edit) const;

    Model& model_;
    bool test_;
    HWND window_ = nullptr;
    IDropTarget* drops_ = nullptr;
    HWND code_ = nullptr, name_ = nullptr;  // Text fields, on the pages that have them
    HBRUSH field_brush_ = nullptr;
    Fonts fonts_;
    float scale_ = 1;
    std::optional<WINDOWPLACEMENT> last_;  // Where it was when it closed

    Page page_ = Page::Main;
    std::string field_problem_;
    std::string confirming_;  // The id of what is asked about in place
    std::string copied_;
    std::string hover_, pressed_, focus_, over_;
    bool dragging_ = false;  // Files are over the window
    bool keyboard_ = false;  // Shows the focus ring

    std::vector<DWORD> light_;  // The background, kept until the size changes
    int light_width_ = 0, light_height_ = 0;
    bool light_bright_ = false;
    Canvas* canvas_ = nullptr;  // While painting
    float y_ = 0, left_ = 0, right_ = 0;
    int scroll_ = 0, height_ = 0;
    std::vector<Hit> hits_;
    std::vector<Drop> targets_;
};

}  // namespace beam
