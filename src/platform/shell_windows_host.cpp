#include "platform/shell_windows_host.h"

#include <atomic>
#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <exdisp.h>
#include <objbase.h>
#include <servprov.h>
#include <shldisp.h>
#include <shlobj.h>
#include <shlwapi.h>

#include "core/model.h"

namespace platform {
namespace {

// SID_SFolderView ({CDE725B0-CCC9-4519-917E-325D72FAB4CE}) — queried by Windows 7–11
// SHOpenFolderAndSelectItems on the document object to obtain IShellView::SelectItem.
const GUID kSidFolderView = { 0xCDE725B0, 0xCCC9, 0x4519, { 0x91, 0x7E, 0x32, 0x5D, 0x72, 0xFA, 0xB4, 0xCE } };

std::wstring folder_to_url(const std::wstring& folder)
{
    if (folder.empty())
        return std::wstring();
    wchar_t url[2048]{};
    DWORD len = static_cast<DWORD>(std::size(url));
    if (SUCCEEDED(UrlCreateFromPathW(folder.c_str(), url, &len, 0)) && len > 0 && url[0]) {
        std::wstring out(url);
        // Real Explorer LocationURLs end in '/' for folders; string-matching callers expect it.
        if (!out.empty() && out.back() != L'/')
            out += L'/';
        return out;
    }
    return std::wstring();
}

void init_pidl_variant(VARIANT& v, PCIDLIST_ABSOLUTE pidl)
{
    VariantInit(&v);
    if (!pidl)
        return;
    const UINT sz = ILGetSize(pidl);
    if (sz == 0)
        return;
    SAFEARRAY* psa = SafeArrayCreateVector(VT_UI1, 0, sz);
    if (!psa)
        return;
    void* data = nullptr;
    if (SUCCEEDED(SafeArrayAccessData(psa, &data)) && data) {
        memcpy(data, pidl, sz);
        SafeArrayUnaccessData(psa);
        v.vt = VT_ARRAY | VT_UI1;
        v.parray = psa;
    } else {
        SafeArrayDestroy(psa);
    }
}

std::wstring resolve_child_pidl_path(const std::wstring& folder, PCUITEMID_CHILD child)
{
    if (folder.empty() || !child)
        return std::wstring();
    PIDLIST_ABSOLUTE folder_pidl = nullptr;
    if (FAILED(SHParseDisplayName(folder.c_str(), nullptr, &folder_pidl, 0, nullptr)) || !folder_pidl)
        return std::wstring();
    std::wstring result;
    PIDLIST_ABSOLUTE combined = ILCombine(folder_pidl, child);
    if (combined) {
        wchar_t path[MAX_PATH * 4]{};
        if (SHGetPathFromIDListW(combined, path) && path[0])
            result = path;
        ILFree(combined);
    }
    if (result.empty()) {
        IShellFolder* sf = nullptr;
        if (SUCCEEDED(SHBindToObject(nullptr, folder_pidl, nullptr, IID_IShellFolder,
                                     reinterpret_cast<void**>(&sf))) &&
            sf) {
            STRRET sr{};
            if (SUCCEEDED(sf->GetDisplayNameOf(child, SHGDN_NORMAL | SHGDN_FORPARSING, &sr))) {
                wchar_t name[MAX_PATH * 4]{};
                if (SUCCEEDED(StrRetToBufW(&sr, child, name, static_cast<UINT>(std::size(name)))) && name[0])
                    result = name;
            }
            sf->Release();
        }
    }
    CoTaskMemFree(folder_pidl);
    return result;
}

class LightShellView final : public IShellView {
public:
    LightShellView(HWND hwnd, std::wstring folder, ShellWindowsHost::SelectCallback cb)
        : hwnd_(hwnd), folder_(std::move(folder)), cb_(std::move(cb))
    {
    }

    void detach()
    {
        cb_ = nullptr;
        hwnd_ = nullptr;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = --refs_;
        if (r == 0)
            delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IOleWindow || riid == IID_IShellView) {
            *ppv = static_cast<IShellView*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetWindow(HWND* phwnd) override
    {
        if (!phwnd)
            return E_POINTER;
        *phwnd = hwnd_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TranslateAccelerator(MSG*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnableModeless(BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE UIActivate(UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Refresh() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateViewWindow(IShellView*, LPCFOLDERSETTINGS, IShellBrowser*, RECT*,
                                               HWND*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DestroyViewWindow() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetCurrentInfo(LPFOLDERSETTINGS) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AddPropertySheetPages(DWORD, LPFNSVADDPROPSHEETPAGE, LPARAM) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SaveViewState() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SelectItem(PCUITEMID_CHILD pidlItem, SVSIF uFlags) override
    {
        if (!cb_)
            return S_OK;
        if (!pidlItem) {
            cb_(folder_, std::wstring(), static_cast<unsigned int>(uFlags));
            return S_OK;
        }
        const std::wstring item_path = resolve_child_pidl_path(folder_, pidlItem);
        if (!item_path.empty())
            cb_(folder_, item_path, static_cast<unsigned int>(uFlags));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetItemObject(UINT, REFIID, void**) override { return E_NOTIMPL; }

private:
    std::atomic<ULONG> refs_{ 1 };
    HWND hwnd_ = nullptr;
    std::wstring folder_;
    ShellWindowsHost::SelectCallback cb_;
};

class LightShellBrowser final : public IShellBrowser {
public:
    LightShellBrowser(HWND hwnd, LightShellView* view) : hwnd_(hwnd), view_(view)
    {
        if (view_)
            view_->AddRef();
    }
    ~LightShellBrowser()
    {
        if (view_)
            view_->Release();
    }

    void detach() { hwnd_ = nullptr; }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = --refs_;
        if (r == 0)
            delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IOleWindow || riid == IID_IShellBrowser) {
            *ppv = static_cast<IShellBrowser*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetWindow(HWND* phwnd) override
    {
        if (!phwnd)
            return E_POINTER;
        *phwnd = hwnd_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE InsertMenusSB(HMENU, LPOLEMENUGROUPWIDTHS) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetMenuSB(HMENU, HOLEMENU, HWND) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE RemoveMenusSB(HMENU) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetStatusTextSB(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnableModelessSB(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TranslateAcceleratorSB(MSG*, WORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE BrowseObject(PCUIDLIST_RELATIVE, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetViewStateStream(DWORD, IStream**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetControlWindow(UINT, HWND*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SendControlMsg(UINT, UINT, WPARAM, LPARAM, LRESULT*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE QueryActiveShellView(IShellView** ppshv) override
    {
        if (!ppshv)
            return E_POINTER;
        if (!view_) {
            *ppshv = nullptr;
            return E_FAIL;
        }
        *ppshv = view_;
        view_->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnViewWindowActive(IShellView*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetToolbarItems(LPTBBUTTONSB, UINT, UINT) override { return E_NOTIMPL; }

private:
    std::atomic<ULONG> refs_{ 1 };
    HWND hwnd_ = nullptr;
    LightShellView* view_ = nullptr;
};

class LightFolderViewDual final : public IShellFolderViewDual, public IServiceProvider {
public:
    LightFolderViewDual(LightShellBrowser* sb, LightShellView* view) : sb_(sb), view_(view)
    {
        if (sb_)
            sb_->AddRef();
        if (view_)
            view_->AddRef();
    }
    ~LightFolderViewDual()
    {
        if (view_)
            view_->Release();
        if (sb_)
            sb_->Release();
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = --refs_;
        if (r == 0)
            delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IDispatch || riid == IID_IShellFolderViewDual) {
            *ppv = static_cast<IShellFolderViewDual*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IServiceProvider) {
            *ppv = static_cast<IServiceProvider*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE QueryService(REFGUID sid, REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (sid == kSidFolderView && riid == IID_IShellView && view_) {
            *ppv = static_cast<IShellView*>(view_);
            view_->AddRef();
            return S_OK;
        }
        if (sid == SID_STopLevelBrowser && riid == IID_IShellBrowser && sb_) {
            *ppv = static_cast<IShellBrowser*>(sb_);
            sb_->AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* p) override
    {
        if (p)
            *p = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*, EXCEPINFO*,
                                     UINT*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE get_Application(IDispatch**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Parent(IDispatch**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Folder(Folder**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SelectedItems(FolderItems**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_FocusedItem(FolderItem**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SelectItem(VARIANT*, int) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE PopupItemMenu(FolderItem*, VARIANT, VARIANT, BSTR*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE get_Script(IDispatch**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_ViewOptions(long*) override { return E_NOTIMPL; }

private:
    std::atomic<ULONG> refs_{ 1 };
    LightShellBrowser* sb_ = nullptr;
    LightShellView* view_ = nullptr;
};

class LightWebBrowser final : public IWebBrowser2, public IServiceProvider {
public:
    LightWebBrowser(HWND hwnd, std::wstring folder, ShellWindowsHost::SelectCallback cb)
        : hwnd_(hwnd), folder_(folder), url_(folder_to_url(folder)),
          view_(new LightShellView(hwnd, folder, std::move(cb))),
          sb_(new LightShellBrowser(hwnd, view_)),
          doc_(new LightFolderViewDual(sb_, view_))
    {
    }
    ~LightWebBrowser()
    {
        if (doc_)
            doc_->Release();
        if (sb_)
            sb_->Release();
        if (view_)
            view_->Release();
    }

    void detach()
    {
        hwnd_ = nullptr;
        if (view_)
            view_->detach();
        if (sb_)
            sb_->detach();
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = --refs_;
        if (r == 0)
            delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IDispatch || riid == IID_IWebBrowser ||
            riid == IID_IWebBrowserApp || riid == IID_IWebBrowser2) {
            *ppv = static_cast<IWebBrowser2*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IServiceProvider) {
            *ppv = static_cast<IServiceProvider*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE QueryService(REFGUID sid, REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (sid == SID_STopLevelBrowser && riid == IID_IShellBrowser && sb_) {
            *ppv = static_cast<IShellBrowser*>(sb_);
            sb_->AddRef();
            return S_OK;
        }
        if (sid == kSidFolderView && riid == IID_IShellView && view_) {
            *ppv = static_cast<IShellView*>(view_);
            view_->AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* p) override
    {
        if (p)
            *p = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*, EXCEPINFO*,
                                     UINT*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GoBack() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GoForward() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GoHome() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GoSearch() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Navigate(BSTR, VARIANT*, VARIANT*, VARIANT*, VARIANT*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Refresh() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Refresh2(VARIANT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Stop() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Application(IDispatch** p) override
    {
        if (!p)
            return E_POINTER;
        *p = static_cast<IWebBrowser2*>(this);
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Parent(IDispatch** p) override { return get_Application(p); }
    HRESULT STDMETHODCALLTYPE get_Container(IDispatch**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Document(IDispatch** p) override
    {
        if (!p)
            return E_POINTER;
        if (!doc_) {
            *p = nullptr;
            return E_FAIL;
        }
        *p = static_cast<IShellFolderViewDual*>(doc_);
        doc_->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_TopLevelContainer(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Type(BSTR* p) override
    {
        if (!p)
            return E_POINTER;
        *p = SysAllocString(L"");
        return *p ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE get_Left(long* p) override { if (p) *p = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE put_Left(long) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_Top(long* p) override { if (p) *p = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE put_Top(long) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_Width(long* p) override { if (p) *p = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE put_Width(long) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_Height(long* p) override { if (p) *p = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE put_Height(long) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_LocationName(BSTR* p) override
    {
        if (!p)
            return E_POINTER;
        const std::wstring name = core::file_name(folder_);
        *p = SysAllocString(name.c_str());
        return *p ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE get_LocationURL(BSTR* p) override
    {
        if (!p)
            return E_POINTER;
        *p = SysAllocString(url_.c_str());
        return *p ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE get_Busy(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Quit() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ClientToWindow(int*, int*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE PutProperty(BSTR, VARIANT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetProperty(BSTR, VARIANT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Name(BSTR* p) override
    {
        if (!p)
            return E_POINTER;
        *p = SysAllocString(L"LightExplorer");
        return *p ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE get_HWND(SHANDLE_PTR* p) override
    {
        if (!p)
            return E_POINTER;
        *p = reinterpret_cast<SHANDLE_PTR>(hwnd_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_FullName(BSTR* p) override
    {
        if (!p)
            return E_POINTER;
        wchar_t exe[MAX_PATH * 2]{};
        GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
        *p = SysAllocString(exe);
        return *p ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE get_Path(BSTR* p) override
    {
        if (!p)
            return E_POINTER;
        *p = SysAllocString(L"");
        return *p ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE get_Visible(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_Visible(VARIANT_BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_StatusBar(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_StatusBar(VARIANT_BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_StatusText(BSTR* p) override
    {
        if (!p)
            return E_POINTER;
        *p = SysAllocString(L"");
        return *p ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE put_StatusText(BSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_ToolBar(int* p) override { if (p) *p = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE put_ToolBar(int) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_MenuBar(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_MenuBar(VARIANT_BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_FullScreen(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_FullScreen(VARIANT_BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Navigate2(VARIANT*, VARIANT*, VARIANT*, VARIANT*, VARIANT*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE QueryStatusWB(OLECMDID, OLECMDF*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ExecWB(OLECMDID, OLECMDEXECOPT, VARIANT*, VARIANT*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ShowBrowserBar(VARIANT*, VARIANT*, VARIANT*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE get_ReadyState(READYSTATE* p) override
    {
        if (p)
            *p = READYSTATE_COMPLETE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Offline(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_Offline(VARIANT_BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_Silent(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_Silent(VARIANT_BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_RegisterAsBrowser(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_RegisterAsBrowser(VARIANT_BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_RegisterAsDropTarget(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_RegisterAsDropTarget(VARIANT_BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_TheaterMode(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_TheaterMode(VARIANT_BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_AddressBar(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_AddressBar(VARIANT_BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_Resizable(VARIANT_BOOL* p) override
    {
        if (p)
            *p = VARIANT_TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_Resizable(VARIANT_BOOL) override { return S_OK; }

private:
    std::atomic<ULONG> refs_{ 1 };
    HWND hwnd_ = nullptr;
    std::wstring folder_;
    std::wstring url_;
    LightShellView* view_ = nullptr;
    LightShellBrowser* sb_ = nullptr;
    LightFolderViewDual* doc_ = nullptr;
};

}  // namespace

struct ShellWindowsHost::Impl {
    HWND hwnd = nullptr;
    SelectCallback on_select;
    IShellWindows* sw = nullptr;
    LightWebBrowser* browser = nullptr;
    long cookie = 0;
    std::wstring folder;

    void revoke()
    {
        if (sw && cookie != 0) {
            sw->Revoke(cookie);
            cookie = 0;
        }
        if (browser) {
            browser->detach();
            browser->Release();
            browser = nullptr;
        }
        folder.clear();
    }

    void ensure_sw()
    {
        if (sw)
            return;
        CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_IShellWindows,
                         reinterpret_cast<void**>(&sw));
    }
};

ShellWindowsHost::ShellWindowsHost() : impl_(new Impl()) {}

ShellWindowsHost::~ShellWindowsHost()
{
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

void ShellWindowsHost::initialize(HWND hwnd, SelectCallback on_select)
{
    if (!impl_)
        return;
    impl_->hwnd = hwnd;
    impl_->on_select = std::move(on_select);
}

void ShellWindowsHost::set_folder(const std::wstring& folder_path)
{
    if (!impl_ || !impl_->hwnd)
        return;
    const std::wstring normalized =
        (folder_path.empty() || core::is_this_pc(folder_path)) ? std::wstring()
                                                               : core::normalize_path_lexical(folder_path);
    if (normalized.empty()) {
        impl_->revoke();
        return;
    }
    if (impl_->cookie != 0 && core::iequals(impl_->folder, normalized))
        return;

    impl_->revoke();
    impl_->ensure_sw();
    if (!impl_->sw)
        return;

    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHParseDisplayName(normalized.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl)
        return;

    VARIANT vloc{};
    VARIANT vroot{};
    VariantInit(&vroot);
    init_pidl_variant(vloc, pidl);
    CoTaskMemFree(pidl);
    if (vloc.vt == VT_EMPTY) {
        vloc.vt = VT_BSTR;
        vloc.bstrVal = SysAllocString(normalized.c_str());
    }

    auto* browser = new LightWebBrowser(impl_->hwnd, normalized, impl_->on_select);
    long c1 = 0;
    long c2 = 0;
    const HRESULT hr1 = impl_->sw->RegisterPending(static_cast<long>(GetCurrentThreadId()), &vloc,
                                                   &vroot, SWC_BROWSER, &c1);
    const HRESULT hr2 = impl_->sw->Register(static_cast<IWebBrowser2*>(browser),
                                            static_cast<long>(reinterpret_cast<INT_PTR>(impl_->hwnd)),
                                            SWC_BROWSER, &c2);
    VariantClear(&vloc);
    if (SUCCEEDED(hr1) && SUCCEEDED(hr2) && c2 != 0) {
        // RegisterPending and Register normally share one cookie; revoke a distinct pending
        // entry so a stale registration cannot shadow this window in FindWindowSW.
        if (c1 != 0 && c1 != c2)
            impl_->sw->Revoke(c1);
        impl_->browser = browser;
        impl_->cookie = c2;
        impl_->folder = normalized;
    } else {
        if (SUCCEEDED(hr2) && c2 != 0)
            impl_->sw->Revoke(c2);
        if (SUCCEEDED(hr1) && c1 != 0 && c1 != c2)
            impl_->sw->Revoke(c1);
        browser->detach();
        browser->Release();
    }
}

void ShellWindowsHost::shutdown()
{
    if (!impl_)
        return;
    impl_->revoke();
    if (impl_->sw) {
        impl_->sw->Release();
        impl_->sw = nullptr;
    }
    impl_->hwnd = nullptr;
    impl_->on_select = nullptr;
}

}  // namespace platform
