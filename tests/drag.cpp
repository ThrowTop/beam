// Drags files onto a window of another program as a file manager does, with Windows' own drag loop, but
// without the mouse: only this process is told that the pointer is somewhere else.
//
//   beam-drag <window handle> <x,y>... [--drop] <path>...
//
// The points are in the window's client pixels; at each one it prints what the window would do with the
// files and whether Windows shows their picture. With --drop they are dropped at the last point.

#include <windows.h>
#include <ole2.h>
#include <shlobj.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

POINT pointer{};
BOOL WINAPI fake_position(POINT* out) { *out = pointer; return TRUE; }
DWORD WINAPI fake_message_position() { return DWORD(MAKELONG(pointer.x, pointer.y)); }
BOOL WINAPI fake_peek(MSG* message, HWND window, UINT first, UINT last, UINT remove) {
    if (!PeekMessageA(message, window, first, last, remove)) return FALSE;
    message->pt = pointer;
    return TRUE;
}

void replace(const char* name, void* with) {
    auto* code = reinterpret_cast<unsigned char*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), name));
    unsigned char jump[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};  // mov rax, with; jmp rax
    std::memcpy(jump + 2, &with, 8);
    DWORD old = 0;
    if (!code || !VirtualProtect(code, sizeof jump, PAGE_EXECUTE_READWRITE, &old)) std::exit(3);
    std::memcpy(code, jump, sizeof jump);
    VirtualProtect(code, sizeof jump, old, &old);
}

// Where the picture of the files is, seen from the pointer.
std::string picture() {
    std::string text = "hidden";
    EnumWindows([](HWND window, LPARAM out) -> BOOL {
        wchar_t name[64]{};
        GetClassNameW(window, name, 64);
        RECT rect{};
        if (std::wstring_view(name) != L"SysDragImage" || !IsWindowVisible(window) || !GetWindowRect(window, &rect)) return TRUE;
        *reinterpret_cast<std::string*>(out) = std::to_string(rect.right - rect.left) + "x" + std::to_string(rect.bottom - rect.top) + " at " +
                                               std::to_string(rect.left - pointer.x) + "," + std::to_string(rect.top - pointer.y);
        return FALSE;
    }, LPARAM(&text));
    return text;
}

class Source final : public IDropSource {
public:
    Source(HWND window, IDataObject* data, std::vector<POINT> points, bool drop) : window_(window), data_(data), points_(std::move(points)), drop_(drop) { move(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        *out = id == IID_IUnknown || id == IID_IDropSource ? this : nullptr;
        return *out ? S_OK : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL, DWORD) override {
        if (GetTickCount64() - since_ < 1200) return S_OK;
        std::printf("%ld,%ld: %s, picture %s\n", points_[at_].x, points_[at_].y, effect_ & DROPEFFECT_COPY ? "copy" : effect_ ? "other" : "refused",
                    picture().c_str());
        std::fflush(stdout);
        if (++at_ < points_.size()) {
            move();
            return S_OK;
        }
        return drop_ ? DRAGDROP_S_DROP : DRAGDROP_S_CANCEL;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD effect) override {
        effect_ = effect;
        // Has the picture drawn again with the window's words, as Explorer does.
        FORMATETC format{CLIPFORMAT(RegisterClipboardFormatW(L"DragWindow")), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium{};
        if (SUCCEEDED(data_->GetData(&format, &medium))) {
            const auto picture = HWND(UINT_PTR(*static_cast<DWORD*>(GlobalLock(medium.hGlobal))));
            GlobalUnlock(medium.hGlobal);
            ReleaseStgMedium(&medium);
            PostMessageW(picture, WM_USER + 3, 0, 0);  // DDWM_UPDATEWINDOW
        }
        return DRAGDROP_S_USEDEFAULTCURSORS;
    }

private:
    void move() {
        pointer = points_[at_];
        ClientToScreen(window_, &pointer);
        since_ = GetTickCount64();
    }
    HWND window_;
    IDataObject* data_;
    std::vector<POINT> points_;
    bool drop_;
    size_t at_ = 0;
    ULONGLONG since_ = 0;
    DWORD effect_ = 0;
};

}  // namespace

int wmain(int count, wchar_t** arguments) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HWND window = count > 3 ? HWND(UINT_PTR(wcstoull(arguments[1], nullptr, 0))) : nullptr;
    std::vector<POINT> points;
    std::vector<PIDLIST_ABSOLUTE> files;
    bool drop = false;
    if (!IsWindow(window) || FAILED(OleInitialize(nullptr))) return 2;
    for (int i = 2; i < count; ++i) {
        POINT point{};
        if (std::wstring_view(arguments[i]) == L"--drop") drop = true;
        else if (files.empty() && swscanf_s(arguments[i], L"%ld,%ld", &point.x, &point.y) == 2) points.push_back(point);
        else if (const auto file = ILCreateFromPathW(arguments[i])) files.push_back(file);
    }
    if (points.empty() || files.empty()) return 2;
    IShellItemArray* items = nullptr;
    IDataObject* data = nullptr;
    if (FAILED(SHCreateShellItemArrayFromIDLists(UINT(files.size()), const_cast<LPCITEMIDLIST*>(files.data()), &items)) ||
        FAILED(items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)))) return 2;
    if (!GetPropW(window, L"OleDropTargetInterface")) std::puts("the window takes no drops");
    for (POINT point : points) {
        ClientToScreen(window, &point);
        if (GetAncestor(WindowFromPoint(point), GA_ROOT) == window) continue;
        std::puts("another window covers a point");
        return 1;
    }
    IDragSourceHelper2* helper = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper)))) {
        helper->SetFlags(DSH_ALLOWDROPDESCRIPTIONTEXT);
        helper->Release();
    }
    replace("GetCursorPos", reinterpret_cast<void*>(fake_position));
    replace("GetPhysicalCursorPos", reinterpret_cast<void*>(fake_position));
    replace("GetMessagePos", reinterpret_cast<void*>(fake_message_position));
    replace("PeekMessageW", reinterpret_cast<void*>(fake_peek));
    Source source(window, data, points, drop);
    // The loop goes on only when the mouse does something: this thread's windows are told that it moved.
    static const DWORD main_thread = GetCurrentThreadId();
    CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD {
        for (;; Sleep(30)) {
            GUITHREADINFO info{};
            info.cbSize = sizeof info;
            if (GetGUIThreadInfo(main_thread, &info) && info.hwndCapture) PostMessageW(info.hwndCapture, WM_MOUSEMOVE, MK_LBUTTON, 0);
        }
    }, nullptr, 0, nullptr));
    DWORD effect = 0;
    const HRESULT result = SHDoDragDrop(nullptr, data, &source, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &effect);
    std::printf("%s, effect %lu\n", result == DRAGDROP_S_DROP ? "dropped" : result == DRAGDROP_S_CANCEL ? "cancelled" : "failed", effect);
    return result == DRAGDROP_S_DROP || result == DRAGDROP_S_CANCEL ? 0 : 1;
}
