#include "drop.h"

#include <ole2.h>
#include <shellapi.h>

#include "files.h"

namespace beam {

namespace {

constexpr FORMATETC kFiles{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};

class DropTarget final : public IDropTarget {
public:
    DropTarget(HWND window, DropHandler handler) : window_(window), handler_(std::move(handler)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (id != IID_IUnknown && id != IID_IDropTarget) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        *out = this;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(InterlockedIncrement(&references_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG left = InterlockedDecrement(&references_);
        if (left == 0) delete this;
        return ULONG(left);
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL at, DWORD* effect) override {
        FORMATETC format = kFiles;
        files_ = data && data->QueryGetData(&format) == S_OK;
        return answer(at, effect);
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL at, DWORD* effect) override { return answer(at, effect); }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        handler_.leave();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL at, DWORD* effect) override {
        answer(at, effect);
        handler_.leave();
        if (*effect == DROPEFFECT_NONE) return S_OK;
        FORMATETC format = kFiles;
        STGMEDIUM medium{};
        std::vector<std::string> paths;
        if (SUCCEEDED(data->GetData(&format, &medium))) {
            const auto list = static_cast<HDROP>(medium.hGlobal);
            const UINT count = DragQueryFileW(list, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < count; ++i) {
                std::wstring path(DragQueryFileW(list, i, nullptr, 0) + 1, L'\0');
                path.resize(DragQueryFileW(list, i, path.data(), UINT(path.size())));
                paths.push_back(to_utf8(path));
            }
            ReleaseStgMedium(&medium);
        }
        if (paths.empty()) *effect = DROPEFFECT_NONE;
        else handler_.drop(client(at), std::move(paths));
        return S_OK;
    }

private:
    POINT client(POINTL at) const {
        POINT point{at.x, at.y};
        ScreenToClient(window_, &point);
        return point;
    }
    HRESULT answer(POINTL at, DWORD* effect) {
        *effect = files_ && handler_.over(client(at)) ? *effect & DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }

    LONG references_ = 1;
    HWND window_;
    DropHandler handler_;
    bool files_ = false;
};

}  // namespace

IDropTarget* accept_drops(HWND window, DropHandler handler) {
    auto* target = new DropTarget(window, std::move(handler));
    RegisterDragDrop(window, target);
    return target;
}

void end_drops(HWND window, IDropTarget* target) {
    RevokeDragDrop(window);
    target->Release();
}

}  // namespace beam
