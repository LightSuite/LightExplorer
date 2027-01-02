#include "shell_menu_host.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <list>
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
constexpr uint32_t kMaxSessions = core::kShellMenuMaxSessions;

uint32_t now_us()
{
    static const LARGE_INTEGER freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<uint32_t>(static_cast<double>(c.QuadPart) * 1e6 /
                                 static_cast<double>(freq.QuadPart > 0 ? freq.QuadPart : 1));
}
uint32_t elapsed_us(uint32_t since) { return now_us() - since; }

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
    unsigned spins = 0;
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
            spins = 0;
            continue;
        }
        if (GetTickCount64() >= deadline)
            return false;
        if (process) {
            DWORD state = 0;
            if (GetExitCodeProcess(process, &state) && state != STILL_ACTIVE)
                return false;
        }
        // Yield briefly first so a fast warm reply is not delayed by 1 ms poll ticks.
        if (spins++ < 400)
            SwitchToThread();
        else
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
void walk_menu_level(HMENU hm, std::vector<core::ShellMenuEntry>& dst, bool include_icons = true,
                     uint32_t* icon_us = nullptr)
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
        if (include_icons && mii.hbmpItem) {
            const uint32_t t0 = now_us();
            convert_menu_bitmap(mii.hbmpItem, entry);
            if (icon_us)
                *icon_us += elapsed_us(t0);
        }
        dst.push_back(std::move(entry));
    }
}

bool host_enumerate(HostState& st, const std::vector<std::wstring>& paths,
                    const std::wstring& folder_path, HWND hwnd, bool include_icons,
                    std::vector<core::ShellMenuEntry>& out, core::ShellMenuTimings& timings)
{
    out.clear();
    release_host_menu(st);
    st.owner = hwnd;
    const uint32_t t_start = now_us();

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
    const HRESULT query_hr = menu->QueryContextMenu(popup, 0, id_first, id_last, CMF_NORMAL | CMF_EXPLORE);
    if (SUCCEEDED(query_hr))
        init_popup(popup, 0);
    timings.query_us = elapsed_us(t_start);
    if (SUCCEEDED(query_hr)) {
        // Top-level only: submenu HandleMenuMsg work is deferred until the user hovers/opens
        // that submenu (see host_submenu), which removes the multi-extension startup pause.
        const uint32_t walk_start = now_us();
        uint32_t icon_us = 0;
        walk_menu_level(popup, out, include_icons, &icon_us);
        timings.walk_us = elapsed_us(walk_start);
        timings.icon_us = icon_us;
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
                  std::vector<core::ShellMenuEntry>& out, bool include_icons,
                  uint32_t* host_us)
{
    out.clear();
    const uint32_t t0 = now_us();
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
    walk_menu_level(hm, out, include_icons);
    if (host_us)
        *host_us = elapsed_us(t0);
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
    std::array<HostState, kMaxSessions> sessions;
    HWND owner = nullptr;
    std::vector<uint8_t> payload;
    bool quit = false;
    while (!quit && read_message(in, payload)) {
        core::ShellMenuRequest req;
        if (!core::decode_shell_menu_request(payload.data(), payload.size(), req))
            break;
        const uint32_t slot = req.session < kMaxSessions ? req.session : 0;
        HostState& st = sessions[slot];
        if (req.type == core::ShellMenuRequestType::Enumerate) {
            core::ShellMenuTimings timings;
            const uint32_t req_start = now_us();
            if (!owner) {
                const uint32_t t0 = now_us();
                owner = create_owner_window(
                    reinterpret_cast<HWND>(static_cast<uintptr_t>(req.owner_hwnd)), &st);
                timings.owner_us = elapsed_us(t0);
            }
            std::vector<core::ShellMenuEntry> entries;
            const bool ok = owner && host_enumerate(st, req.paths, req.folder_path, owner,
                                                    req.include_icons, entries, timings);
            timings.host_total_us = elapsed_us(req_start);
            if (!write_message(out, core::encode_shell_menu_entries(ok, entries, &timings)))
                break;
            if (!ok)
                quit = true;
        } else if (req.type == core::ShellMenuRequestType::EnumerateSubmenu) {
            core::ShellMenuTimings timings;
            const uint32_t req_start = now_us();
            std::vector<core::ShellMenuEntry> entries;
            const bool ok = host_submenu(st, req.submenu_path, entries, req.include_icons,
                                         &timings.submenu_host_us);
            timings.host_total_us = elapsed_us(req_start);
            if (!write_message(out, core::encode_shell_menu_entries(ok, entries, &timings)))
                break;
            // An empty/failed submenu keeps the root session alive for other submenus.
        } else if (req.type == core::ShellMenuRequestType::Invoke) {
            const bool ok = host_invoke(st, req.command_id);
            write_message(out, core::encode_shell_menu_invoke_reply(ok));
            // A session is single-use after Invoke; keep the process alive for other cached
            // sessions unless the client closes the pipes.
        } else {
            break;
        }
    }
    for (HostState& st : sessions)
        release_host_menu(st);
    if (owner)
        DestroyWindow(owner);
    if (SUCCEEDED(com))
        CoUninitialize();
    return 0;
}

// ---- UI-process side: spawn helper, relay requests, kill on close ---------------------------

namespace {
uint64_t fs_stamp(const std::vector<std::wstring>& paths, const std::wstring& folder)
{
    uint64_t h = 1469598103934665603ULL;
    auto mix = [&](const void* data, size_t bytes) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < bytes; ++i) {
            h ^= p[i];
            h *= 1099511628211ULL;
        }
    };
    auto add_path = [&](const std::wstring& p) {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!p.empty() && GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) {
            const uint64_t mtime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                                   fad.ftLastWriteTime.dwLowDateTime;
            const uint64_t size = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
            mix(&mtime, sizeof(mtime));
            mix(&size, sizeof(size));
            mix(&fad.dwFileAttributes, sizeof(fad.dwFileAttributes));
        } else {
            const uint32_t missing = 0xFFFFFFFFu;
            mix(&missing, sizeof(missing));
        }
    };
    if (paths.empty()) {
        add_path(folder);
    } else {
        for (const auto& p : paths)
            add_path(p);
    }
    return h;
}
}  // namespace

struct ShellMenuHostClient::Impl {
    static constexpr uint64_t kIdleKeepAliveMs = 120000;   // keep warm while window is alive (2 min idle)
    static constexpr uint64_t kPrefetchCacheTtlMs = 120000; // cached prefetched root entries
    static constexpr size_t kMaxCacheKeys = 2;
    struct PrefetchRequest {
        bool pending = false;
        uint64_t gen = 0;
        uint64_t owner = 0;
        uint32_t delay_ms = 180;
        bool include_icons = true;
        uint64_t extra_state = 0;
        uint32_t clip = 0;
        std::vector<std::wstring> paths;
        std::wstring folder;
    };
    struct CacheEntry {
        std::vector<std::wstring> paths;
        std::wstring folder;
        bool include_icons = true;
        uint32_t session = 0;
        uint32_t clip = 0;
        uint64_t extra_state = 0;
        uint64_t stamp = 0;
        ULONGLONG time = 0;
        std::vector<core::ShellMenuEntry> entries;
        core::ShellMenuTimings host_timings;
    };
    std::mutex mu;
    std::condition_variable prefetch_cv;
    std::condition_variable reaper_cv;
    std::thread reaper;
    std::thread prefetch_thread;
    std::atomic<bool> stop_reaper{ false };
    bool prefetch_stop = false;
    bool prefetch_running = false;
    uint64_t idle_deadline = 0;
    HANDLE process = nullptr;
    HANDLE in_write = nullptr;  // parent end -> helper command pipe
    HANDLE out_read = nullptr;  // helper response pipe -> parent end
    PrefetchRequest pending;
    std::list<CacheEntry> cache;
    uint32_t active_session = 0;
    bool menu_active = false;
    bool last_from_cache = false;
    core::ShellMenuTimings last_timings;

    ~Impl() { shutdown(); }

    static bool same_paths(const std::vector<std::wstring>& a, const std::vector<std::wstring>& b)
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (!core::iequals(a[i], b[i]))
                return false;
        return true;
    }

    static bool cache_matches(const CacheEntry& e, const std::vector<std::wstring>& paths,
                              const std::wstring& folder, bool include_icons, uint32_t clip,
                              uint64_t extra, uint64_t stamp)
    {
        return e.include_icons == include_icons && e.clip == clip && e.extra_state == extra &&
               e.stamp == stamp && same_paths(e.paths, paths) &&
               core::iequals(e.folder, folder) &&
               GetTickCount64() - e.time <= kPrefetchCacheTtlMs;
    }

    std::list<CacheEntry>::iterator find_cache_locked(const std::vector<std::wstring>& paths,
                                                       const std::wstring& folder,
                                                       bool include_icons, uint32_t clip,
                                                       uint64_t extra, uint64_t stamp)
    {
        const ULONGLONG now = GetTickCount64();
        for (auto it = cache.begin(); it != cache.end();) {
            if (now - it->time > kPrefetchCacheTtlMs) {
                it = cache.erase(it);
                continue;
            }
            if (cache_matches(*it, paths, folder, include_icons, clip, extra, stamp))
                return it;
            ++it;
        }
        return cache.end();
    }

    // Picks a helper session slot not bound to a cached entry (evicting the oldest cache entry
    // when all slots are busy) so a new prefetch/enumeration never invalidates another cached key.
    uint32_t allocate_session_locked()
    {
        for (uint32_t s = 0; s < kMaxSessions; ++s) {
            bool used = false;
            for (const auto& e : cache) {
                if (e.session == s) {
                    used = true;
                    break;
                }
            }
            if (!used)
                return s;
        }
        if (!cache.empty()) {
            const uint32_t s = cache.back().session;
            cache.pop_back();
            return s;
        }
        return 0;
    }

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
        cache.clear();
        active_session = 0;
    }

    void shutdown()
    {
        stop_reaper.store(true);
        {
            std::lock_guard<std::mutex> lk(mu);
            prefetch_stop = true;
            pending.pending = false;
            pending.gen++;
            cache.clear();
            prefetch_cv.notify_all();
            reaper_cv.notify_all();
        }
        if (reaper.joinable())
            reaper.join();
        if (prefetch_thread.joinable())
            prefetch_thread.join();
        std::lock_guard<std::mutex> lk(mu);
        cache.clear();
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

    // Synchronous helper round-trip using a specific session slot. Caller must not hold mu.
    bool enumerate_uncached(uint64_t owner_hwnd, const std::vector<std::wstring>& paths,
                            const std::wstring& folder_path, bool include_icons,
                            uint32_t session, std::vector<core::ShellMenuEntry>& out,
                            core::ShellMenuTimings& timings)
    {
        out.clear();
        timings = core::ShellMenuTimings{};
        core::ShellMenuRequest req;
        req.type = core::ShellMenuRequestType::Enumerate;
        req.session = session;
        req.include_icons = include_icons;
        req.owner_hwnd = owner_hwnd;
        req.paths = paths;
        req.folder_path = folder_path;
        const std::vector<uint8_t> request = core::encode_shell_menu_request(req);
        std::vector<uint8_t> payload;
        std::lock_guard<std::mutex> lk(mu);
        idle_deadline = 0;
        bool cold = !alive_locked();
        std::vector<uint8_t> warm_request;
        if (include_icons && cold) {
            core::ShellMenuRequest warm_req = req;
            warm_req.include_icons = false;
            warm_request = core::encode_shell_menu_request(warm_req);
        }
        if (cold) {
            terminate_locked();
            const uint32_t sp0 = now_us();
            const bool spawned = spawn_locked();
            timings.spawn_us = elapsed_us(sp0);
            if (!spawned)
                return false;
        }
        auto request_entries = [&](const std::vector<uint8_t>& bytes,
                                   std::vector<core::ShellMenuEntry>& dst,
                                   core::ShellMenuTimings& rt) -> bool {
            payload.clear();
            const uint32_t pipe0 = now_us();
            if (!write_message(in_write, bytes) ||
                !read_message(out_read, payload, kEnumerateTimeoutMs, process)) {
                terminate_locked();
                return false;
            }
            timings.pipe_us += elapsed_us(pipe0);
            bool ok = false;
            const uint32_t dec0 = now_us();
            if (!core::decode_shell_menu_entries(payload.data(), payload.size(), ok, dst, &rt) || !ok) {
                dst.clear();
                timings.decode_us += elapsed_us(dec0);
                terminate_locked();
                return false;
            }
            timings.decode_us += elapsed_us(dec0);
            return true;
        };
        if (cold) {
            // First request in a fresh helper process can miss shell handlers that only register
            // themselves once the shell's handler cache warms up. Prime the same helper once.
            // For the icon-less modern prefetch path the first pass already carries every curated
            // entry (missing late third-party handlers are hidden behind Show more options), so
            // it is used directly instead of paying a second QueryContextMenu round-trip.
            core::ShellMenuTimings warm_t;
            std::vector<core::ShellMenuEntry> warmup;
            const bool warm_ok =
                request_entries(warm_request.empty() ? request : warm_request, warmup, warm_t);
            if (!warm_ok)
                return false;
            if (!include_icons) {
                out = std::move(warmup);
                timings.owner_us = warm_t.owner_us;
                timings.query_us = warm_t.query_us;
                timings.walk_us = warm_t.walk_us;
                timings.icon_us = warm_t.icon_us;
                timings.host_total_us = warm_t.host_total_us;
                return true;
            }
        }
        core::ShellMenuTimings resp;
        if (!request_entries(request, out, resp)) {
            out.clear();
            return false;
        }
        timings.owner_us = resp.owner_us;
        timings.query_us = resp.query_us;
        timings.walk_us = resp.walk_us;
        timings.icon_us = resp.icon_us;
        timings.host_total_us = resp.host_total_us;
        return true;
    }

    void prefetch_loop()
    {
        std::unique_lock<std::mutex> lk(mu);
        while (!prefetch_stop) {
            prefetch_cv.wait(lk, [&] {
                return prefetch_stop || (!menu_active && pending.pending);
            });
            if (prefetch_stop)
                break;
            // Debounce: coalesce rapid hover/navigation/selection changes into the latest request.
            while (!prefetch_stop && !menu_active && pending.pending) {
                const uint64_t gen = pending.gen;
                const auto delay = std::chrono::milliseconds(
                    std::max<uint32_t>(0, pending.delay_ms));
                const bool notified = prefetch_cv.wait_for(lk, delay) != std::cv_status::timeout;
                if (!notified)
                    break;
                if (!pending.pending || pending.gen != gen)
                    continue;
            }
            if (prefetch_stop)
                break;
            if (!pending.pending || menu_active)
                continue;
            PrefetchRequest req = pending;
            pending.pending = false;
            const uint64_t gen = req.gen;
            // Filesystem/clipboard probes never run under the client mutex the UI thread locks
            // from mouse_move; a newer hover/navigation request cancels this stale enumerate.
            lk.unlock();
            const uint32_t clip = GetClipboardSequenceNumber();
            const uint64_t stamp = fs_stamp(req.paths, req.folder);
            lk.lock();
            if (prefetch_stop || menu_active || pending.pending || pending.gen != gen)
                continue;
            if (find_cache_locked(req.paths, req.folder, req.include_icons, clip, req.extra_state,
                                  stamp) != cache.end())
                continue;
            const uint32_t slot = allocate_session_locked();
            prefetch_running = true;
            lk.unlock();
            core::ShellMenuTimings timings;
            std::vector<core::ShellMenuEntry> entries;
            const bool ok = enumerate_uncached(req.owner, req.paths, req.folder, req.include_icons,
                                               slot, entries, timings);
            bool has_item = false;
            for (const auto& e : entries) {
                if (!e.separator) {
                    has_item = true;
                    break;
                }
            }
            lk.lock();
            prefetch_running = false;
            if (ok && has_item && !prefetch_stop && !menu_active && pending.gen == gen) {
                join_cache_locked(req.paths, req.folder, req.include_icons, clip,
                                  req.extra_state, stamp, slot, std::move(entries), timings);
            }
        }
    }

    void join_cache_locked(const std::vector<std::wstring>& paths, const std::wstring& folder,
                           bool include_icons, uint32_t clip, uint64_t extra, uint64_t stamp,
                           uint32_t slot, std::vector<core::ShellMenuEntry> entries,
                           const core::ShellMenuTimings& timings)
    {
        for (auto it = cache.begin(); it != cache.end();) {
            if (same_paths(it->paths, paths) && core::iequals(it->folder, folder) &&
                it->include_icons == include_icons) {
                it = cache.erase(it);
            } else {
                ++it;
            }
        }
        CacheEntry e;
        e.paths = paths;
        e.folder = folder;
        e.include_icons = include_icons;
        e.session = slot;
        e.clip = clip;
        e.extra_state = extra;
        e.stamp = stamp;
        e.time = GetTickCount64();
        e.entries = std::move(entries);
        e.host_timings = timings;
        cache.push_front(std::move(e));
        while (cache.size() > kMaxCacheKeys)
            cache.pop_back();
    }

    void start_reaper_locked()
    {
        if (reaper.joinable())
            return;
        reaper = std::thread([this]() {
            std::unique_lock<std::mutex> lk(mu);
            while (!stop_reaper.load()) {
                if (idle_deadline == 0) {
                    reaper_cv.wait(lk, [&] {
                        return stop_reaper.load() || idle_deadline != 0;
                    });
                    continue;
                }
                const ULONGLONG now = GetTickCount64();
                if (now >= idle_deadline) {
                    terminate_locked();
                    idle_deadline = 0;
                    continue;
                }
                reaper_cv.wait_for(lk, std::chrono::milliseconds(idle_deadline - now));
            }
        });
    }

    void mark_idle()
    {
        std::lock_guard<std::mutex> lk(mu);
        menu_active = false;
        if (!alive_locked())
            return;
        idle_deadline = GetTickCount64() + kIdleKeepAliveMs;
        start_reaper_locked();
        prefetch_cv.notify_all();
        reaper_cv.notify_all();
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

void ShellMenuHostClient::prefetch(uint64_t owner_hwnd, const std::vector<std::wstring>& paths,
                                   const std::wstring& folder_path, uint32_t debounce_ms,
                                   bool include_icons, uint64_t extra_state)
{
    if (!impl_)
        impl_ = std::make_unique<Impl>();
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->pending.pending = true;
    impl_->pending.gen++;
    impl_->pending.owner = owner_hwnd;
    impl_->pending.paths = paths;
    impl_->pending.folder = folder_path;
    impl_->pending.delay_ms = debounce_ms;
    impl_->pending.include_icons = include_icons;
    impl_->pending.extra_state = extra_state;
    impl_->pending.clip = GetClipboardSequenceNumber();
    if (!impl_->prefetch_thread.joinable())
        impl_->prefetch_thread = std::thread([this]() { impl_->prefetch_loop(); });
    impl_->prefetch_cv.notify_all();
}

void ShellMenuHostClient::cancel_pending_prefetch()
{
    if (!impl_)
        return;
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->pending.pending = false;
    impl_->pending.gen++;
    impl_->prefetch_cv.notify_all();
}

void ShellMenuHostClient::cancel_prefetch()
{
    if (!impl_)
        return;
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->pending.pending = false;
    impl_->pending.gen++;
    impl_->cache.clear();
    impl_->prefetch_cv.notify_all();
}

bool ShellMenuHostClient::prefetch_ready() const
{
    if (!impl_)
        return false;
    std::lock_guard<std::mutex> lk(impl_->mu);
    return !impl_->pending.pending && !impl_->prefetch_running && !impl_->cache.empty();
}

bool ShellMenuHostClient::has_live_helper() const
{
    if (!impl_)
        return false;
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->alive_locked();
}

bool ShellMenuHostClient::is_prefetch_busy() const
{
    if (!impl_)
        return false;
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->prefetch_running;
}

bool ShellMenuHostClient::last_enumerate_from_cache() const
{
    if (!impl_)
        return false;
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->last_from_cache;
}

core::ShellMenuTimings ShellMenuHostClient::last_timings() const
{
    if (!impl_)
        return core::ShellMenuTimings{};
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->last_timings;
}

bool ShellMenuHostClient::try_cached(uint64_t owner_hwnd, const std::vector<std::wstring>& paths,
                                     const std::wstring& folder_path, bool include_icons,
                                     uint64_t extra_state, std::vector<core::ShellMenuEntry>& out,
                                     core::ShellMenuTimings* timings)
{
    (void)owner_hwnd;
    out.clear();
    if (!impl_)
        return false;
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->alive_locked())
        return false;
    const uint32_t clip = GetClipboardSequenceNumber();
    const uint64_t stamp = fs_stamp(paths, folder_path);
    auto it = impl_->find_cache_locked(paths, folder_path, include_icons, clip, extra_state, stamp);
    if (it == impl_->cache.end())
        return false;
    impl_->menu_active = true;
    impl_->pending.pending = false;
    impl_->pending.gen++;
    impl_->prefetch_cv.notify_all();
    impl_->active_session = it->session;
    impl_->last_from_cache = true;
    impl_->idle_deadline = 0;
    out = it->entries;
    impl_->last_timings = it->host_timings;
    impl_->last_timings.total_us = 0;
    if (timings)
        *timings = impl_->last_timings;
    return true;
}

bool ShellMenuHostClient::enumerate(uint64_t owner_hwnd, const std::vector<std::wstring>& paths,
                                    const std::wstring& folder_path,
                                    std::vector<core::ShellMenuEntry>& out, bool include_icons,
                                    uint64_t extra_state)
{
    out.clear();
    if (!impl_)
        impl_ = std::make_unique<Impl>();
    const uint32_t total0 = now_us();
    bool hit = false;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->menu_active = true;
        impl_->pending.pending = false;
        impl_->pending.gen++;
        impl_->prefetch_cv.notify_all();
        const uint32_t clip = GetClipboardSequenceNumber();
        const uint64_t stamp = fs_stamp(paths, folder_path);
        auto it = impl_->find_cache_locked(paths, folder_path, include_icons, clip, extra_state,
                                           stamp);
        if (it != impl_->cache.end() && impl_->alive_locked()) {
            impl_->active_session = it->session;
            impl_->last_from_cache = true;
            impl_->idle_deadline = 0;
            out = it->entries;
            impl_->last_timings = it->host_timings;
            impl_->last_timings.total_us = elapsed_us(total0);
            hit = true;
        }
    }
    if (hit)
        return true;
    uint32_t slot = 0;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        slot = impl_->allocate_session_locked();
        impl_->last_from_cache = false;
    }
    core::ShellMenuTimings t;
    const bool ok = impl_->enumerate_uncached(owner_hwnd, paths, folder_path, include_icons, slot,
                                              out, t);
    t.total_us = elapsed_us(total0);
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->active_session = slot;
    impl_->last_timings = t;
    if (!ok) {
        impl_->cache.clear();
        out.clear();
    }
    return ok;
}

bool ShellMenuHostClient::enumerate_submenu(const std::vector<uint32_t>& path,
                                            std::vector<core::ShellMenuEntry>& out)
{
    out.clear();
    if (!impl_ || path.empty())
        return false;
    const uint32_t total0 = now_us();
    core::ShellMenuRequest req;
    req.type = core::ShellMenuRequestType::EnumerateSubmenu;
    req.session = impl_->active_session;
    req.include_icons = true;
    req.submenu_path = path;
    const std::vector<uint8_t> request = core::encode_shell_menu_request(req);
    std::vector<uint8_t> payload;
    core::ShellMenuTimings resp;
    uint32_t pipe_us = 0, decode_us = 0;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (!impl_->alive_locked())
            return false;
        const uint32_t pipe0 = now_us();
        if (!write_message(impl_->in_write, request) ||
            !read_message(impl_->out_read, payload, kSubmenuTimeoutMs, impl_->process)) {
            impl_->terminate_locked();
            return false;
        }
        pipe_us = elapsed_us(pipe0);
        bool ok = false;
        const uint32_t dec0 = now_us();
        if (!core::decode_shell_menu_entries(payload.data(), payload.size(), ok, out, &resp)) {
            out.clear();
            impl_->terminate_locked();
            return false;
        }
        decode_us = elapsed_us(dec0);
        if (!ok)
            out.clear();
        impl_->last_timings.submenu_host_us = resp.submenu_host_us;
        impl_->last_timings.submenu_total_us = elapsed_us(total0);
        impl_->last_timings.pipe_us = pipe_us;
        impl_->last_timings.decode_us = decode_us;
        impl_->last_timings.total_us = elapsed_us(total0);
        return ok;
    }
}

bool ShellMenuHostClient::invoke(uint32_t command_id)
{
    if (!impl_)
        return false;
    core::ShellMenuRequest req;
    req.type = core::ShellMenuRequestType::Invoke;
    req.session = impl_->active_session;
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
    // The helper session is single-use after Invoke; drop its cache entry and keep the process
    // alive when other cached sessions exist, otherwise terminate/reap cleanly.
    for (auto it = impl_->cache.begin(); it != impl_->cache.end();) {
        if (it->session == req.session)
            it = impl_->cache.erase(it);
        else
            ++it;
    }
    impl_->menu_active = false;
    if (impl_->cache.empty())
        impl_->terminate_locked();
    else
        impl_->idle_deadline = 0;
    impl_->prefetch_cv.notify_all();
    return ok;
}

}  // namespace platform
