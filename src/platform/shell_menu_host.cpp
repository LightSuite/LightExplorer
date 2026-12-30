#include "shell_menu_host.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include "core/model.h"
#include "core/shell_menu_protocol.h"

namespace platform {
namespace {

constexpr DWORD kEnumerateTimeoutMs = 20000;
constexpr DWORD kSubmenuTimeoutMs = 8000;
constexpr uint32_t kMaxMessage = static_cast<uint32_t>(core::kShellMenuMaxMessageBytes);

// ---- framing over the anonymous pipe handles ------------------------------------------------

bool read_exact(HANDLE h, void* buf, size_t n)
{
    auto* p = static_cast<uint8_t*>(buf);
    size_t got = 0;
    while (got < n) {
        DWORD chunk = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(n - got, 1u << 20));
        if (!ReadFile(h, p + got, want, &chunk, nullptr) || chunk == 0)
            return false;
        got += chunk;
    }
    return true;
}

bool write_exact(HANDLE h, const void* buf, size_t n)
{
    const auto* p = static_cast<const uint8_t*>(buf);
    size_t sent = 0;
    while (sent < n) {
        DWORD chunk = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(n - sent, 1u << 20));
        if (!WriteFile(h, p + sent, want, &chunk, nullptr) || chunk == 0)
            return false;
        sent += chunk;
    }
    return true;
}

bool read_exact_timeout(HANDLE h, void* buf, size_t n, DWORD timeout_ms, HANDLE process)
{
    if (timeout_ms == INFINITE)
        return read_exact(h, buf, n);
    auto* p = static_cast<uint8_t*>(buf);
    size_t got = 0;
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    while (got < n) {
        DWORD avail = 0;
        if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr))
            return false;
        if (avail > 0) {
            DWORD chunk = 0;
            const DWORD want = static_cast<DWORD>(std::min<size_t>(n - got, avail));
            if (!ReadFile(h, p + got, want, &chunk, nullptr) || chunk == 0)
                return false;
            got += chunk;
            continue;
        }
        if (GetTickCount64() >= deadline)
            return false;
        if (process) {
            DWORD state = 0;
            if (GetExitCodeProcess(process, &state) && state != STILL_ACTIVE)
                return false;
        }
        Sleep(1);
    }
    return true;
}

bool read_message(HANDLE h, std::vector<uint8_t>& payload, DWORD timeout_ms = INFINITE,
                  HANDLE process = nullptr)
{
    uint8_t hdr[4]{};
    if (!read_exact_timeout(h, hdr, 4, timeout_ms, process))
        return false;
    const uint32_t len = static_cast<uint32_t>(hdr[0]) | (static_cast<uint32_t>(hdr[1]) << 8) |
                         (static_cast<uint32_t>(hdr[2]) << 16) | (static_cast<uint32_t>(hdr[3]) << 24);
    if (len == 0 || len > kMaxMessage)
        return false;
    payload.resize(len);
    return read_exact_timeout(h, payload.data(), len, timeout_ms, process);
}

bool write_message(HANDLE h, const std::vector<uint8_t>& payload)
{
    if (payload.empty() || payload.size() > kMaxMessage)
        return false;
    const uint32_t len = static_cast<uint32_t>(payload.size());
    const uint8_t hdr[4] = { static_cast<uint8_t>(len & 0xFF), static_cast<uint8_t>((len >> 8) & 0xFF),
                             static_cast<uint8_t>((len >> 16) & 0xFF),
                             static_cast<uint8_t>((len >> 24) & 0xFF) };
    return write_exact(h, hdr, 4) && write_exact(h, payload.data(), payload.size());
}

// ---- helper process side: real shell IContextMenu session -----------------------------------

struct HostState {
    IContextMenu* menu = nullptr;
    IContextMenu2* menu2 = nullptr;
    IContextMenu3* menu3 = nullptr;
    HMENU popup = nullptr;  // root HMENU kept alive for lazy submenu population on hover
    HWND owner = nullptr;  // hidden top-level window owned by this helper process
};

void release_host_menu(HostState& st)
{
    if (st.popup) {
        DestroyMenu(st.popup);
        st.popup = nullptr;
    }
    if (st.menu3) {
        st.menu3->Release();
        st.menu3 = nullptr;
    }
    if (st.menu2) {
        st.menu2->Release();
        st.menu2 = nullptr;
    }
    if (st.menu) {
        st.menu->Release();
        st.menu = nullptr;
    }
}

LRESULT CALLBACK host_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    auto* st = reinterpret_cast<HostState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (st && (msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM || msg == WM_MEASUREITEM ||
               msg == WM_MENUCHAR)) {
        if (st->menu3) {
            LRESULT result = 0;
            if (SUCCEEDED(st->menu3->HandleMenuMsg2(msg, wp, lp, &result)))
                return result;
        } else if (st->menu2) {
            return st->menu2->HandleMenuMsg(msg, wp, lp);
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND create_owner_window(HWND reference, HostState* state)
{
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    const wchar_t* const kClass = L"LightExplorerShellMenuHostWindow";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = host_wnd_proc;
    wc.hInstance = inst;
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
    RECT rc{ 200, 200, 900, 700 };
    if (reference) {
        RECT ref{};
        if (GetWindowRect(reference, &ref) && ref.right > ref.left && ref.bottom > ref.top)
            rc = ref;
    }
    // Top-level but never shown: dialogs/property sheets owned by it center over the UI window;
    // killing the helper cannot leave the UI window disabled.
    HWND hwnd = CreateWindowExW(0, kClass, L"LightExplorerShellMenuHost", WS_POPUP, rc.left, rc.top,
                                rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, inst, nullptr);
    if (hwnd)
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    return hwnd;
}

void convert_menu_bitmap(HBITMAP hbmp, core::ShellMenuEntry& entry)
{
    if (!hbmp || reinterpret_cast<ULONG_PTR>(hbmp) <= 0xFFFF)
        return;
    BITMAP bm{};
    if (!GetObjectW(hbmp, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        bm.bmWidth > 256 || bm.bmHeight > 256)
        return;
    const int w = bm.bmWidth;
    const int h = bm.bmHeight;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    std::vector<uint32_t> pixels(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return;
    const int lines = GetDIBits(dc, hbmp, 0, static_cast<UINT>(h), pixels.data(), &bi, DIB_RGB_COLORS);
    DeleteDC(dc);
    if (lines <= 0)
        return;
    bool any_alpha = false;
    for (uint32_t px : pixels)
        if ((px >> 24) != 0) {
            any_alpha = true;
            break;
        }
    for (uint32_t& px : pixels) {
        const uint32_t a = any_alpha ? (px >> 24) : 255u;
        const uint32_t r = (px >> 16) & 0xFF;
        const uint32_t g = (px >> 8) & 0xFF;
        const uint32_t b = px & 0xFF;
        if (a == 255u) {
            px = 0xFF000000u | (r << 16) | (g << 8) | b;
        } else {
            const uint32_t pr = (r * a + 127) / 255;
            const uint32_t pg = (g * a + 127) / 255;
            const uint32_t pb = (b * a + 127) / 255;
            px = (a << 24) | (pr << 16) | (pg << 8) | pb;
        }
    }
    entry.icon_w = w;
    entry.icon_h = h;
    entry.icon_bgra = std::move(pixels);
}

// Reads only the direct children of one popup level. Submenus are marked has_submenu and stay
// empty until the UI asks for that exact path on hover (matching Explorer's lazy expansion):
// eagerly calling WM_INITMENUPOPUP on every WinRAR/7-Zip/LightCompressor/AIMP/Cast/Open-with
// submenu at right-click time loaded every extension's submenu work before the menu appeared.
void walk_menu_level(HMENU hm, std::vector<core::ShellMenuEntry>& dst)
{
    if (!hm)
        return;
    int count = GetMenuItemCount(hm);
    if (count < 0)
        return;
    count = std::min(count, 200);
    for (int i = 0; i < count && dst.size() < core::kShellMenuMaxEntries; ++i) {
        MENUITEMINFOW mii{};
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU | MIIM_BITMAP;
        if (!GetMenuItemInfoW(hm, static_cast<UINT>(i), TRUE, &mii))
            continue;
        core::ShellMenuEntry entry;
        entry.menu_index = static_cast<uint32_t>(i);
        if (mii.fType & MFT_SEPARATOR) {
            entry.separator = true;
            dst.push_back(std::move(entry));
            continue;
        }
        std::wstring text;
        const int len = GetMenuStringW(hm, static_cast<UINT>(i), nullptr, 0, MF_BYPOSITION);
        if (len > 0) {
            text.assign(static_cast<size_t>(len) + 1, L'\0');
            const int got = GetMenuStringW(hm, static_cast<UINT>(i), text.data(), len + 1, MF_BYPOSITION);
            text.resize(got > 0 ? static_cast<size_t>(got) : 0);
        }
        const size_t tab = text.find(L'\t');
        if (tab != std::wstring::npos) {
            entry.shortcut = core::trim(text.substr(tab + 1));
            text.resize(tab);
        }
        std::wstring clean;
        for (size_t c = 0; c < text.size(); ++c) {
            if (text[c] == L'&') {
                if (c + 1 < text.size() && text[c + 1] == L'&') {
                    clean.push_back(L'&');
                    ++c;
                }
                continue;
            }
            clean.push_back(text[c]);
        }
        entry.label = core::trim(clean);
        if (entry.label.empty() && !mii.hSubMenu)
            continue;
        entry.enabled = (mii.fState & (MF_GRAYED | MF_DISABLED)) == 0;
        entry.checked = (mii.fState & MF_CHECKED) != 0;
        entry.radio = (mii.fType & MFT_RADIOCHECK) != 0;
        entry.has_submenu = mii.hSubMenu != nullptr;
        if (mii.wID >= 1 && mii.wID <= 0x7FFF)
            entry.command_id = static_cast<uint32_t>(mii.wID - 1);
        convert_menu_bitmap(mii.hbmpItem, entry);
        dst.push_back(std::move(entry));
    }
}

bool host_enumerate(HostState& st, const std::vector<std::wstring>& paths,
                    const std::wstring& folder_path, HWND hwnd,
                    std::vector<core::ShellMenuEntry>& out)
{
    out.clear();
    release_host_menu(st);

    struct Pidl {
        PIDLIST_ABSOLUTE p = nullptr;
        ~Pidl()
        {
            if (p)
                CoTaskMemFree(p);
        }
        Pidl() = default;
        Pidl(const Pidl&) = delete;
        Pidl& operator=(const Pidl&) = delete;
    };
    auto parse = [](const std::wstring& path, PIDLIST_ABSOLUTE* pidl) {
        *pidl = nullptr;
        if (path.empty())
            return false;
        SFGAOF attrs = 0;
        return SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, pidl, 0, &attrs)) && *pidl;
    };

    IContextMenu* menu = nullptr;
    if (paths.empty()) {
        if (folder_path.empty())
            return false;
        // The folder background menu is the folder view's IContextMenu: GetUIObjectOf with zero
        // items fails for filesystem folders, CreateViewObject is the documented shell path.
        // This PC is a virtual namespace root ("::thispc" in the app) parsed via its CLSID.
        std::wstring parse_path = folder_path;
        if (core::is_this_pc(parse_path))
            parse_path = L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
        Pidl folder;
        if (!parse(parse_path, &folder.p))
            return false;
        IShellFolder* sf = nullptr;
        if (FAILED(SHBindToObject(nullptr, folder.p, nullptr, IID_IShellFolder,
                                  reinterpret_cast<void**>(&sf))) ||
            !sf)
            return false;
        HRESULT hr = sf->CreateViewObject(hwnd, IID_IContextMenu, reinterpret_cast<void**>(&menu));
        if (FAILED(hr) || !menu) {
            menu = nullptr;
            hr = sf->GetUIObjectOf(hwnd, 0, nullptr, IID_IContextMenu, nullptr,
                                   reinterpret_cast<void**>(&menu));
        }
        sf->Release();
        if (FAILED(hr) || !menu)
            return false;
    } else {
        std::vector<std::unique_ptr<Pidl>> abs;
        for (const auto& path : paths) {
            auto pidl = std::make_unique<Pidl>();
            if (!parse(path, &pidl->p))
                break;
            abs.push_back(std::move(pidl));
        }
        if (abs.empty())
            return false;
        bool same_parent = true;
        for (size_t i = 1; i < abs.size(); ++i) {
            if (!core::iequals(core::parent_path(paths[i]), core::parent_path(paths[0]))) {
                same_parent = false;
                break;
            }
        }
        if (!same_parent)
            abs.resize(1);
        IShellFolder* parent = nullptr;
        PCUITEMID_CHILD first = nullptr;
        if (FAILED(SHBindToParent(abs[0]->p, IID_IShellFolder, reinterpret_cast<void**>(&parent),
                                  &first)) ||
            !parent)
            return false;
        std::vector<PCUITEMID_CHILD> children;
        children.reserve(abs.size());
        for (const auto& a : abs) {
            if (PCUITEMID_CHILD child = ILFindLastID(reinterpret_cast<PCUIDLIST_RELATIVE>(a->p)))
                children.push_back(child);
        }
        HRESULT hr = E_FAIL;
        if (!children.empty())
            hr = parent->GetUIObjectOf(hwnd, static_cast<UINT>(children.size()), children.data(),
                                       IID_IContextMenu, nullptr, reinterpret_cast<void**>(&menu));
        parent->Release();
        if (FAILED(hr) || !menu)
            return false;
    }

    HMENU popup = CreatePopupMenu();
    if (!popup) {
        menu->Release();
        return false;
    }
    const UINT id_first = 1;
    const UINT id_last = 0x7FFF;
    bool ok = false;
    IContextMenu2* menu2 = nullptr;
    IContextMenu3* menu3 = nullptr;
    if (SUCCEEDED(menu->QueryInterface(IID_IContextMenu3, reinterpret_cast<void**>(&menu3))) && menu3) {
        menu2 = nullptr;
    } else {
        menu3 = nullptr;
        if (SUCCEEDED(menu->QueryInterface(IID_IContextMenu2, reinterpret_cast<void**>(&menu2))) && menu2)
            menu3 = nullptr;
    }
    // Shell extensions (notably the "New" and "Give access to" submenus) populate their items
    // and owner-drawn entries in response to IContextMenu2/3 HandleMenuMsg(WM_INITMENUPOPUP).
    auto init_popup = [&](HMENU hm, int pos) {
        const WPARAM wp = reinterpret_cast<WPARAM>(hm);
        const LPARAM lp = MAKELPARAM(pos, FALSE);
        if (menu3)
            menu3->HandleMenuMsg2(WM_INITMENUPOPUP, wp, lp, nullptr);
        else if (menu2)
            menu2->HandleMenuMsg(WM_INITMENUPOPUP, wp, lp);
    };
    if (SUCCEEDED(menu->QueryContextMenu(popup, 0, id_first, id_last, CMF_NORMAL | CMF_EXPLORE))) {
        init_popup(popup, 0);
        // Top-level only: submenu HandleMenuMsg work is deferred until the user hovers/opens
        // that submenu (see host_submenu), which removes the multi-extension startup pause.
        walk_menu_level(popup, out);
        bool has_item = false;
        for (const auto& e : out) {
            if (!e.separator) {
                has_item = true;
                break;
            }
        }
        ok = has_item;
    }
    if (ok) {
        st.menu = menu;
        st.menu2 = menu2;
        st.menu3 = menu3;
        st.popup = popup;  // stays alive for lazy submenu population
    } else {
        DestroyMenu(popup);
        out.clear();
        menu->Release();
        if (menu2)
            menu2->Release();
        if (menu3)
            menu3->Release();
    }
    return ok;
}

bool host_submenu(HostState& st, const std::vector<uint32_t>& path,
                  std::vector<core::ShellMenuEntry>& out)
{
    out.clear();
    if (!st.popup || path.empty())
        return false;
    HMENU hm = st.popup;
    for (uint32_t idx : path) {
        const int count = GetMenuItemCount(hm);
        if (count < 0 || idx >= static_cast<uint32_t>(count))
            return false;
        MENUITEMINFOW mii{};
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_FTYPE | MIIM_SUBMENU;
        if (!GetMenuItemInfoW(hm, idx, TRUE, &mii) || !mii.hSubMenu || (mii.fType & MFT_SEPARATOR))
            return false;
        hm = mii.hSubMenu;
        // Let the extension populate this exact submenu now that it is being opened.
        const WPARAM wp = reinterpret_cast<WPARAM>(hm);
        const LPARAM lp = MAKELPARAM(idx, FALSE);
        if (st.menu3)
            st.menu3->HandleMenuMsg2(WM_INITMENUPOPUP, wp, lp, nullptr);
        else if (st.menu2)
            st.menu2->HandleMenuMsg(WM_INITMENUPOPUP, wp, lp);
    }
    walk_menu_level(hm, out);
    bool has_item = false;
    for (const auto& e : out) {
        if (!e.separator) {
            has_item = true;
            break;
        }
    }
    if (!has_item) {
        out.clear();
        return false;
    }
    return true;
}

bool host_invoke(HostState& st, uint32_t command_id)
{
    if (!st.menu)
        return false;
    if (st.menu2) {
        st.menu2->Release();
        st.menu2 = nullptr;
    }
    if (st.menu3) {
        st.menu3->Release();
        st.menu3 = nullptr;
    }
    IContextMenu* menu = st.menu;
    st.menu = nullptr;
    CMINVOKECOMMANDINFOEX info{};
    info.cbSize = sizeof(info);
    info.fMask = CMIC_MASK_UNICODE;
    info.hwnd = st.owner;
    info.lpVerb = MAKEINTRESOURCEA(command_id);
    info.lpVerbW = MAKEINTRESOURCEW(command_id);
    info.nShow = SW_SHOWNORMAL;
    const HRESULT hr = menu->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&info));
    menu->Release();
    CoFreeUnusedLibrariesEx(0, 0);
    return SUCCEEDED(hr);
}

}  // namespace

int run_shell_menu_host(void* in_handle, void* out_handle)
{
    HANDLE in = static_cast<HANDLE>(in_handle);
    HANDLE out = static_cast<HANDLE>(out_handle);
    if (!in || !out || in == INVALID_HANDLE_VALUE || out == INVALID_HANDLE_VALUE)
        return 1;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    HostState st;
    std::vector<uint8_t> payload;
    while (read_message(in, payload)) {
        core::ShellMenuRequest req;
        if (!core::decode_shell_menu_request(payload.data(), payload.size(), req))
            break;
        if (req.type == core::ShellMenuRequestType::Enumerate) {
            if (!st.owner) {
                st.owner = create_owner_window(
                    reinterpret_cast<HWND>(static_cast<uintptr_t>(req.owner_hwnd)), &st);
            }
            std::vector<core::ShellMenuEntry> entries;
            const bool ok = st.owner && host_enumerate(st, req.paths, req.folder_path, st.owner, entries);
            if (!write_message(out, core::encode_shell_menu_entries(ok, entries)))
                break;
            if (!ok)
                break;
        } else if (req.type == core::ShellMenuRequestType::EnumerateSubmenu) {
            std::vector<core::ShellMenuEntry> entries;
            const bool ok = host_submenu(st, req.submenu_path, entries);
            if (!write_message(out, core::encode_shell_menu_entries(ok, entries)))
                break;
            // An empty/failed submenu keeps the root session alive for other submenus.
        } else if (req.type == core::ShellMenuRequestType::Invoke) {
            const bool ok = host_invoke(st, req.command_id);
            write_message(out, core::encode_shell_menu_invoke_reply(ok));
            break;
        } else {
            break;
        }
    }
    release_host_menu(st);
    if (st.owner)
        DestroyWindow(st.owner);
    if (SUCCEEDED(com))
        CoUninitialize();
    return 0;
}

// ---- UI-process side: spawn helper, relay requests, kill on close ---------------------------

struct ShellMenuHostClient::Impl {
    static constexpr uint64_t kIdleKeepAliveMs = 15000;  // warm helper reuse between right-clicks
    std::mutex mu;
    std::thread reaper;
    std::atomic<bool> stop_reaper{ false };
    uint64_t idle_deadline = 0;
    HANDLE process = nullptr;
    HANDLE in_write = nullptr;  // parent end -> helper command pipe
    HANDLE out_read = nullptr;  // helper response pipe -> parent end

    ~Impl() { shutdown(); }

    void close_pipes_locked()
    {
        if (in_write) {
            CloseHandle(in_write);
            in_write = nullptr;
        }
        if (out_read) {
            CloseHandle(out_read);
            out_read = nullptr;
        }
    }

    void terminate_locked()
    {
        if (process) {
            TerminateProcess(process, 0);
            WaitForSingleObject(process, 500);
            CloseHandle(process);
            process = nullptr;
        }
        close_pipes_locked();
    }

    void shutdown()
    {
        stop_reaper.store(true);
        if (reaper.joinable())
            reaper.join();
        std::lock_guard<std::mutex> lk(mu);
        terminate_locked();
    }

    bool alive_locked()
    {
        if (!process || !in_write || !out_read)
            return false;
        DWORD code = 0;
        if (GetExitCodeProcess(process, &code) && code != STILL_ACTIVE) {
            close_pipes_locked();
            process = nullptr;
            return false;
        }
        return true;
    }

    void start_reaper_locked()
    {
        if (reaper.joinable())
            return;
        reaper = std::thread([this]() {
            while (!stop_reaper.load()) {
                Sleep(100);
                if (stop_reaper.load())
                    break;
                std::lock_guard<std::mutex> lk(mu);
                if (idle_deadline != 0 && GetTickCount64() >= idle_deadline) {
                    terminate_locked();
                    idle_deadline = 0;
                }
            }
        });
    }

    // Menu closed/cancelled: keep the helper (and the shell extensions it already loaded) warm
    // for a short idle window so the next right-click does not cold-start every extension again;
    // the reaper kills it after kIdleKeepAliveMs so memory is not retained long-term.
    void mark_idle()
    {
        std::lock_guard<std::mutex> lk(mu);
        if (!alive_locked())
            return;
        idle_deadline = GetTickCount64() + kIdleKeepAliveMs;
        start_reaper_locked();
    }

    void terminate()
    {
        std::lock_guard<std::mutex> lk(mu);
        idle_deadline = 0;
        terminate_locked();
    }

    bool spawn_locked()
    {
        wchar_t exe[MAX_PATH * 4]{};
        const DWORD exe_len = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
        if (exe_len == 0 || exe_len >= std::size(exe))
            return false;
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE child_in = nullptr;
        HANDLE parent_in = nullptr;
        HANDLE parent_out = nullptr;
        HANDLE child_out = nullptr;
        if (!CreatePipe(&child_in, &parent_in, &sa, 0))
            return false;
        if (!CreatePipe(&parent_out, &child_out, &sa, 0)) {
            CloseHandle(child_in);
            CloseHandle(parent_in);
            return false;
        }
        SetHandleInformation(parent_in, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(parent_out, HANDLE_FLAG_INHERIT, 0);
        HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
        const std::wstring cmd = L"\"" + std::wstring(exe, exe_len) + L"\" --shell-menu-host " +
                                 std::to_wstring(reinterpret_cast<uintptr_t>(child_in)) + L" " +
                                 std::to_wstring(reinterpret_cast<uintptr_t>(child_out));
        std::vector<wchar_t> cmdline(cmd.begin(), cmd.end());
        cmdline.push_back(L'\0');
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = nul ? nul : child_in;
        si.hStdOutput = nul ? nul : child_out;
        si.hStdError = nul ? nul : child_out;
        PROCESS_INFORMATION pi{};
        const BOOL created = CreateProcessW(exe, cmdline.data(), nullptr, nullptr, TRUE,
                                            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, nullptr,
                                            nullptr, &si, &pi);
        CloseHandle(child_in);
        CloseHandle(child_out);
        if (nul)
            CloseHandle(nul);
        if (!created) {
            CloseHandle(parent_in);
            CloseHandle(parent_out);
            return false;
        }
        CloseHandle(pi.hThread);
        process = pi.hProcess;
        in_write = parent_in;
        out_read = parent_out;
        return true;
    }
};

ShellMenuHostClient::ShellMenuHostClient() : impl_(std::make_unique<Impl>()) {}
ShellMenuHostClient::~ShellMenuHostClient() = default;

void ShellMenuHostClient::release()
{
    if (impl_)
        impl_->mark_idle();
}

bool ShellMenuHostClient::enumerate(uint64_t owner_hwnd, const std::vector<std::wstring>& paths,
                                    const std::wstring& folder_path,
                                    std::vector<core::ShellMenuEntry>& out)
{
    out.clear();
    if (!impl_)
        impl_ = std::make_unique<Impl>();
    core::ShellMenuRequest req;
    req.type = core::ShellMenuRequestType::Enumerate;
    req.owner_hwnd = owner_hwnd;
    req.paths = paths;
    req.folder_path = folder_path;
    const std::vector<uint8_t> request = core::encode_shell_menu_request(req);
    std::vector<uint8_t> payload;
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->idle_deadline = 0;
    bool cold = !impl_->alive_locked();
    if (cold) {
        impl_->terminate_locked();
        if (!impl_->spawn_locked())
            return false;
    }
    auto request_entries = [&](std::vector<core::ShellMenuEntry>& dst) -> bool {
        payload.clear();
        if (!write_message(impl_->in_write, request) ||
            !read_message(impl_->out_read, payload, kEnumerateTimeoutMs, impl_->process)) {
            impl_->terminate_locked();
            return false;
        }
        bool ok = false;
        if (!core::decode_shell_menu_entries(payload.data(), payload.size(), ok, dst) || !ok) {
            dst.clear();
            impl_->terminate_locked();
            return false;
        }
        return true;
    };
    if (cold) {
        // First request in a fresh helper process can miss shell handlers that only register
        // themselves once the shell's handler cache warms up (observed: "Edit with Clipchamp"
        // appeared only on the second menu). Prime the same helper once with a discarded pass
        // so the menu shown on the very first right-click matches every warm one.
        std::vector<core::ShellMenuEntry> warmup;
        if (!request_entries(warmup))
            return false;
    }
    if (!request_entries(out)) {
        out.clear();
        return false;
    }
    return true;
}

bool ShellMenuHostClient::enumerate_submenu(const std::vector<uint32_t>& path,
                                            std::vector<core::ShellMenuEntry>& out)
{
    out.clear();
    if (!impl_ || path.empty())
        return false;
    core::ShellMenuRequest req;
    req.type = core::ShellMenuRequestType::EnumerateSubmenu;
    req.submenu_path = path;
    const std::vector<uint8_t> request = core::encode_shell_menu_request(req);
    std::vector<uint8_t> payload;
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->alive_locked())
        return false;
    if (!write_message(impl_->in_write, request) ||
        !read_message(impl_->out_read, payload, kSubmenuTimeoutMs, impl_->process)) {
        impl_->terminate_locked();
        return false;
    }
    bool ok = false;
    if (!core::decode_shell_menu_entries(payload.data(), payload.size(), ok, out)) {
        out.clear();
        impl_->terminate_locked();
        return false;
    }
    if (!ok)
        out.clear();
    return ok;
}

bool ShellMenuHostClient::invoke(uint32_t command_id)
{
    if (!impl_)
        return false;
    core::ShellMenuRequest req;
    req.type = core::ShellMenuRequestType::Invoke;
    req.command_id = command_id;
    const std::vector<uint8_t> request = core::encode_shell_menu_request(req);
    std::vector<uint8_t> payload;
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->alive_locked())
        return false;
    bool ok = false;
    if (write_message(impl_->in_write, request) && read_message(impl_->out_read, payload)) {
        if (!core::decode_shell_menu_invoke_reply(payload.data(), payload.size(), ok))
            ok = false;
    }
    // The helper exits right after replying; terminate/reap it (or kill a lingering handler).
    impl_->terminate_locked();
    return ok;
}

}  // namespace platform
