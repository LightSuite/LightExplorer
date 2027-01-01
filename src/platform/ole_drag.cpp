// Native OLE drag-and-drop source (CF_HDROP + IDropSource) for dragging files/folders out
// of LightExplorer to Windows Explorer, Desktop, Notepad and other shell drop targets.
#include <windows.h>

#include <objidl.h>
#include <ole2.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <gdiplus.h>

#include <cstring>
#include <string>
#include <vector>

#include "win32_platform.h"

namespace {

bool ensure_gdiplus_once()
{
    static ULONG_PTR token = 0;
    if (!token) {
        Gdiplus::GdiplusStartupInput in;
        if (Gdiplus::GdiplusStartup(&token, &in, nullptr) != Gdiplus::Ok)
            return false;
    }
    return true;
}

// Translucent drag image that follows the cursor during OLE drag (like Explorer's file
// ghost); works for filesystem paths and Recycle Bin shell parsing names.
class DragGhost {
public:
    ~DragGhost() { destroy(); }

    void start(const std::wstring& path)
    {
        if (!ensure_gdiplus_once() || path.empty())
            return;
        const int size = 48;
        HICON icon = icon_for_path(path, size);
        if (!icon)
            return;
        Gdiplus::Bitmap bmp(size, size, PixelFormat32bppPARGB);
        {
            Gdiplus::Graphics g(&bmp);
            g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
            g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            g.Clear(Gdiplus::Color(0, 0, 0, 0));
            Gdiplus::Bitmap* icon_bmp = Gdiplus::Bitmap::FromHICON(icon);
            if (icon_bmp && icon_bmp->GetLastStatus() == Gdiplus::Ok) {
                Gdiplus::ImageAttributes attrs;
                Gdiplus::ColorMatrix cm{};
                cm.m[0][0] = 1.0f; cm.m[1][1] = 1.0f; cm.m[2][2] = 1.0f; cm.m[3][3] = 1.0f;
                cm.m[3][3] = 0.88f;
                attrs.SetColorMatrix(&cm, Gdiplus::ColorMatrixFlagsDefault,
                                     Gdiplus::ColorAdjustTypeBitmap);
                g.DrawImage(icon_bmp, Gdiplus::RectF(0, 0, float(size), float(size)), 0, 0,
                            icon_bmp->GetWidth(), icon_bmp->GetHeight(), Gdiplus::UnitPixel, &attrs);
            }
            delete icon_bmp;
        }
        DestroyIcon(icon);
        Gdiplus::Rect lr(0, 0, size, size);
        Gdiplus::BitmapData bd{};
        if (bmp.LockBits(&lr, Gdiplus::ImageLockModeRead, PixelFormat32bppPARGB, &bd) != Gdiplus::Ok)
            return;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = size;
        bi.bmiHeader.biHeight = -size;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        screen_dc_ = GetDC(nullptr);
        mem_dc_ = CreateCompatibleDC(screen_dc_);
        void* bits = nullptr;
        dib_ = CreateDIBSection(screen_dc_, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (mem_dc_ && dib_ && bits) {
            for (int y = 0; y < size; ++y) {
                const unsigned char* src = static_cast<const unsigned char*>(bd.Scan0) + y * bd.Stride;
                memcpy(static_cast<unsigned char*>(bits) + y * size * 4, src, size * 4);
            }
            SelectObject(mem_dc_, dib_);
            static bool cls_registered = false;
            if (!cls_registered) {
                WNDCLASSEXW wc{};
                wc.cbSize = sizeof(wc);
                wc.lpfnWndProc = DefWindowProcW;
                wc.hInstance = GetModuleHandleW(nullptr);
                wc.lpszClassName = L"LightExplorerDragGhost";
                cls_registered = RegisterClassExW(&wc) != 0 ||
                                 GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
            }
            wnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
                                       WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                                   L"LightExplorerDragGhost", L"", WS_POPUP, 0, 0, size, size,
                                   nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            size_ = size;
            has_dib_ = wnd_ != nullptr;
        }
        bmp.UnlockBits(&bd);
        if (!has_dib_) {
            destroy();
            return;
        }
        // One UpdateLayeredWindow uploads the bitmap; subsequent motion only moves the
        // layered window with SetWindowPos (avoids per-mouse-move blending stutter).
        const POINT p = cursor_pos();
        POINT dst{ p.x + 10, p.y + 10 };
        SIZE sz{ size_, size_ };
        POINT src{ 0, 0 };
        BLENDFUNCTION blend{};
        blend.BlendOp = AC_SRC_OVER;
        blend.SourceConstantAlpha = 255;
        blend.AlphaFormat = AC_SRC_ALPHA;
        UpdateLayeredWindow(wnd_, screen_dc_, &dst, &sz, mem_dc_, &src, 0, &blend, ULW_ALPHA);
        last_pt_ = p;
        has_pos_ = true;
        shown_ = true;
        ShowWindow(wnd_, SW_SHOWNOACTIVATE);
    }

    void move_to(POINT p, bool show = true)
    {
        if (!has_dib_ || !wnd_)
            return;
        if (!show) {
            if (shown_) { ShowWindow(wnd_, SW_HIDE); shown_ = false; }
            return;
        }
        if (!shown_) { ShowWindow(wnd_, SW_SHOWNOACTIVATE); shown_ = true; }
        if (has_pos_ && p.x == last_pt_.x && p.y == last_pt_.y)
            return;
        last_pt_ = p;
        has_pos_ = true;
        SetWindowPos(wnd_, nullptr, p.x + 10, p.y + 10, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
    }

    static POINT cursor_pos()
    {
        POINT p{};
        GetCursorPos(&p);
        return p;
    }

    void destroy()
    {
        if (wnd_) { DestroyWindow(wnd_); wnd_ = nullptr; }
        // Deselect the DIB by deleting its DC first; deleting a bitmap still selected into a
        // DC fails and would leak a GDI handle on every drag.
        if (mem_dc_) { DeleteDC(mem_dc_); mem_dc_ = nullptr; }
        if (dib_) { DeleteObject(dib_); dib_ = nullptr; }
        if (screen_dc_) { ReleaseDC(nullptr, screen_dc_); screen_dc_ = nullptr; }
        has_dib_ = false;
        shown_ = false;
        has_pos_ = false;
    }

private:
    static HICON icon_for_path(const std::wstring& path, int size)
    {
        SHFILEINFOW sfi{};
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
            const DWORD_PTR ok = SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pidl), 0, &sfi, sizeof(sfi),
                                                SHGFI_PIDL | SHGFI_ICON | SHGFI_LARGEICON);
            CoTaskMemFree(pidl);
            if (ok && sfi.hIcon)
                return sfi.hIcon;
        }
        if (SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON) && sfi.hIcon)
            return sfi.hIcon;
        (void)size;
        return nullptr;
    }

    HWND wnd_ = nullptr;
    HDC screen_dc_ = nullptr;
    HDC mem_dc_ = nullptr;
    HBITMAP dib_ = nullptr;
    int size_ = 48;
    bool has_dib_ = false;
    bool shown_ = false;
    bool has_pos_ = false;
    POINT last_pt_{};
};

// Preserve the user's cursor scheme while dragging (the OLE default feedback replaces the
// configured arrow with stock drag cursors). The effect is still visible via the drag ghost
// and the drop target's own feedback.
HCURSOR drag_cursor_for_effect(DWORD effect)
{
    if (effect == DROPEFFECT_NONE)
        return LoadCursorW(nullptr, IDC_NO);
    return LoadCursorW(nullptr, IDC_ARROW);
}

UINT preferred_drop_effect_format()
{
    static const UINT format = RegisterClipboardFormatW(L"Preferred DropEffect");
    return format;
}

UINT shell_idlist_format()
{
    static const UINT format = RegisterClipboardFormatW(L"Shell IDList Array");
    return format;
}

bool drag_parent_path(const std::wstring& path, std::wstring& parent)
{
    if (path.size() < 3)
        return false;
    const bool unc = path[0] == L'\\' && path[1] == L'\\';
    const bool drive = iswalpha(path[0]) && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
    if (!unc && !drive)
        return false;
    std::wstring clean = path;
    while (clean.size() > 3 && (clean.back() == L'\\' || clean.back() == L'/'))
        clean.pop_back();
    const size_t pos = clean.find_last_of(L"\\/");
    if (pos == std::wstring::npos)
        return false;
    if (drive && pos == 2) {
        parent = clean.substr(0, 3);
        return true;
    }
    if (pos == 0 || (unc && pos <= 1))
        return false;
    parent = clean.substr(0, pos);
    return !parent.empty();
}

// Shell IDList Array (CIDA): one parent folder PIDL + each transferred item as a child PIDL
// relative to it. Explorer needs this format (not just CF_HDROP) to offer "Create shortcut
// here" on right-button drops.
HGLOBAL build_shell_idlist(const std::vector<std::wstring>& paths)
{
    if (paths.empty())
        return nullptr;
    std::wstring parent_path;
    if (!drag_parent_path(paths.front(), parent_path))
        return nullptr;
    for (size_t i = 1; i < paths.size(); ++i) {
        std::wstring p;
        if (!drag_parent_path(paths[i], p) || _wcsicmp(p.c_str(), parent_path.c_str()) != 0)
            return nullptr;
    }
    PIDLIST_ABSOLUTE parent_pidl = nullptr;
    if (FAILED(SHParseDisplayName(parent_path.c_str(), nullptr, &parent_pidl, 0, nullptr)) ||
        !parent_pidl)
        return nullptr;
    std::vector<PIDLIST_ABSOLUTE> items;
    items.reserve(paths.size());
    bool ok = true;
    for (const auto& path : paths) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl) {
            ok = false;
            break;
        }
        items.push_back(pidl);
    }
    HGLOBAL h = nullptr;
    if (ok) {
        const size_t count = items.size();
        const size_t header = offsetof(CIDA, aoffset) + sizeof(UINT) * (count + 1);
        const size_t parent_size = ILGetSize(parent_pidl);
        size_t total = header + parent_size;
        for (auto* pidl : items) {
            const PCUITEMID_CHILD child = ILFindLastID(pidl);
            total += child ? ILGetSize(child) : 0;
        }
        h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, total);
        if (h) {
            auto* cida = static_cast<CIDA*>(GlobalLock(h));
            if (!cida) {
                GlobalFree(h);
                h = nullptr;
            } else {
                auto* base = reinterpret_cast<unsigned char*>(cida);
                cida->cidl = static_cast<UINT>(count);
                size_t off = header;
                cida->aoffset[0] = static_cast<UINT>(off);
                memcpy(base + off, parent_pidl, parent_size);
                off += parent_size;
                for (size_t i = 0; i < count; ++i) {
                    const PCUITEMID_CHILD child = ILFindLastID(items[i]);
                    const size_t child_size = ILGetSize(child);
                    cida->aoffset[i + 1] = static_cast<UINT>(off);
                    memcpy(base + off, child, child_size);
                    off += child_size;
                }
                GlobalUnlock(h);
            }
        }
    }
    for (auto* pidl : items)
        CoTaskMemFree(pidl);
    CoTaskMemFree(parent_pidl);
    return h;
}

HGLOBAL alloc_hglobal(const void* data, size_t bytes)
{
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!h)
        return nullptr;
    void* mem = GlobalLock(h);
    if (!mem) {
        GlobalFree(h);
        return nullptr;
    }
    if (bytes > 0 && data)
        memcpy(mem, data, bytes);
    GlobalUnlock(h);
    return h;
}

class FormatEnumerator final : public IEnumFORMATETC {
public:
    explicit FormatEnumerator(std::vector<FORMATETC> formats) : formats_(std::move(formats)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IEnumFORMATETC)) {
            *ppv = static_cast<IEnumFORMATETC*>(this);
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
    HRESULT STDMETHODCALLTYPE Next(ULONG count, FORMATETC* out, ULONG* fetched) override
    {
        ULONG done = 0;
        while (done < count && index_ < formats_.size()) {
            if (out)
                out[done] = formats_[index_];
            ++index_;
            ++done;
        }
        if (fetched)
            *fetched = done;
        return done == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG count) override
    {
        index_ = std::min(formats_.size(), index_ + count);
        return index_ < formats_.size() ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Reset() override
    {
        index_ = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IEnumFORMATETC** out) override
    {
        if (!out)
            return E_POINTER;
        auto* copy = new FormatEnumerator(formats_);
        copy->index_ = index_;
        *out = copy;
        return S_OK;
    }

private:
    ~FormatEnumerator() = default;
    LONG ref_ = 1;
    std::vector<FORMATETC> formats_;
    size_t index_ = 0;
};

class FileDataObject final : public IDataObject, public IDropSource {
public:
    FileDataObject(std::vector<std::wstring> paths, uint32_t allowed_effects, bool right_button,
                   DragGhost* ghost)
        : paths_(std::move(paths)), allowed_effects_(allowed_effects), right_button_(right_button),
          ghost_(ghost)
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDataObject)) {
            *ppv = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        if (IsEqualIID(riid, IID_IDropSource)) {
            *ppv = static_cast<IDropSource*>(this);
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

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override
    {
        if (!format || !medium)
            return E_POINTER;
        medium->pUnkForRelease = nullptr;
        if (format->cfFormat == static_cast<WORD>(shell_idlist_format()) &&
            (format->tymed & TYMED_HGLOBAL)) {
            HGLOBAL h = build_shell_idlist(paths_);
            if (!h)
                return DV_E_FORMATETC;
            medium->tymed = TYMED_HGLOBAL;
            medium->hGlobal = h;
            return S_OK;
        }
        if (format->cfFormat == CF_HDROP && (format->tymed & TYMED_HGLOBAL)) {
            size_t chars = 0;
            for (const auto& p : paths_)
                chars += p.size() + 1;
            const size_t bytes = sizeof(DROPFILES) + (chars + 1) * sizeof(wchar_t);
            HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
            if (!h)
                return STG_E_MEDIUMFULL;
            void* mem = GlobalLock(h);
            if (!mem) {
                GlobalFree(h);
                return STG_E_MEDIUMFULL;
            }
            auto* df = static_cast<DROPFILES*>(mem);
            df->pFiles = sizeof(DROPFILES);
            df->fWide = TRUE;
            auto* dst = reinterpret_cast<wchar_t*>(static_cast<unsigned char*>(mem) + sizeof(DROPFILES));
            for (const auto& p : paths_) {
                memcpy(dst, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
                dst += p.size() + 1;
            }
            *dst = L'\0';
            GlobalUnlock(h);
            medium->tymed = TYMED_HGLOBAL;
            medium->hGlobal = h;
            return S_OK;
        }
        if (format->cfFormat == CF_UNICODETEXT && (format->tymed & TYMED_HGLOBAL)) {
            std::wstring text;
            for (size_t i = 0; i < paths_.size(); ++i) {
                if (i)
                    text += L' ';
                text += L'"';
                text += paths_[i];
                text += L'"';
            }
            HGLOBAL h = alloc_hglobal(text.c_str(), (text.size() + 1) * sizeof(wchar_t));
            if (!h)
                return STG_E_MEDIUMFULL;
            medium->tymed = TYMED_HGLOBAL;
            medium->hGlobal = h;
            return S_OK;
        }
        if (format->cfFormat == static_cast<WORD>(preferred_drop_effect_format()) &&
            (format->tymed & TYMED_HGLOBAL)) {
            const DWORD effect = (allowed_effects_ & DROPEFFECT_COPY ? DROPEFFECT_COPY : 0) |
                                 (allowed_effects_ & DROPEFFECT_MOVE ? DROPEFFECT_MOVE : 0) |
                                 (allowed_effects_ & DROPEFFECT_LINK ? DROPEFFECT_LINK : 0);
            HGLOBAL h = alloc_hglobal(&effect, sizeof(effect));
            if (!h)
                return STG_E_MEDIUMFULL;
            medium->tymed = TYMED_HGLOBAL;
            medium->hGlobal = h;
            return S_OK;
        }
        return DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override
    {
        if (!format)
            return E_POINTER;
        if (!(format->tymed & TYMED_HGLOBAL))
            return DV_E_TYMED;
        if (format->cfFormat == CF_HDROP || format->cfFormat == CF_UNICODETEXT ||
            format->cfFormat == static_cast<WORD>(shell_idlist_format()) ||
            format->cfFormat == static_cast<WORD>(preferred_drop_effect_format()))
            return S_OK;
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override
    {
        if (out)
            out->ptd = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** out) override
    {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (direction != DATADIR_GET)
            return E_NOTIMPL;
        std::vector<FORMATETC> formats;
        auto add = [&](WORD cf) {
            FORMATETC f{};
            f.cfFormat = cf;
            f.ptd = nullptr;
            f.dwAspect = DVASPECT_CONTENT;
            f.lindex = -1;
            f.tymed = TYMED_HGLOBAL;
            formats.push_back(f);
        };
        add(static_cast<WORD>(shell_idlist_format()));
        add(CF_HDROP);
        add(CF_UNICODETEXT);
        add(static_cast<WORD>(preferred_drop_effect_format()));
        *out = new FormatEnumerator(std::move(formats));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override
    {
        return OLE_E_ADVISENOTSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override
    {
        return OLE_E_ADVISENOTSUPPORTED;
    }

    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape_pressed, DWORD key_state) override
    {
        if (escape_pressed)
            return DRAGDROP_S_CANCEL;
        if (right_button_) {
            // Explorer right-drag: continue while the right button is held, drop on right release,
            // cancel when the left button is clicked during the drag.
            if (key_state & MK_LBUTTON)
                return DRAGDROP_S_CANCEL;
            if (!(key_state & MK_RBUTTON))
                return DRAGDROP_S_DROP;
            return S_OK;
        }
        if (!(key_state & MK_LBUTTON))
            return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD effect) override
    {
        if (ghost_)
            ghost_->move_to(DragGhost::cursor_pos(), effect != DROPEFFECT_NONE);
        const HCURSOR want = drag_cursor_for_effect(effect);
        if (GetCursor() != want)
            SetCursor(want);
        return S_OK;
    }

private:
    ~FileDataObject() = default;
    LONG ref_ = 1;
    std::vector<std::wstring> paths_;
    uint32_t allowed_effects_ = DROPEFFECT_COPY | DROPEFFECT_MOVE;
    bool right_button_ = false;
    DragGhost* ghost_ = nullptr;
};

}  // namespace

namespace platform {

uint32_t Win32Platform::drag_files_out(const std::vector<std::wstring>& paths, bool allow_move)
{
    if (paths.empty())
        return 0;
    if (!owner_ || !IsWindow(static_cast<HWND>(owner_)))
        return 0;
    uint32_t requested = pending_drag_allowed_effects();
    if (requested == 0)
        requested = DROPEFFECT_COPY | (allow_move ? DROPEFFECT_MOVE : 0);
    const DWORD allowed = static_cast<DWORD>(requested &
                                             (DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK));
    if (allowed == 0)
        return 0;
    const bool right_button = pending_drag_right_button();
    const HRESULT init = OleInitialize(nullptr);
    const bool ole_added = SUCCEEDED(init);
    DragGhost ghost;
    ghost.start(paths.front());
    auto* source = new FileDataObject(paths, static_cast<uint32_t>(allowed), right_button, &ghost);
    DWORD effect = DROPEFFECT_NONE;
    const HRESULT hr = DoDragDrop(static_cast<IDataObject*>(source),
                                  static_cast<IDropSource*>(source), allowed, &effect);
    source->Release();
    ghost.destroy();
    if (ole_added)
        OleUninitialize();
    if (FAILED(hr) || hr == DRAGDROP_S_CANCEL)
        return 0;
    return static_cast<uint32_t>(effect & allowed);
}

}  // namespace platform
