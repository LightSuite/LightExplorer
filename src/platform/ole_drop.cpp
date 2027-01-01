// Native OLE drop target: accepts CF_HDROP drags from other apps (Explorer, Desktop, ...) and
// forwards drag-over/drop decisions to the window's ExplorerApp callbacks.
#include "ole_drop.h"

#include <objidl.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>

#include <unordered_map>
#include <utility>

namespace {

std::unordered_map<HWND, class OleDropTarget*>& target_map()
{
    static std::unordered_map<HWND, OleDropTarget*> map;
    return map;
}

bool read_hdrop(IDataObject* data, std::vector<std::wstring>& paths)
{
    paths.clear();
    if (!data)
        return false;
    FORMATETC fmt{};
    fmt.cfFormat = CF_HDROP;
    fmt.dwAspect = DVASPECT_CONTENT;
    fmt.lindex = -1;
    fmt.tymed = TYMED_HGLOBAL;
    STGMEDIUM medium{};
    if (FAILED(data->GetData(&fmt, &medium)))
        return false;
    bool ok = false;
    if (medium.hGlobal) {
        HDROP hdrop = static_cast<HDROP>(medium.hGlobal);
        const UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFu, nullptr, 0);
        for (UINT i = 0; i < count && i < 256; ++i) {
            const UINT len = DragQueryFileW(hdrop, i, nullptr, 0);
            if (len == 0)
                continue;
            std::wstring buf(len + 1, L'\0');
            if (DragQueryFileW(hdrop, i, buf.data(), len + 1) == 0)
                continue;
            buf.resize(len);
            paths.push_back(std::move(buf));
        }
        ok = !paths.empty();
    }
    ReleaseStgMedium(&medium);
    return ok;
}

// Optimized move: the target already moved the files, so the source must not delete the
// originals. Windows expects *effect = DROPEFFECT_NONE plus CFSTR_PERFORMEDDROPEFFECT=MOVE.
void mark_optimized_move(IDataObject* data)
{
    if (!data)
        return;
    FORMATETC fmt{};
    fmt.cfFormat = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"Performed DropEffect"));
    if (!fmt.cfFormat)
        return;
    fmt.dwAspect = DVASPECT_CONTENT;
    fmt.lindex = -1;
    fmt.tymed = TYMED_HGLOBAL;
    STGMEDIUM medium{};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = GlobalAlloc(GHND, sizeof(DWORD));
    if (!medium.hGlobal)
        return;
    if (void* p = GlobalLock(medium.hGlobal)) {
        *static_cast<DWORD*>(p) = DROPEFFECT_MOVE;
        GlobalUnlock(medium.hGlobal);
    }
    if (FAILED(data->SetData(&fmt, &medium, TRUE)))
        ReleaseStgMedium(&medium);
}

class OleDropTarget final : public IDropTarget {
public:
    OleDropTarget(HWND hwnd, platform::OleDropCallbacks callbacks)
        : hwnd_(hwnd), callbacks_(std::move(callbacks))
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDropTarget)) {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG n = InterlockedDecrement(&ref_);
        if (n == 0)
            delete this;
        return static_cast<ULONG>(n);
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD key_state, POINTL pt,
                                        DWORD* effect) override
    {
        if (!effect)
            return E_INVALIDARG;
        allowed_ = *effect;
        right_drag_ = (key_state & MK_RBUTTON) != 0;
        if (!read_hdrop(data, paths_)) {
            allowed_ = DROPEFFECT_NONE;
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        *effect = choose(key_state, pt);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD key_state, POINTL pt, DWORD* effect) override
    {
        if (!effect)
            return E_INVALIDARG;
        if (key_state & MK_RBUTTON)
            right_drag_ = true;
        *effect = choose(key_state, pt);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override
    {
        paths_.clear();
        allowed_ = DROPEFFECT_NONE;
        right_drag_ = false;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD key_state, POINTL pt,
                                   DWORD* effect) override
    {
        if (!effect)
            return E_INVALIDARG;
        if (paths_.empty() && data)
            read_hdrop(data, paths_);
        const bool right_button = right_drag_ || (key_state & MK_RBUTTON) != 0;
        *effect = DROPEFFECT_NONE;
        if (right_button && !paths_.empty() && callbacks_.right_drop) {
            POINT client{ pt.x, pt.y };
            ScreenToClient(hwnd_, &client);
            callbacks_.right_drop(paths_, client);
        } else {
            const DWORD chosen = choose(key_state, pt);
            if (chosen != DROPEFFECT_NONE && callbacks_.drop) {
                POINT client{ pt.x, pt.y };
                ScreenToClient(hwnd_, &client);
                if (callbacks_.drop(paths_, client, chosen)) {
                    if (chosen == DROPEFFECT_MOVE) {
                        mark_optimized_move(data);
                        *effect = DROPEFFECT_NONE;
                    } else {
                        *effect = chosen;
                    }
                }
            }
        }
        paths_.clear();
        allowed_ = DROPEFFECT_NONE;
        right_drag_ = false;
        return S_OK;
    }

private:
    ~OleDropTarget() = default;

    DWORD choose(DWORD key_state, POINTL screen_pt) const
    {
        if (allowed_ == DROPEFFECT_NONE || paths_.empty() || !callbacks_.drag_over)
            return DROPEFFECT_NONE;
        POINT client{ screen_pt.x, screen_pt.y };
        ScreenToClient(hwnd_, &client);
        const DWORD requested = callbacks_.drag_over(
            paths_, client, allowed_, (key_state & MK_CONTROL) != 0, (key_state & MK_SHIFT) != 0);
        return requested & allowed_ & (DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK);
    }

    HWND hwnd_ = nullptr;
    platform::OleDropCallbacks callbacks_;
    std::vector<std::wstring> paths_;
    DWORD allowed_ = DROPEFFECT_NONE;
    bool right_drag_ = false;
    LONG ref_ = 1;
};

}  // namespace

namespace platform {

bool register_ole_drop_target(HWND hwnd, OleDropCallbacks callbacks)
{
    if (!hwnd)
        return false;
    // Keep OLE initialized for the lifetime of the UI thread (balanced by process exit);
    // coexists with the existing CoInitializeEx(STA) call in WinMain.
    OleInitialize(nullptr);
    auto* target = new OleDropTarget(hwnd, std::move(callbacks));
    const HRESULT hr = RegisterDragDrop(hwnd, target);
    if (FAILED(hr)) {
        target->Release();
        return false;
    }
    target_map()[hwnd] = target;
    return true;
}

void unregister_ole_drop_target(HWND hwnd)
{
    if (!hwnd)
        return;
    auto it = target_map().find(hwnd);
    if (it == target_map().end())
        return;
    RevokeDragDrop(hwnd);
    if (it->second)
        it->second->Release();
    target_map().erase(it);
}

}  // namespace platform
