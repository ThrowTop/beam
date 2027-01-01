#include "window.h"

#include <windowsx.h>

#include <dwmapi.h>
#include <ole2.h>
#include <uxtheme.h>

#include <algorithm>

#include "discovery.h"
#include "drop.h"
#include "tray.h"

namespace beam {

namespace {

constexpr float kPad = 24, kGap = 12;
// The colours of throwtop.dev, where the page for links is.
constexpr COLORREF kInk = RGB(11, 11, 10), kPaper = RGB(236, 235, 228), kMuted = RGB(143, 142, 135), kSignal = RGB(255, 92, 46),
                   kField = RGB(20, 20, 19), kLine = RGB(52, 52, 50), kLineStrong = RGB(106, 105, 102);
constexpr int kMinWidth = 420, kMinHeight = 320;
constexpr int kNameField = 1;
// Segoe Fluent Icons, and Segoe MDL2 Assets on Windows 10
constexpr wchar_t kBack = 0xE72B, kFolder = 0xE8B7, kAdd = 0xE710, kSettings = 0xE713, kPc = 0xE7F8, kLink = 0xE71B, kDone = 0xE73E,
                  kWarning = 0xE7BA, kIncoming = 0xE896, kOutgoing = 0xE898, kDown = 0xE70D, kMore = 0xE712;

std::string percent_text(const ShareState::Receiver& receiver) {
    using State = ShareState::Receiver::State;
    switch (receiver.state) {
        case State::Connecting: return receiver.relay ? "Connecting through the relay..." : "Connecting...";
        case State::Looking: return receiver.relay ? "Looking at the files, through the relay" : "Looking at the files";
        case State::Done: return "Has everything";
        case State::Left: return "Left before it was done";
        case State::Failed: return "Could not connect directly. Another network may work, such as a phone's hotspot. " + receiver.ways;
        case State::Receiving: break;
    }
    std::string text = size_text(double(receiver.written)) + " of " + size_text(double(receiver.total));
    if (receiver.speed > 0)
        text += ", " + size_text(receiver.speed) + "/s, " + time_text(double(receiver.total - receiver.written) / receiver.speed);
    if (receiver.relay) text += ", through the relay, encrypted";
    return text;
}

}  // namespace

// Opening and closing

void Window::show() {
    if (window_) {
        if (IsIconic(window_)) ShowWindow(window_, test_ ? SW_SHOWNOACTIVATE : SW_RESTORE);
        if (test_) SetWindowPos(window_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        else SetForegroundWindow(window_);
        return;
    }
    if (FAILED(OleInitialize(nullptr))) return;
    static const ATOM type = [] {
        WNDCLASSEXW info{};
        info.cbSize = sizeof info;
        info.lpfnWndProc = procedure;
        info.hInstance = GetModuleHandleW(nullptr);
        info.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        info.hIcon = LoadIconW(info.hInstance, L"IDI_ICON1");
        info.lpszClassName = L"beam-window";
        return RegisterClassExW(&info);
    }();
    // The size and place are set once its monitor, and so its scale, is known.
    window_ = CreateWindowExW(0, MAKEINTATOM(type), L"beam", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, 0, 0, 0, nullptr, nullptr,
                              GetModuleHandleW(nullptr), this);
    if (!window_) return OleUninitialize();
    if (last_) {
        SetWindowPlacement(window_, &*last_);
    } else {
        POINT at{};
        GetCursorPos(&at);
        HMONITOR monitor = MonitorFromPoint(at, MONITOR_DEFAULTTOPRIMARY);
        if (test_)
            EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR one, HDC, RECT*, LPARAM out) -> BOOL {
                MONITORINFO info{sizeof info, {}, {}, 0};
                GetMonitorInfoW(one, &info);
                if (info.dwFlags & MONITORINFOF_PRIMARY) return TRUE;
                *reinterpret_cast<HMONITOR*>(out) = one;
                return FALSE;
            }, LPARAM(&monitor));
        MONITORINFO info{sizeof info, {}, {}, 0};
        GetMonitorInfoW(monitor, &info);
        const RECT& area = info.rcWork;
        SetWindowPos(window_, nullptr, area.left, area.top, 0, 0, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE);  // Takes the monitor's scale.
        look_up_style();
        const int w = int(s(540)), h = std::min(int(s(600)), int(area.bottom - area.top));
        SetWindowPos(window_, nullptr, area.left + (area.right - area.left - w) / 2, area.top + (area.bottom - area.top - h) / 2, w, h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    look_up_style();
    drops_ = accept_drops(window_, {
        .enter = [this] {
            dragging_ = true;
            if (!model_.pairing && (page_ == Page::Settings || page_ == Page::Add || page_ == Page::Join)) go(Page::Main);
            RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);  // The cards are known once drawn.
        },
        .over = [this](POINT at) {
            const Drop* drop = drop_at(at);
            const std::string id = drop ? drop->id : "";
            if (id != over_) {
                over_ = id;
                InvalidateRect(window_, nullptr, FALSE);
            }
            return drop ? drop->text : "";
        },
        .leave = [this] {
            dragging_ = false;
            over_.clear();
            InvalidateRect(window_, nullptr, FALSE);
        },
        .drop = [this](POINT at, std::vector<std::string> paths) {
            if (const Drop* drop = drop_at(at)) drop->action(std::move(paths));
        }});
    model_.refresh();
    ShowWindow(window_, test_ ? SW_SHOWNOACTIVATE : SW_SHOWNORMAL);
    if (!test_) SetForegroundWindow(window_);
}

void Window::show_or_minimize() {
    if (!window_ || IsIconic(window_)) return show();
    // The click has already taken the front away from it, so what counts is whether it can be seen.
    RECT place{};
    GetWindowRect(window_, &place);
    int seen = 0;
    for (const auto& [x, y] : {std::pair{2, 2}, {1, 1}, {3, 1}, {1, 3}, {3, 3}}) {
        const POINT at{place.left + (place.right - place.left) * x / 4, place.top + (place.bottom - place.top) * y / 4};
        seen += GetAncestor(WindowFromPoint(at), GA_ROOT) == window_;
    }
    if (seen >= 3) ShowWindow(window_, SW_MINIMIZE);
    else show();
}

const Window::Drop* Window::drop_at(POINT at) const {
    if (model_.pairing || targets_.empty()) return nullptr;
    return &*std::ranges::min_element(targets_, {}, [y = float(at.y)](const Drop& drop) {
        return std::max({drop.rect.y - y, y - drop.rect.bottom(), 0.f});
    });
}

void Window::close() {
    if (window_) DestroyWindow(window_);
}

void Window::go(Page page) {
    if (!window_) return;
    leave_page();
    page_ = page;
    scroll_ = 0;
    field_problem_.clear();
    confirming_.clear();
    copied_.clear();
    focus_.clear();
    hover_.clear();
    const auto edit = [this](int id, const std::string& text, int limit) {
        const HWND field = CreateWindowExW(0, L"EDIT", to_wide(text).c_str(), WS_CHILD | ES_AUTOHSCROLL, 0, 0, 0, 0, window_, HMENU(INT_PTR(id)),
                                           GetModuleHandleW(nullptr), nullptr);
        SendMessageW(field, WM_SETFONT, WPARAM(fonts_.body), FALSE);
        SendMessageW(field, EM_SETLIMITTEXT, WPARAM(limit), 0);
        return field;
    };
    if (page == Page::Code) {
        code_ = edit(0, "", 200);
        SetFocus(code_);
        model_.show_code(true);
    } else if (page == Page::Join) {
        code_ = edit(0, "", 400);
        SetFocus(code_);
    } else if (page == Page::Settings) {
        model_.refresh();
        name_ = edit(kNameField, model_.preferences.name, 200);
    }
    InvalidateRect(window_, nullptr, FALSE);
}

void Window::leave_page() {
    if (page_ == Page::Settings && name_) model_.set_name(text_of(name_));
    if (page_ == Page::Code) {
        model_.show_code(false);
        model_.stop_joining();
    }
    if (code_ || name_) SetFocus(window_);
    if (code_) DestroyWindow(std::exchange(code_, nullptr));
    if (name_) DestroyWindow(std::exchange(name_, nullptr));
}

void Window::refresh() {
    if (window_) InvalidateRect(window_, nullptr, FALSE);
}

std::string Window::text_of(HWND edit) const {
    std::wstring text(size_t(GetWindowTextLengthW(edit)) + 1, L'\0');
    text.resize(size_t(GetWindowTextW(edit, text.data(), int(text.size()))));
    return to_utf8(text);
}

// Style

void Window::look_up_style() {
    drop_style();
    scale_ = float(GetDpiForWindow(window_)) / 96;
    const auto font = [this](float size, int weight, const wchar_t* face) {
        return CreateFontW(-int(std::lround(s(size))), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
    };
    static const bool loaded = [] {
        const HRSRC found = FindResourceW(nullptr, L"BEAM_FONT", MAKEINTRESOURCEW(10));  // RT_RCDATA
        const HGLOBAL data = found ? LoadResource(nullptr, found) : nullptr;
        DWORD count = 0;
        return data && AddFontMemResourceEx(LockResource(data), SizeofResource(nullptr, found), nullptr, &count);
    }();
    const wchar_t* text = loaded ? L"Barlow Semi Condensed" : L"Segoe UI";
    const auto installed = [](const wchar_t* face) {
        const HDC dc = GetDC(nullptr);
        LOGFONTW wanted{};
        wanted.lfCharSet = DEFAULT_CHARSET;
        wcscpy_s(wanted.lfFaceName, face);
        const bool found = EnumFontFamiliesExW(dc, &wanted, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM) { return 0; }, 0, 0) == 0;
        ReleaseDC(nullptr, dc);
        return found;
    };
    // Windows 10 has neither of the first ones; its icons have the same codes.
    static const wchar_t* const kMono = installed(L"Cascadia Mono") ? L"Cascadia Mono" : L"Consolas";
    static const wchar_t* const kIcons = installed(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    fonts_ = {.body = font(16, FW_BOLD, text), .strong = font(18, FW_BOLD, text), .caption = font(14.5f, FW_BOLD, text),
              .title = font(28, FW_BOLD, text), .sign = font(46, FW_BOLD, text), .mono = font(11.5f, FW_NORMAL, kMono),
              .number = font(38, FW_BOLD, text), .icon = font(16, FW_NORMAL, kIcons), .small_icon = font(11, FW_NORMAL, kIcons), .big_icon = font(20, FW_NORMAL, kIcons)};
    field_brush_ = CreateSolidBrush(kField);
    const BOOL dark = TRUE;
    const COLORREF edge = kInk;
    DwmSetWindowAttribute(window_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    DwmSetWindowAttribute(window_, DWMWA_CAPTION_COLOR, &edge, sizeof edge);
    SetWindowTheme(window_, L"DarkMode_Explorer", nullptr);  // The scroll bar
    for (const HWND edit : {code_, name_})
        if (edit) SendMessageW(edit, WM_SETFONT, WPARAM(fonts_.body), FALSE);
    InvalidateRect(window_, nullptr, FALSE);
}

void Window::drop_style() {
    for (const HFONT font : {fonts_.body, fonts_.strong, fonts_.caption, fonts_.title, fonts_.sign, fonts_.mono, fonts_.number, fonts_.icon, fonts_.small_icon, fonts_.big_icon})
        if (font) DeleteObject(font);
    fonts_ = {};
    if (field_brush_) DeleteObject(std::exchange(field_brush_, nullptr));
}

// Messages

LRESULT CALLBACK Window::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, LONG_PTR(self));
        self->window_ = window;
    }
    auto* self = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return self && self->window_ ? self->handle(message, wparam, lparam) : DefWindowProcW(window, message, wparam, lparam);
}

LRESULT Window::handle(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT area;
            const HDC target = BeginPaint(window_, &area);
            paint(target);
            EndPaint(window_, &area);
            return 0;
        }
        case WM_SIZE: InvalidateRect(window_, nullptr, FALSE); return 0;
        case WM_GETMINMAXINFO: {
            const float scale = float(GetDpiForWindow(window_)) / 96;
            reinterpret_cast<MINMAXINFO*>(lparam)->ptMinTrackSize = {LONG(kMinWidth * scale), LONG(kMinHeight * scale)};
            return 0;
        }
        case WM_DPICHANGED: {
            const RECT& place = *reinterpret_cast<RECT*>(lparam);
            SetWindowPos(window_, nullptr, place.left, place.top, place.right - place.left, place.bottom - place.top, SWP_NOZORDER | SWP_NOACTIVATE);
            look_up_style();
            return 0;
        }
        case WM_CTLCOLOREDIT:
            SetTextColor(HDC(wparam), kPaper);
            SetBkColor(HDC(wparam), kField);
            return LRESULT(field_brush_);
        case WM_COMMAND:
            if (HIWORD(wparam) == EN_SETFOCUS || HIWORD(wparam) == EN_KILLFOCUS) {
                if (HIWORD(wparam) == EN_SETFOCUS) focus_.clear();
                else if (page_ == Page::Settings && LOWORD(wparam) == kNameField)
                    field_problem_ = model_.set_name(text_of(name_)) ? "" : "Too long, or has a sign like / or ?";
                InvalidateRect(window_, nullptr, FALSE);
            } else if (HIWORD(wparam) == EN_CHANGE && (page_ == Page::Code || page_ == Page::Join)) {
                InvalidateRect(window_, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSEMOVE: {
            const Hit* at = hit(lparam);
            set_hover(at ? at->id : "");
            TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, window_, 0};
            TrackMouseEvent(&track);
            return 0;
        }
        case WM_MOUSELEAVE: set_hover(""); return 0;
        case WM_LBUTTONDOWN: {
            const Hit* at = hit(lparam);
            pressed_ = at ? at->id : "";
            keyboard_ = false;
            focus_.clear();
            SetFocus(window_);  // A text field takes its text now.
            InvalidateRect(window_, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONUP: {
            const Hit* at = hit(lparam);
            const std::string id = at && at->id == pressed_ ? pressed_ : "";
            pressed_.clear();
            InvalidateRect(window_, nullptr, FALSE);
            if (!id.empty()) activate(id);
            return 0;
        }
        case WM_RBUTTONUP:
            for (const Hit& one : hits_)
                if (one.menu && one.rect.contains(float(GET_X_LPARAM(lparam)), float(GET_Y_LPARAM(lparam)))) {
                    POINT at{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                    ClientToScreen(window_, &at);
                    const auto menu = one.menu;
                    menu(at);
                    break;
                }
            return 0;
        case WM_MOUSEWHEEL: scroll_to(scroll_ - int(s(float(GET_WHEEL_DELTA_WPARAM(wparam)) * 0.6f))); return 0;
        case WM_VSCROLL: {
            SCROLLINFO info{sizeof info, SIF_ALL, 0, 0, 0, 0, 0};
            GetScrollInfo(window_, SB_VERT, &info);
            switch (LOWORD(wparam)) {
                case SB_LINEUP: scroll_to(scroll_ - int(s(40))); break;
                case SB_LINEDOWN: scroll_to(scroll_ + int(s(40))); break;
                case SB_PAGEUP: scroll_to(scroll_ - int(info.nPage)); break;
                case SB_PAGEDOWN: scroll_to(scroll_ + int(info.nPage)); break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: scroll_to(info.nTrackPos); break;
            }
            return 0;
        }
        case WM_CLOSE: DestroyWindow(window_); return 0;
        case WM_DESTROY: {
            model_.cancel_pairing();
            leave_page();
            WINDOWPLACEMENT place{};
            place.length = sizeof place;
            if (GetWindowPlacement(window_, &place)) {
                if (place.showCmd == SW_SHOWMINIMIZED) place.showCmd = SW_SHOWNORMAL;
                last_ = place;
            }
            end_drops(window_, std::exchange(drops_, nullptr));
            drop_style();
            hits_.clear();
            targets_.clear();
            page_ = Page::Main;
            scroll_ = 0;
            hover_.clear();
            pressed_.clear();
            focus_.clear();
            confirming_.clear();
            window_ = nullptr;
            OleUninitialize();
            return 0;
        }
    }
    return DefWindowProcW(window_, message, wparam, lparam);
}

bool Window::take(const MSG& message) {
    if (!window_ || message.message != WM_KEYDOWN || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    const bool control = GetKeyState(VK_CONTROL) < 0;
    switch (message.wParam) {
        case VK_TAB: move_focus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); return true;
        case VK_ESCAPE:
            if (model_.pairing) model_.cancel_pairing();
            else if (page_ == Page::Code && model_.preferences.visible) go(Page::Add);
            else if (page_ != Page::Main) go(Page::Main);
            else close();
            return true;
        case VK_RETURN:
            if (page_ == Page::Code && message.hwnd != window_) model_.join(text_of(code_));
            else if (page_ == Page::Join && message.hwnd != window_) join();
            else if (message.hwnd != window_) SetFocus(window_);
            else activate(focus_);
            return true;
        case VK_SPACE:
            if (message.hwnd != window_) return false;
            activate(focus_);
            return true;
        case VK_OEM_COMMA:
            if (!control || model_.pairing) return false;
            go(Page::Settings);
            return true;
    }
    return false;
}

void Window::set_hover(const std::string& id) {
    if (id == hover_) return;
    hover_ = id;
    InvalidateRect(window_, nullptr, FALSE);
}

const Window::Hit* Window::hit(LPARAM lparam) const {
    const float x = float(GET_X_LPARAM(lparam)), y = float(GET_Y_LPARAM(lparam));
    const auto it = std::ranges::find_if(hits_, [&](const Hit& one) { return one.action && one.rect.contains(x, y); });
    return it == hits_.end() ? nullptr : &*it;
}

void Window::activate(const std::string& id) {
    const auto it = std::ranges::find(hits_, id, &Hit::id);
    if (id.empty() || it == hits_.end() || !it->action) return;
    const auto action = it->action;  // It may close the page, and with it this list.
    action();
    refresh();
}

// Text fields come first, then everything that can be clicked, in the order it is drawn.
void Window::move_focus(int step) {
    std::vector<std::string> stops;
    std::vector<HWND> fields;
    for (const HWND edit : {code_, name_})
        if (edit) fields.push_back(edit), stops.push_back("");
    for (const Hit& one : hits_)
        if (one.action) stops.push_back(one.id);
    if (stops.empty()) return;
    const HWND current = GetFocus();
    int at = step > 0 ? -1 : int(stops.size());
    for (size_t i = 0; i < stops.size(); ++i)
        if (i < fields.size() ? fields[i] == current : !focus_.empty() && stops[i] == focus_) at = int(i);
    at = (at + step + int(stops.size())) % int(stops.size());
    keyboard_ = true;
    if (size_t(at) < fields.size()) {
        focus_.clear();
        SetFocus(fields[size_t(at)]);
        SendMessageW(fields[size_t(at)], EM_SETSEL, 0, -1);
    } else {
        SetFocus(window_);
        focus_ = stops[size_t(at)];
        RECT view;
        GetClientRect(window_, &view);
        const Rect rect = std::ranges::find(hits_, focus_, &Hit::id)->rect;
        if (rect.y < 0) scroll_to(scroll_ + int(rect.y - s(kPad)));
        else if (rect.bottom() > float(view.bottom)) scroll_to(scroll_ + int(rect.bottom() - float(view.bottom) + s(kPad)));
    }
    InvalidateRect(window_, nullptr, FALSE);
}

void Window::scroll_to(int position) {
    RECT view;
    GetClientRect(window_, &view);
    position = std::clamp(position, 0, std::max(0, height_ - int(view.bottom)));
    if (position == scroll_) return;
    scroll_ = position;
    InvalidateRect(window_, nullptr, FALSE);
}

// Drawing

void Window::paint(HDC target) {
    // The scroll bar comes and goes with the height, which changes the width: at most one more round.
    for (int round = 0; round < 2; ++round) {
        RECT view;
        GetClientRect(window_, &view);
        if (view.right <= 0 || view.bottom <= 0) return;
        Canvas canvas(view.right, view.bottom);
        canvas_ = &canvas;
        hits_.clear();
        targets_.clear();
        light(canvas, view.right, view.bottom, !over_.empty() || std::ranges::contains(model_.rows, TransferRow::Status::Active, &TransferRow::status));
        const float width = std::min(float(view.right) - 2 * s(kPad), s(640));
        left_ = std::round((float(view.right) - width) / 2);
        right_ = left_ + width;
        y_ = s(kGap) - float(scroll_);
        const bool asking = model_.pairing.has_value();
        for (const HWND edit : {code_, name_})
            if (edit) ShowWindow(edit, asking ? SW_HIDE : SW_SHOWNA);
        if (asking) compare_page();
        else if (page_ == Page::Add) add_page();
        else if (page_ == Page::Code) code_page();
        else if (page_ == Page::Join) join_page();
        else if (page_ == Page::Settings) settings_page();
        else main_page();
        canvas_ = nullptr;

        height_ = int(y_ + float(scroll_) + s(kPad - kGap));
        const int most = std::max(0, height_ - int(view.bottom));
        SCROLLINFO info{sizeof info, SIF_RANGE | SIF_PAGE | SIF_POS, 0, height_ - 1, UINT(view.bottom), std::min(scroll_, most), 0};
        SetScrollInfo(window_, SB_VERT, &info, TRUE);
        RECT now;
        GetClientRect(window_, &now);
        if (round == 0 && (now.right != view.right || scroll_ > most)) {
            scroll_ = std::min(scroll_, most);
            continue;
        }
        BitBlt(target, 0, 0, view.right, view.bottom, canvas.dc(), 0, 0, SRCCOPY);
        return;
    }
}

// beam's light from above, as on the page. It gets brighter while files are held over the window or on their way.
void Window::light(Canvas& canvas, int width, int height, bool bright) {
    if (width != light_width_ || height != light_height_ || bright != light_bright_ || light_.empty()) {
        light_width_ = width, light_height_ = height, light_bright_ = bright;
        light_.resize(size_t(width) * size_t(height));
        const float source = -s(110), reach = float(height) * 0.95f, strength = bright ? 0.26f : 0.17f;
        uint32_t noise = 1;
        for (int y = 0; y < height; ++y) {
            const float down = std::max(0.0f, 1 - float(y) / reach), fade = down * std::sqrt(down) * strength;
            const float cone = (float(y) - source) * 0.62f;
            for (int x = 0; x < width; ++x) {
                const float off = std::min(1.0f, std::abs(float(x) - float(width) / 2) / cone);
                const float round = 1 - off * off, power = fade * round * round;
                noise = noise * 1664525 + 1013904223;
                const float grain = float(noise >> 24) / 255;  // Hides the steps between so few dark tones.
                const auto tone = [&](float base, float lit) { return DWORD(base + (lit - base) * power + grain); };
                light_[size_t(y) * size_t(width) + size_t(x)] = tone(11, 255) << 16 | tone(11, 208) << 8 | tone(10, 182);
            }
        }
    }
    if (canvas.pixels()) std::ranges::copy(light_, canvas.pixels());
}

void Window::panel(const std::string& id, Rect rect) {
    canvas_->fill(rect, kInk, 0.72f);
    canvas_->outline(rect, !id.empty() && id == hover_ ? kLineStrong : kLine, s(1));
    if (!id.empty()) focus_ring(id, rect);
}

void Window::focus_ring(const std::string& id, Rect rect) {
    if (keyboard_ && id == focus_) canvas_->outline(rect.inset(-s(3)), kSignal, s(2));
}

float Window::button(float right, float y, const std::string& id, const std::string& text, std::function<void()> action, Look look, bool enabled) {
    const std::wstring label = to_wide(text);
    const float width = float(canvas_->measure(label, fonts_.body).cx) + s(28);
    const Rect rect{right - width, y, width, s(34)};
    const bool hot = enabled && id == hover_, down = hot && id == pressed_, primary = look == Look::Primary && enabled;
    canvas_->fill(rect, primary ? kSignal : kInk);
    if (down) canvas_->fill(rect, primary ? kInk : kPaper, 0.12f);
    canvas_->outline(rect, hot ? kPaper : primary || look == Look::Danger ? kSignal : enabled ? kLineStrong : kLine, s(1));
    focus_ring(id, rect);
    canvas_->text(rect, label, fonts_.body, primary ? kInk : look == Look::Danger ? kSignal : enabled ? kPaper : kMuted, DT_CENTER);
    if (enabled) hits_.push_back({rect, id, std::move(action), {}});
    return rect.x;
}

float Window::icon_button(float right, float y, const std::string& id, wchar_t icon, std::function<void()> action) {
    const Rect rect{right - s(36), y, s(36), s(36)};
    focus_ring(id, rect);
    canvas_->text(rect, std::wstring(1, icon), fonts_.icon, id == pressed_ ? kSignal : id == hover_ ? kPaper : kMuted, DT_CENTER);
    hits_.push_back({rect, id, std::move(action), {}});
    return rect.x;
}

void Window::progress(Rect rect, double fraction) {
    canvas_->fill(rect, kLine);
    rect.w = std::max(s(2), rect.w * float(std::clamp(fraction, 0.0, 1.0)));
    canvas_->fill(rect, kSignal);
}

void Window::heading(const std::string& text, bool back) {
    float x = left_;
    if (back) {
        icon_button(left_ + s(26), y_, "back", kBack, [this] {
            if (model_.pairing) model_.cancel_pairing();
            else go(page_ == Page::Code && model_.preferences.visible ? Page::Add : Page::Main);
        });
        x += s(36);
    }
    canvas_->text({x, y_, right_ - x, s(36)}, to_wide(text), fonts_.title, kPaper);
    y_ += s(36 + kGap);
}

void Window::paragraph(const std::string& text, HFONT font, COLORREF color, float gap) {
    y_ += canvas_->text({left_, y_, right_ - left_, s(2000)}, to_wide(text), font, color, DT_LEFT, true) + s(gap);
}

void Window::menu_at(Rect rect, std::vector<MenuItem> items) {
    POINT at{LONG(rect.right()), LONG(rect.bottom() + s(4))};
    ClientToScreen(window_, &at);
    show_menu(window_, at, items, TPM_RIGHTALIGN);
}

// Main page

void Window::main_page() {
    const std::wstring name = to_wide(model_.preferences.name);
    SetTextCharacterExtra(canvas_->dc(), int(s(1)));
    canvas_->text({left_, y_, s(300), s(36)}, name, fonts_.mono, kMuted);
    canvas_->text({left_ + float(canvas_->measure(name, fonts_.mono).cx) + s(8 + float(name.size())), y_, s(200), s(36)}, model_.reachable ? L"/ ready" : L"/ connecting", fonts_.mono,
                  model_.reachable ? kSignal : kMuted);
    SetTextCharacterExtra(canvas_->dc(), 0);
    float x = icon_button(right_, y_, "settings", kSettings, [this] { go(Page::Settings); });
    x = icon_button(x - s(4), y_, "add", kAdd, [this] { go(model_.preferences.visible ? Page::Add : Page::Code); });
    icon_button(x - s(4), y_, "folder", kFolder, [this] { shell::open_folder(model_.folder()); });
    y_ += s(36);
    canvas_->text({left_, y_, right_ - left_, s(54)}, L"beam", fonts_.sign, kPaper, DT_CENTER);
    y_ += s(54 + 20);
    if (!model_.problem.empty()) paragraph(model_.problem, fonts_.body, kSignal);

    if (!model_.new_version.empty()) update_card();
    if (model_.peers.empty()) {
        const Rect card{left_, y_, right_ - left_, s(64)};
        panel("", card);
        canvas_->text({card.x + s(16), card.y + s(12), card.w - s(150), s(20)}, L"No other PC yet", fonts_.strong, kPaper);
        canvas_->text({card.x + s(16), card.y + s(33), card.w - s(150), s(18)}, L"Open beam on your other PC, then add it here.", fonts_.caption, kMuted);
        button(card.right() - s(14), card.y + s(15), "first", "Add a PC", [this] { go(model_.preferences.visible ? Page::Add : Page::Code); }, Look::Primary);
        y_ += card.h + s(10);
    }
    for (const Peer& peer : model_.peers)
        drop_card("pc " + to_code(peer.key), kPc, peer.name, pc_hint(peer), "Drop to send", shell::Request::Kind::Send, &peer);
    drop_card("link", kLink, "Anyone, with a link", "Drop files here to get a download link", "Drop to make a link", shell::Request::Kind::Link, nullptr);

    const auto section = [this](const wchar_t* title) {
        y_ += s(12);
        canvas_->text({left_ + s(2), y_, s(200), s(32)}, title, fonts_.strong, kPaper);
    };
    if (!model_.links.empty()) {
        section(L"Links");
        y_ += s(34);
        for (const LinkRow& row : model_.links) link_row(row);
    }
    folder_section();
    if (!model_.rows.empty()) {
        section(L"Transfers");
        button(right_, y_, "clear", "Clear", [this] { model_.clear_finished(); });
        y_ += s(38);
        for (const TransferRow& row : model_.rows) transfer_row(row);
    }
}

std::string Window::pc_hint(const Peer& peer) const {
    if (!peer.clipboard) return "Drop files or folders here";
    const auto it = model_.clips.find(peer.key);
    switch (it == model_.clips.end() ? ClipState::Connecting : it->second) {
        case ClipState::Shared: return "Drop files here. Clipboard shared";
        case ClipState::OffThere: return "Clipboard: turn it on there too";
        case ClipState::Offline: return "Clipboard: not reached. The next copy tries again";
        case ClipState::Connecting: break;
    }
    return "Clipboard: connecting";
}

void Window::drop_card(const std::string& id, wchar_t icon, const std::string& title, const std::string& hint, const std::string& over,
                       shell::Request::Kind kind, const Peer* peer) {
    const Rect card{left_, y_, right_ - left_, s(76)};
    const bool target = over_ == id, removing = confirming_ == id;
    canvas_->fill(card, kInk, 0.6f);
    if (dragging_) canvas_->fill(card, kSignal, target ? 0.22f : 0.05f);
    canvas_->outline(card, dragging_ ? kSignal : kLineStrong, s(target ? 2 : 1), s(4));
    canvas_->text({card.x + s(8), card.y, s(44), card.h}, std::wstring(1, icon), fonts_.big_icon, dragging_ ? kSignal : kMuted, DT_CENTER);
    const float middle = card.y + s(21);
    float x;
    if (removing) {
        x = button(card.right() - s(14), middle, id + " keep", "Keep", [this] { confirming_.clear(); });
        x = button(x - s(8), middle, id + " remove", "Remove", [this, name = title] {
            confirming_.clear();
            model_.unpair(name);
        }, Look::Danger);
    } else {
        const std::string name = kind == shell::Request::Kind::Send ? title : "";
        const auto items = [this, kind, name, id, peer = peer != nullptr, key = peer ? peer->key : Key{}, ssh = peer && peer->ssh, clipboard = peer && peer->clipboard] {
            std::vector<MenuItem> list = {{L"Files…", [this, kind, name] { model_.choose(kind, name, false, window_); }},
                                          {L"Folder…", [this, kind, name] { model_.choose(kind, name, true, window_); }}};
            if (peer) {
                list.push_back({});
                list.push_back({L"Share the clipboard", [this, key, clipboard] { model_.set_clipboard(key, !clipboard); }, clipboard});
                list.push_back({L"Let it use SSH here", [this, key, ssh] { model_.set_ssh(key, !ssh); }, ssh});
                list.push_back({L"Remove this PC…", [this, id] {
                    confirming_ = id;
                    refresh();
                }});
            }
            return list;
        };
        const Rect place{card.right() - s(120), middle, s(120 - 14), s(34)};
        x = button(card.right() - s(14), middle, id + " choose", "Choose", [this, items, place] { menu_at(place, items()); }, peer ? Look::Primary : Look::Plain);
        if (peer) hits_.push_back({card, id, {}, [this, items](POINT at) { show_menu(window_, at, items()); }});
    }
    const float text = card.x + s(58), width = x - s(12) - text;
    canvas_->text({text, card.y + s(15), width, s(23)}, to_wide(title), fonts_.strong, kPaper);
    canvas_->text({text, card.y + s(40), width, s(19)}, to_wide(removing ? "Remove this PC?" : dragging_ ? over : hint),
                  fonts_.caption, target ? kPaper : kMuted);
    targets_.push_back({card, id, peer ? "Send to " + title : "Make a download link", [this, kind, key = peer ? peer->key : Key{}](std::vector<std::string> paths) {
        if (kind == shell::Request::Kind::Send) model_.send(key, std::move(paths));
        else model_.share(std::move(paths));
    }});
    y_ += card.h + s(10);
}

void Window::link_row(const LinkRow& row) {
    using Status = ShareState::Status;
    using State = ShareState::Receiver::State;
    const std::string id = "link " + std::to_string(row.id);
    const bool downloading = std::ranges::contains(row.state.receivers, State::Receiving, &ShareState::Receiver::state);
    const bool asking = confirming_ == id && downloading;
    canvas_->text({left_ + s(8), y_, s(44), s(40)}, std::wstring(1, kLink), fonts_.icon, kMuted, DT_CENTER);
    float x = right_;
    if (asking) x = button(x, y_ + s(4), id + " keep", "Keep", [this] { confirming_.clear(); }) - s(8);
    x = button(x, y_ + s(4), id + " stop", "Stop", [this, id, downloading, asking, link = row.id] {
        if (downloading && !asking) {
            confirming_ = id;
        } else {
            confirming_.clear();
            model_.stop_sharing(link);
        }
    }, asking ? Look::Danger : Look::Plain);
    if (!asking)
        x = button(x - s(8), y_ + s(4), id + " copy", copied_ == id ? "Copied" : "Copy", [this, id, url = row.url] {
            model_.copy(url);
            copied_ = id;
        });
    const float text = left_ + s(58), width = x - s(12) - text;
    canvas_->text({text, y_, width, s(20)}, to_wide(row.title), fonts_.body, kPaper);
    const std::string state = asking                            ? "Someone is still downloading. Stop?"
                              : row.state.status == Status::Connecting ? row.contents + ". Connecting..."
                              : row.state.status == Status::Refused    ? "The server refused this link. Stop it and make a new one."
                              : row.state.receivers.empty()            ? row.contents + ". Works while beam runs, until you press Stop."
                                                                       : row.contents;
    y_ += s(21);
    y_ += std::max(s(18), canvas_->text({text, y_, width, s(200)}, to_wide(state), fonts_.caption, kMuted, DT_LEFT, true));
    for (const ShareState::Receiver& receiver : row.state.receivers) {
        if (receiver.state == State::Receiving) {
            progress({text, y_ + s(6), right_ - text, s(4)}, receiver.total ? double(receiver.written) / double(receiver.total) : 1);
            y_ += s(12);
        }
        y_ += canvas_->text({text, y_ + s(2), right_ - text, s(200)}, to_wide("Receiver " + std::to_string(receiver.number) + ": " + percent_text(receiver)),
                            fonts_.caption, receiver.state == State::Failed ? kSignal : kMuted, DT_LEFT, true) + s(2);
    }
    y_ += s(12);
}

namespace {

std::string files_text(uint64_t files, uint64_t size) {
    return (files == 1 ? std::string("1 file") : std::to_string(files) + " files") + ", " + size_text(double(size));
}

std::string folder_text(const FolderRow& row) {
    using Status = FolderState::Status;
    const FolderState& state = row.state;
    if (!row.folder.on) return "Off";
    switch (state.status) {
        case Status::Starting: return row.folder.mine ? "Looking at the files..." : "Connecting...";
        case Status::Waiting: return state.problem.empty() ? "The other PC is off, or does not share it now" : state.problem + ". Update both.";
        case Status::Copying: return files_text(state.left, state.left_size) + " left" + (state.speed > 0 ? ", " + size_text(state.speed) + "/s" : "") + (state.seconds_left ? ", " + time_left_text(state.seconds_left) : "");
        case Status::Problem: return state.problem;
        case Status::Ready: break;
    }
    std::string text = files_text(state.files, state.size);
    if (row.folder.mine) text += state.readers == 0 ? ". Nobody is connected" : state.readers == 1 ? ". 1 PC is connected" : ". " + std::to_string(state.readers) + " PCs are connected";
    else if (state.failed) text = std::to_string(state.failed) + " of " + files_text(state.files, state.size) + " not copied. If they are open, close them and use Sync.";
    else text = "Up to date. " + text;
    return state.problem.empty() ? text : text + ". " + state.problem;
}

std::string sending_text(const FolderState::Sending& file) {
    return "Sending" + (file.speed > 0 ? " at " + size_text(file.speed) + "/s" : "...") + (file.seconds_left ? ", " + time_left_text(file.seconds_left) : "");
}

std::string sent_file_text(const FolderState::Sending& file, uint64_t files) {
    return (file.place ? "File " + std::to_string(file.place) + " of " + std::to_string(files) + ", " : std::string()) + size_text(double(file.done)) + " of " +
           size_text(double(file.size)) + ": " + file.name.substr(file.name.rfind('/') + 1);
}

}  // namespace

void Window::folder_section() {
    y_ += s(12);
    canvas_->text({left_ + s(2), y_, s(200), s(32)}, L"Shared folders", fonts_.strong, kPaper);
    const float x = button(right_, y_, "share folder", "Share a folder", [this] { model_.choose(shell::Request::Kind::ShareFolder, "", true, window_); });
    button(x - s(8), y_, "join folder", "Join one", [this] { go(Page::Join); });
    y_ += s(40);
    if (model_.folders.empty()) paragraph("Others get a copy that follows yours. They cannot change your files.", fonts_.caption, kMuted);
    for (const FolderRow& row : model_.folders) folder_row(row);
}

void Window::folder_row(const FolderRow& row) {
    const SharedFolder& folder = row.folder;
    const Key key = folder.code.key;
    const std::string id = "shared " + to_code(key), path = to_utf8(folder.path.native());
    const bool removing = confirming_ == id + " remove", renewing = confirming_ == id + " renew";
    const float top = y_;
    canvas_->text({left_ + s(8), y_, s(44), s(40)}, std::wstring(1, kFolder), fonts_.icon, folder.on ? kPaper : kMuted, DT_CENTER);
    float x = right_;
    if (removing || renewing) {
        x = button(x, y_ + s(4), id + " keep", removing ? "Keep" : "Cancel", [this] { confirming_.clear(); });
        x = button(x - s(8), y_ + s(4), id + " yes", removing ? "Remove" : "New code", [this, key, id, removing] {
            confirming_.clear();
            if (removing) return model_.remove_folder(key);
            model_.renew_folder(key);
        }, Look::Danger);
    } else {
        const Rect track{right_ - s(40), y_ + s(11), s(40), s(20)};
        draw_switch(track, folder.on);
        focus_ring(id + " switch", track);
        hits_.push_back({track, id + " switch", [this, key, on = folder.on] { model_.switch_folder(key, !on); }, {}});
        const Rect more{track.x - s(8 + 36), y_ + s(3), s(36), s(36)};
        const auto items = [this, key, id, path, mine = folder.mine, on = folder.on] {
            std::vector<MenuItem> list = {{L"Open the folder", [path] { shell::open_folder(path); }}};
            if (on) list.push_back({L"Sync now", [this, key] { model_.sync_folder(key); }});
            list.push_back({});
            const auto ask = [this](const std::string& what) {
                confirming_ = what;
                refresh();
            };
            if (mine) list.push_back({L"New code…", [ask, id] { ask(id + " renew"); }});
            list.push_back({mine ? L"Stop sharing…" : L"Remove…", [ask, id] { ask(id + " remove"); }});
            return list;
        };
        x = icon_button(more.right(), more.y, id + " more", kMore, [this, more, items] { menu_at(more, items()); });
        if (folder.mine)
            x = button(x - s(4), y_ + s(4), id + " copy", copied_ == id ? "Copied" : "Copy code", [this, id, code = to_text(folder.code)] {
                model_.copy(code);
                copied_ = id;
            });
        hits_.push_back({{left_, y_, right_ - left_, s(44)}, id, {}, [this, items](POINT at) { show_menu(window_, at, items()); }});
    }
    const float text = left_ + s(58), width = x - s(12) - text;
    canvas_->text({text, y_, width, s(20)}, to_wide(folder.code.name + (folder.mine ? "" : " (copy)")), fonts_.body, folder.on ? kPaper : kMuted);
    y_ += s(21);
    const std::string state = removing   ? (folder.mine ? "Stop sharing? Copies others have stay with them." : "Stop following it? The files stay here.")
                              : renewing ? "The old code stops working for everybody."
                                         : folder_text(row);
    const bool wrong = folder.on && (row.state.status == FolderState::Status::Problem || row.state.failed);
    y_ += std::max(s(18), canvas_->text({text, y_, width, s(200)}, to_wide(state), fonts_.caption, wrong ? kSignal : kMuted, DT_LEFT, true));
    if (folder.on && !removing && !renewing) {
        if (row.state.status == FolderState::Status::Copying && row.state.size > 0) {
            progress({text, y_ + s(6), right_ - text, s(4)}, 1 - double(row.state.left_size) / double(row.state.size));
            y_ += s(12);
        }
        for (const FolderState::Sending& file : row.state.sending) {
            canvas_->text({text, y_, right_ - text, s(18)}, to_wide(sending_text(file)), fonts_.caption, kPaper);
            progress({text, y_ + s(23), right_ - text, s(4)}, file.size ? double(file.done) / double(file.size) : 1);
            canvas_->text({text, y_ + s(31), right_ - text, s(18)}, to_wide(sent_file_text(file, row.state.files)), fonts_.caption, kMuted);
            y_ += s(52);
        }
    }
    y_ = std::max(y_, top + s(42)) + s(12);
}

void Window::transfer_row(const TransferRow& row) {
    using Status = TransferRow::Status;
    const std::string id = "transfer " + std::to_string(row.id);
    const bool ended = row.status == Status::Done || row.status == Status::Failed;
    const wchar_t icon = row.status == Status::Done ? kDone : row.status == Status::Failed ? kWarning : row.incoming ? kIncoming : kOutgoing;
    canvas_->text({left_ + s(8), y_, s(44), s(40)}, std::wstring(1, icon), fonts_.icon,
                  row.status == Status::Done ? kPaper : row.status == Status::Failed ? kSignal : kMuted, DT_CENTER);
    float x = right_;
    if (!row.stored.empty() && ended) x = button(x, y_ + s(4), id + " show", "Show", [path = row.stored] { shell::show_in_folder(path); }) - s(12);
    if (!row.incoming && !ended) x = button(x, y_ + s(4), id + " cancel", "Cancel", [this, transfer = row.id] { model_.cancel(transfer); }) - s(12);
    if (row.status == Status::Done && model_.can_verify(row.id)) x = button(x, y_ + s(4), id + " verify", "Verify", [this, transfer = row.id] { model_.verify(transfer); }) - s(12);
    const float text = left_ + s(58), width = x - text;
    const std::string title = (row.title.empty() ? "Files" : row.title) + (row.incoming ? " from " : " to ") + model_.peer_name(row.peer);
    canvas_->text({text, y_, width, s(20)}, to_wide(title), fonts_.body, kPaper);
    y_ += s(21);
    if (row.status == Status::Active) {
        progress({text, y_ + s(4), width, s(4)}, row.fraction);
        y_ += s(11);
    }
    y_ += std::max(s(18), canvas_->text({text, y_, width, s(200)}, to_wide(row.detail), fonts_.caption, kMuted, DT_LEFT, true)) + s(12);
}

// Pairing

void Window::add_page() {
    heading("Add a PC", true);
    if (model_.nearby.empty()) paragraph("Looking for PCs on this network. Open beam on the other PC.", fonts_.body, kMuted);
    for (const Peer& peer : model_.nearby) {
        const Rect card{left_, y_, right_ - left_, s(56)};
        panel("", card);
        canvas_->text({card.x + s(8), card.y, s(44), card.h}, std::wstring(1, kPc), fonts_.big_icon, kMuted, DT_CENTER);
        const float x = button(card.right() - s(14), card.y + s(11), "add " + to_code(peer.key), "Add", [this, peer] { model_.start_pairing(peer); });
        canvas_->text({card.x + s(58), card.y, x - card.x - s(70), card.h}, to_wide(peer.name), fonts_.strong, kPaper);
        y_ += card.h + s(10);
    }
    y_ += s(8);
    paragraph("Is it on another network?", fonts_.caption, kMuted, 6);
    const std::string text = "Use a code…";
    button(left_ + float(canvas_->measure(to_wide(text), fonts_.body).cx) + s(28), y_, "code", text, [this] { go(Page::Code); });
    y_ += s(32 + kGap);
}

void Window::compare_page() {
    const Pairing& pairing = *model_.pairing;
    const std::string& name = pairing.peer.name;
    heading(pairing.incoming ? name + " wants to pair" : "Add " + name, false);
    if (pairing.by_code) {
        paragraph("It used the code of this PC. Once you allow it, the two can send each other files.", fonts_.body, kPaper, 20);
        const float x = button(right_, y_, "allow", "Allow", [this] {
            model_.confirm_pairing();
            go(Page::Main);
        }, Look::Primary);
        button(x - s(8), y_, "not", "Don't allow", [this] { model_.cancel_pairing(); });
        y_ += s(32 + kGap);
        return;
    }
    paragraph(pairing.incoming ? "Does " + name + " show the same number?" : "Look at " + name + ". Does it show the same number?", fonts_.body, kPaper);
    canvas_->text({left_, y_, right_ - left_, s(60)}, to_wide(pairing.number), fonts_.number, kPaper, DT_CENTER);
    y_ += s(60 + kGap);
    paragraph(pairing.allowed ? name + " has allowed this PC." : "If the numbers differ, or the other PC shows none, do not add it.", fonts_.caption, kMuted, 20);
    const float x = button(right_, y_, "same", "Same number", [this] {
        model_.confirm_pairing();
        go(Page::Main);
    }, Look::Primary, !pairing.number.empty());
    button(x - s(8), y_, "not", pairing.incoming ? "Don't allow" : "Cancel", [this] { model_.cancel_pairing(); });
    y_ += s(32 + kGap);
}

void Window::join_page() {
    heading("Join a shared folder", true);
    paragraph("You get a copy that follows the owner's folder. Files you change here are kept under another name when the owner's version changes.",
              fonts_.body, kMuted, 16);
    paragraph("Its code, from the owner", fonts_.strong, kPaper, 6);
    field(code_, {left_, y_, right_ - left_, s(34)});
    y_ += s(34 + 14);
    if (!field_problem_.empty()) paragraph(field_problem_, fonts_.body, kSignal);
    paragraph("Only join folders of people you trust: they decide which files arrive here.", fonts_.caption, kMuted, 16);
    button(right_, y_, "join", "Choose where…", [this] { join(); }, Look::Primary, GetWindowTextLengthW(code_) > 0);
    y_ += s(32 + kGap);
}

// The folder that is chosen next comes back as a request.
void Window::join() {
    std::string code = text_of(code_);
    code.erase(0, code.find_first_not_of(" \t\r\n"));
    code.erase(code.find_last_not_of(" \t\r\n") + 1);
    if (!folder_code(code)) {
        field_problem_ = "That is not the code of a shared folder.";
        return refresh();
    }
    go(Page::Main);
    model_.choose(shell::Request::Kind::CopyFolder, code, true, window_);
}

void Window::field(HWND edit, Rect rect) {
    canvas_->fill(rect, kField);
    canvas_->outline(rect, GetFocus() == edit ? kSignal : kLine, s(1));
    const float line = s(20);
    const RECT place = Rect{rect.x + s(10), rect.y + (rect.h - line) / 2, rect.w - s(20), line}.pixels();
    RECT now;
    GetWindowRect(edit, &now);
    MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&now), 2);
    if (!EqualRect(&now, &place))
        SetWindowPos(edit, nullptr, place.left, place.top, place.right - place.left, place.bottom - place.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

void Window::code_page() {
    heading("Add a PC with a code", true);
    paragraph("Type one PC's code on the other one. It does not matter which.", fonts_.body, kMuted, 16);
    paragraph("This PC's code", fonts_.strong, kPaper, 4);
    const bool ready = !model_.code.empty();
    const float x = button(right_, y_ + s(8), "copy", copied_ == model_.code && ready ? "Copied" : "Copy", [this] {
        model_.copy(model_.code);
        copied_ = model_.code;
    }, Look::Plain, ready);
    canvas_->text({left_, y_, x - left_ - s(12), s(50)}, ready ? to_wide(model_.code) : L"Getting a code…", ready ? fonts_.number : fonts_.body,
                  ready ? kPaper : kMuted);
    y_ += s(50 + 6);
    paragraph("It works once, and only while this page is open. This PC then asks you.", fonts_.caption, kMuted, 22);
    paragraph("Or the other PC's code", fonts_.strong, kPaper, 6);
    field(code_, {left_, y_, right_ - left_, s(34)});
    y_ += s(34 + 14);
    if (!model_.join_problem.empty()) paragraph(model_.join_problem, fonts_.body, kSignal);
    const bool joining = !model_.join_status.empty();
    if (joining) {
        const float left = button(right_, y_, "stop", "Cancel", [this] { model_.stop_joining(); });
        canvas_->text({left_, y_, left - left_ - s(12), s(34)}, to_wide(model_.join_status), fonts_.body, kPaper);
    } else {
        button(right_, y_, "pair", "Add", [this] { model_.join(text_of(code_)); }, Look::Primary, GetWindowTextLengthW(code_) > 0);
    }
    y_ += s(32 + kGap);
}

// Settings

void Window::draw_switch(Rect track, bool on) {
    if (on) canvas_->fill(track, kSignal);
    else canvas_->outline(track, kLineStrong, s(1));
    const float knob = s(12), inside = s(4);
    canvas_->fill({on ? track.right() - inside - knob : track.x + inside, track.y + inside, knob, knob}, on ? kInk : kMuted);
}

void Window::toggle(const std::string& id, const std::string& title, const std::string& detail, bool on, std::function<void(bool)> set) {
    const Rect card{left_, y_, right_ - left_, s(detail.empty() ? 48 : 60)};
    panel(id, card);
    const Rect track{card.right() - s(16 + 40), card.y + (card.h - s(20)) / 2, s(40), s(20)};
    draw_switch(track, on);
    const float width = track.x - card.x - s(32);
    if (detail.empty()) {
        canvas_->text({card.x + s(16), card.y, width, card.h}, to_wide(title), fonts_.body, kPaper);
    } else {
        canvas_->text({card.x + s(16), card.y + s(10), width, s(20)}, to_wide(title), fonts_.body, kPaper);
        canvas_->text({card.x + s(16), card.y + s(31), width, s(18)}, to_wide(detail), fonts_.caption, kMuted);
    }
    hits_.push_back({card, id, [on, set = std::move(set)] { set(!on); }, {}});
    y_ += card.h + s(6);
}

void Window::folder_row(const std::string& id, const std::string& title, const Peer* peer, const std::filesystem::path& folder) {
    const bool own = peer ? !folder.empty() : folder != default_folder();
    const auto name = [](const std::filesystem::path& path) { return path.has_filename() ? path.filename().wstring() : path.wstring(); };
    const std::wstring standard = peer ? L"Default folder" : L"Downloads\\beam";
    const Rect card{left_, y_, right_ - left_, s(48)};
    panel(id, card);
    canvas_->text({card.right() - s(40), card.y, s(28), card.h}, std::wstring(1, kDown), fonts_.small_icon, kMuted, DT_CENTER);
    const std::wstring value = own ? name(folder) : standard;
    const float width = std::min(card.w / 2, float(canvas_->measure(value, fonts_.body).cx) + s(4));
    canvas_->text({card.right() - s(44) - width, card.y, width, card.h}, value, fonts_.body, kMuted, DT_RIGHT);
    canvas_->text({card.x + s(16), card.y, card.w - width - s(76), card.h}, to_wide(title), fonts_.body, kPaper);
    const std::string code = peer ? to_code(peer->key) : "";
    hits_.push_back({card, id, [this, card, own, standard, chosen = own ? folder.wstring() : L"", code] {
        std::vector<MenuItem> items = {{standard, [this, code] {
            if (code.empty()) model_.set_folder(default_folder());
            else model_.set_peer_folder(*from_code(code), {});
        }, !own}};
        if (own) items.push_back({chosen, {}, true});
        items.push_back({});
        items.push_back({L"Other…", [this, code] { model_.choose(shell::Request::Kind::Folder, code, true, window_); }});
        menu_at(card, std::move(items));
    }, {}});
    y_ += card.h + s(6);
}

void Window::update_card() {
    const bool ready = !model_.new_version.empty();
    const Rect card{left_, y_, right_ - left_, s(60)};
    panel("", card);
    const std::string title = ready ? "beam " + model_.new_version + " is installed" : "beam " BEAM_VERSION;
    const std::string detail = ready ? "Restart beam to use it. Open links will end" : model_.update_status;
    const float top = card.y + s(13), right = card.right() - s(14);
    const float x = ready ? button(right, top, "restart", "Restart beam", [this] {
        model_.restart = true;
        PostQuitMessage(0);
    }, Look::Primary) : button(right, top, "update", "Check now", [this] { model_.look_for_update(); });
    const float width = x - card.x - s(28);
    canvas_->text({card.x + s(16), card.y + s(detail.empty() ? 20 : 10), width, s(20)}, to_wide(title), fonts_.body, kPaper);
    canvas_->text({card.x + s(16), card.y + s(31), width, s(18)}, to_wide(detail), fonts_.caption, kMuted);
    y_ += card.h + s(6);
}

void Window::settings_page() {
    const Preferences& now = model_.preferences;
    heading("Settings", true);
    const auto section = [this](const std::string& title) {
        y_ += s(6);
        paragraph(title, fonts_.strong, kPaper, 6);
    };
    if (!model_.problem.empty()) paragraph(model_.problem, fonts_.body, kSignal);

    section("This PC");
    const Rect card{left_, y_, right_ - left_, s(60)};
    panel("", card);
    const float width = std::min(s(220), card.w / 2);
    field(name_, {card.right() - s(14) - width, card.y + s(13), width, s(34)});
    canvas_->text({card.x + s(16), card.y + s(10), card.w - width - s(40), s(20)}, L"Name", fonts_.body, kPaper);
    canvas_->text({card.x + s(16), card.y + s(31), card.w - width - s(40), s(18)},
                  to_wide(field_problem_.empty() ? "Shown to a PC that adds this one" : field_problem_), fonts_.caption,
                  field_problem_.empty() ? kMuted : kSignal);
    y_ += card.h + s(6);
    toggle("visible", "Visible on the local network", now.visible ? "Other PCs here can find this one to pair" : "PCs can still pair with a code", now.visible,
           [this](bool on) { model_.set_visible(on); });
    toggle("sign-in", "Start at sign-in", "", now.at_sign_in, [this](bool on) { model_.set_at_sign_in(on); });
    toggle("registered", "In the Start menu", "Windows' search finds beam, and its list of apps can uninstall it", now.registered,
           [this](bool on) { model_.set_registered(on); });
    toggle("menu", "Beam in the right-click menu", "Your PCs and links, for files and folders", now.menu, [this](bool on) { model_.set_menu(on); });

    section("Received files");
    toggle("notify", "Notify when files arrive", "", now.notify, [this](bool on) { model_.set_notify(on); });
    folder_row("default", "Default folder", nullptr, now.folder);
    for (const Peer& peer : model_.peers) folder_row("from " + to_code(peer.key), "From " + peer.name, &peer, peer.folder);

    section("Updates");
    toggle("updates", "Update automatically", "Looks on GitHub at most once a day", now.updates, [this](bool on) { model_.set_updates(on); });
    update_card();
    y_ += s(kGap);
}

}  // namespace beam
