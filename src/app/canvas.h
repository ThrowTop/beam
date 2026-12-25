#pragma once
// A picture in memory with rectangles and Windows' own text. No graphics card, no libraries.

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace beam {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    bool contains(float px, float py) const { return px >= x && px < right() && py >= y && py < bottom(); }
    Rect inset(float by) const { return {x + by, y + by, w - 2 * by, h - 2 * by}; }
    RECT pixels() const { return {LONG(std::lround(x)), LONG(std::lround(y)), LONG(std::lround(right())), LONG(std::lround(bottom()))}; }
};

class Canvas {
public:
    Canvas(int width, int height) : width_(width), height_(height), dc_(CreateCompatibleDC(nullptr)) {
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
        bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels_), nullptr, 0);
        old_ = SelectObject(dc_, bitmap_);
        SetBkMode(dc_, TRANSPARENT);
    }
    ~Canvas() {
        SelectObject(dc_, old_);
        DeleteObject(bitmap_);
        DeleteDC(dc_);
    }
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    HDC dc() const { return dc_; }

    DWORD* pixels() { return pixels_; }  // Row by row, 0x00RRGGBB. Not while text is drawn.

    void fill(Rect r, COLORREF color, float alpha = 1) {
        if (!pixels_) return;
        GdiFlush();
        const RECT box = r.pixels();
        for (int y = std::max(0, int(box.top)); y < std::min(height_, int(box.bottom)); ++y)
            for (int x = std::max(0, int(box.left)); x < std::min(width_, int(box.right)); ++x)
                blend(pixels_[size_t(y) * size_t(width_) + size_t(x)], color, alpha);
    }
    // Inside the edge. `dash`: the length of a dash and of the gap after it; 0 is a solid line.
    void outline(Rect r, COLORREF color, float thickness, float dash = 0, float alpha = 1) {
        const RECT box = r.pixels();
        const float line = std::max(1.0f, std::round(thickness)), left = float(box.left), top = float(box.top);
        const float w = float(box.right) - left, h = float(box.bottom) - top;
        const auto side = [&](bool across, float x, float y, float length) {
            const float step = dash > 0 ? dash : length;
            for (float at = 0; at < length; at += dash > 0 ? 2 * dash : length) {
                const float piece = std::min(step, length - at);
                fill(across ? Rect{x + at, y, piece, line} : Rect{x, y + at, line, piece}, color, alpha);
            }
        };
        side(true, left, top, w);
        side(true, left, top + h - line, w);
        side(false, left, top + line, h - 2 * line);
        side(false, left + w - line, top + line, h - 2 * line);
    }

    // Returns the height. Without `wrap` it is one line, centred vertically and shortened with "...".
    float text(Rect r, const std::wstring& text, HFONT font, COLORREF color, UINT align = DT_LEFT, bool wrap = false) {
        SelectObject(dc_, font);
        SetTextColor(dc_, color);
        RECT box = r.pixels();
        const UINT format = align | DT_NOPREFIX | (wrap ? DT_WORDBREAK : DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        return float(DrawTextW(dc_, text.c_str(), int(text.size()), &box, format));
    }
    SIZE measure(const std::wstring& text, HFONT font, float width = 0) {
        SelectObject(dc_, font);
        RECT box{0, 0, LONG(width), 0};
        DrawTextW(dc_, text.c_str(), int(text.size()), &box, DT_CALCRECT | DT_NOPREFIX | (width > 0 ? DT_WORDBREAK : DT_SINGLELINE));
        return {box.right, box.bottom};
    }

private:
    static void blend(DWORD& pixel, COLORREF color, float cover) {
        const auto mix = [cover](int below, int above) { return DWORD(float(below) + float(above - below) * cover + 0.5f); };
        pixel = mix((pixel >> 16) & 255, GetRValue(color)) << 16 | mix((pixel >> 8) & 255, GetGValue(color)) << 8 |
                mix(pixel & 255, GetBValue(color));
    }

    int width_, height_;
    HDC dc_;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ old_ = nullptr;
    DWORD* pixels_ = nullptr;
};

}  // namespace beam
