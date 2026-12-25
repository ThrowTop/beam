#include "drop.h"

#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>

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
        if (data) data->AddRef();
        data_ = data;
        if (files_) handler_.enter();
        answer(at, effect);
        // Without this Windows hides the picture of the files over our window.
        if (SUCCEEDED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picture_)))) {
            POINT point{at.x, at.y};
            picture_->DragEnter(window_, data, &point, *effect);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL at, DWORD* effect) override {
        answer(at, effect);
        POINT point{at.x, at.y};
        if (picture_) picture_->DragOver(&point, *effect);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if (picture_) picture_->DragLeave();
        end();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL at, DWORD* effect) override {
        answer(at, effect);
        POINT point{at.x, at.y};
        if (picture_) picture_->Drop(data, &point, *effect);
        end();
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
    void answer(POINTL at, DWORD* effect) {
        *effect = files_ ? *effect & DROPEFFECT_COPY : DROPEFFECT_NONE;
        const std::string text = *effect ? handler_.over(client(at)) : "";
        if (text.empty()) *effect = DROPEFFECT_NONE;
        describe(text);
    }
    // The words beside the pointer. The program the files come from draws them, if it can.
    void describe(const std::string& text) {
        if (!data_ || text == text_) return;
        text_ = text;
        STGMEDIUM medium{};
        medium.tymed = TYMED_HGLOBAL;
        medium.hGlobal = GlobalAlloc(GHND, sizeof(DROPDESCRIPTION));
        if (!medium.hGlobal) return;
        auto* description = static_cast<DROPDESCRIPTION*>(GlobalLock(medium.hGlobal));
        description->type = text.empty() ? DROPIMAGE_INVALID : DROPIMAGE_COPY;
        size_t length = 0;
        for (const wchar_t letter : to_wide(text)) {
            if (length + 3 > std::size(description->szMessage)) break;
            if (letter == L'%') description->szMessage[length++] = L'%';
            description->szMessage[length++] = letter;
        }
        GlobalUnlock(medium.hGlobal);
        FORMATETC format{CLIPFORMAT(RegisterClipboardFormatW(CFSTR_DROPDESCRIPTION)), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        if (FAILED(data_->SetData(&format, &medium, TRUE))) GlobalFree(medium.hGlobal);
    }
    void end() {
        describe("");
        if (picture_) picture_->Release();
        if (data_) data_->Release();
        picture_ = nullptr;
        data_ = nullptr;
        handler_.leave();
    }

    LONG references_ = 1;
    HWND window_;
    DropHandler handler_;
    bool files_ = false;
    std::string text_;
    IDataObject* data_ = nullptr;            // While files are over the window
    IDropTargetHelper* picture_ = nullptr;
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
