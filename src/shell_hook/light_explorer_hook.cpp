// LightExplorer desktop shell extension (loaded in-proc by explorer.exe).
// Registers as a DesktopBackground IContextMenu handler; on first load it subclasses the
// desktop DefView so later right-clicks on empty desktop area are diverted to our own popup
// instead of Explorer's menu. Icon right-clicks keep the native menu.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <objbase.h>
#include <atomic>
#include <string>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {

const GUID kClsid = { 0xB3E7C9A2, 0x4F51, 0x4D8B, { 0x9E, 0x26, 0x7A, 0x5C, 0x1F, 0x0D, 0x28, 0x46 } };

std::wstring app_exe_path()
{
    wchar_t buf[32768]{};
    DWORD bytes = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\explorer.exe",
                     nullptr, RRF_RT_REG_SZ, nullptr, buf, &bytes) == ERROR_SUCCESS && buf[0]) {
        std::wstring v(buf);
        if (v.size() >= 2 && v.front() == L'"' && v.back() == L'"')
            v = v.substr(1, v.size() - 2);
        return v;
    }
    wchar_t local[32768]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 32768);
    if (n > 0 && n < 32768)
        return std::wstring(local, n) + L"\\Programs\\LightExplorer\\LightExplorer.exe";
    return L"LightExplorer.exe";
}

std::wstring desktop_path()
{
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &p)) && p) {
        std::wstring out(p);
        CoTaskMemFree(p);
        return out;
    }
    wchar_t prof[32768]{};
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", prof, 32768);
    if (n > 0 && n < 32768)
        return std::wstring(prof, n) + L"\\Desktop";
    return L"C:\\Users\\Public\\Desktop";
}

HWND g_defview = nullptr;
WNDPROC g_orig_proc = nullptr;
std::atomic<bool> g_hooked{ false };

HWND find_desktop_listview(HWND defview)
{
    HWND found = nullptr;
    EnumChildWindows(defview,
                     [](HWND child, LPARAM lp) -> BOOL {
                         wchar_t cls[64]{};
                         if (GetClassNameW(child, cls, static_cast<int>(std::size(cls))) &&
                             _wcsicmp(cls, L"SysListView32") == 0) {
                             *reinterpret_cast<HWND*>(lp) = child;
                             return FALSE;
                         }
                         return TRUE;
                     },
                     reinterpret_cast<LPARAM>(&found));
    return found;
}

bool over_desktop_item(HWND defview, POINT screen_pt)
{
    HWND lv = find_desktop_listview(defview);
    if (!lv)
        return false;
    POINT pt = screen_pt;
    ScreenToClient(lv, &pt);
    LVHITTESTINFO hit{};
    hit.pt = pt;
    return ListView_HitTest(lv, &hit) >= 0;
}

void launch_light_explorer(const std::wstring& arg)
{
    const std::wstring exe = app_exe_path();
    std::wstring params = L"\"";
    params += arg;
    params += L"\"";
    ShellExecuteW(nullptr, L"open", exe.c_str(), params.c_str(), nullptr, SW_SHOWNORMAL);
}

enum MenuId { kIdOpen = 100, kIdRefresh, kIdPersonalize, kIdDisplay };

void show_our_menu(HWND owner, POINT pt)
{
    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;
    auto add = [&](const wchar_t* text, int id) {
        MENUITEMINFOW mii{};
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_ID | MIIM_STRING | MIIM_STATE;
        mii.wID = static_cast<UINT>(id);
        mii.dwTypeData = const_cast<LPWSTR>(text);
        InsertMenuItemW(menu, 0xFFFFFFFF, FALSE, &mii);
    };
    add(L"Open in LightExplorer", kIdOpen);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(L"Refresh", kIdRefresh);
    add(L"Personalize", kIdPersonalize);
    add(L"Display settings", kIdDisplay);

    const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN |
                                              TPM_TOPALIGN,
                                    pt.x, pt.y, 0, owner, nullptr);
    DestroyMenu(menu);
    switch (cmd) {
    case kIdOpen:
        launch_light_explorer(desktop_path());
        break;
    case kIdRefresh: {
        HWND lv = find_desktop_listview(owner);
        HWND target = lv ? lv : owner;
        PostMessageW(target, WM_KEYDOWN, VK_F5, 0);
        PostMessageW(target, WM_KEYUP, VK_F5, 0);
        break;
    }
    case kIdPersonalize:
        ShellExecuteW(nullptr, L"open", L"explorer.exe",
                      L"shell:Personalization", nullptr, SW_SHOWNORMAL);
        break;
    case kIdDisplay:
        ShellExecuteW(nullptr, L"open", L"explorer.exe", L"ms-settings:display", nullptr,
                      SW_SHOWNORMAL);
        break;
    default:
        break;
    }
}

LRESULT CALLBACK defview_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_CONTEXTMENU) {
        const POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        const bool keyboard = lp == -1;
        if (!keyboard && h == g_defview && !over_desktop_item(h, pt)) {
            show_our_menu(h, pt);
            return TRUE;
        }
    }
    return g_orig_proc ? CallWindowProcW(g_orig_proc, h, msg, wp, lp)
                       : DefWindowProcW(h, msg, wp, lp);
}

void install_hook()
{
    if (g_hooked.exchange(true))
        return;
    HWND defview = nullptr;
    if (HWND progman = FindWindowW(L"Progman", nullptr))
        defview = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
    if (!defview) {
        HWND worker = FindWindowExW(nullptr, nullptr, L"WorkerW", nullptr);
        while (worker && !defview) {
            defview = FindWindowExW(worker, nullptr, L"SHELLDLL_DefView", nullptr);
            if (!defview)
                worker = FindWindowExW(nullptr, worker, L"WorkerW", nullptr);
        }
    }
    if (!defview)
        return;
    // Pin this module so Explorer cannot unload the DLL while our proc is chained.
    HMODULE self = reinterpret_cast<HMODULE>(&__ImageBase);
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(self), &pinned);
    g_defview = defview;
    g_orig_proc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        defview, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&defview_proc)));
    if (!g_orig_proc) {
        g_defview = nullptr;
        g_hooked = false;
    }
}

class CtxMenu final : public IShellExtInit, public IContextMenu {
public:
    CtxMenu() = default;

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release()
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
        if (riid == IID_IUnknown || riid == IID_IShellExtInit) {
            *ppv = static_cast<IShellExtInit*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IContextMenu) {
            *ppv = static_cast<IContextMenu*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE Initialize(LPCITEMIDLIST, IDataObject*, HKEY) override
    {
        install_hook();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE QueryContextMenu(HMENU menu, UINT index, UINT id_cmd_first,
                                               UINT id_cmd_last, UINT flags) override
    {
        install_hook();
        if (flags & CMF_DEFAULTONLY)
            return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
        MENUITEMINFOW mii{};
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_ID | MIIM_STRING;
        mii.wID = id_cmd_first;
        mii.dwTypeData = const_cast<LPWSTR>(L"Open in LightExplorer");
        if (!InsertMenuItemW(menu, index, TRUE, &mii))
            return E_FAIL;
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 1);
    }

    HRESULT STDMETHODCALLTYPE InvokeCommand(LPCMINVOKECOMMANDINFO info) override
    {
        if (info && HIWORD(info->lpVerb) == 0 && LOWORD(info->lpVerb) == 0) {
            launch_light_explorer(desktop_path());
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetCommandString(UINT_PTR, UINT, UINT*, LPSTR, UINT) override
    {
        return E_NOTIMPL;
    }

private:
    std::atomic<ULONG> refs_{ 1 };
};

class ClassFactory final : public IClassFactory {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release()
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
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (outer)
            return CLASS_E_NOAGGREGATION;
        auto* obj = new CtxMenu();
        const HRESULT hr = obj->QueryInterface(riid, ppv);
        obj->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }

private:
    std::atomic<ULONG> refs_{ 1 };
};

}  // namespace

extern "C" __declspec(dllexport) HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID riid,
                                                                     void** ppv)
{
    if (!ppv)
        return E_POINTER;
    *ppv = nullptr;
    if (clsid != kClsid)
        return CLASS_E_CLASSNOTAVAILABLE;
    auto* factory = new ClassFactory();
    const HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

extern "C" __declspec(dllexport) HRESULT __stdcall DllCanUnloadNow() { return S_FALSE; }

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
