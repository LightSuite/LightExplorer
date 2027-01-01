// Hidden helper process that owns the LightExplorer Explorer-desktop context menu. The
// desktop/My PC modern menu hook is injected ONLY into explorer.exe threads (thread-specific
// WH_GETMESSAGE), never all desktop processes: global WH_GETMESSAGE injection taxed every GUI
// app and broke Start/Search hosts. Started at logon via HKCU Run; removed by --explorer-off.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <tlhelp32.h>
#include <string>
#include <vector>

#include "../core/setup_trace.h"

namespace {
using ShowMenuFn = int(WINAPI*)(HWND, int, int);
using ShowMenuExFn = int(WINAPI*)(HWND, HWND, int, int, int);
using WarmMenuFn = int(WINAPI*)(int);
using HookProcFn = LRESULT(CALLBACK*)(int, WPARAM, LPARAM);
ShowMenuFn g_show_menu = nullptr;
ShowMenuExFn g_show_menu_ex = nullptr;
int g_pending_origin = 0;
bool g_desktop_menu_reg_existed = false;
DWORD g_desktop_menu_reg_prev = 0;
WarmMenuFn g_warm_menu = nullptr;
int g_pending_x = 0;
int g_pending_y = 0;
bool g_pending_menu = false;
bool g_pending_warm = false;
HWND g_defview = nullptr;
HWND g_host_wnd = nullptr;
constexpr UINT kMsgShow = WM_APP + 0x51;
constexpr UINT kMsgRun = WM_APP + 0x52;
constexpr UINT kMsgWarm = WM_APP + 0x53;
constexpr UINT kMsgQuit = WM_APP + 0x54;
constexpr UINT_PTR kTimerRestore = 42;
constexpr UINT_PTR kTimerWarm = 43;
constexpr UINT_PTR kTimerForeground = 44;
constexpr UINT_PTR kTimerRescan = 45;
DWORD g_last_le_foreground_tick = 0;
HookProcFn g_hook_proc = nullptr;
HMODULE g_hook_dll = nullptr;
DWORD g_hook_session = 0;
bool g_have_session = false;
bool g_quit_requested = false;
struct ThreadHook {
    DWORD tid = 0;
    DWORD pid = 0;
    HHOOK hook = nullptr;
};
std::vector<ThreadHook> g_thread_hooks;

std::vector<DWORD> explorer_pids()
{
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"explorer.exe") != 0)
                continue;
            DWORD sess = 0;
            if (g_have_session && ProcessIdToSessionId(pe.th32ProcessID, &sess) &&
                sess != g_hook_session)
                continue;
            pids.push_back(pe.th32ProcessID);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pids;
}

void unhook_thread(ThreadHook& th)
{
    if (th.hook) {
        UnhookWindowsHookEx(th.hook);
        th.hook = nullptr;
    }
}

void unhook_all_thread_hooks()
{
    for (auto& th : g_thread_hooks)
        unhook_thread(th);
    g_thread_hooks.clear();
}

// Attach thread-scoped WH_GETMESSAGE hooks to the UI threads that own Explorer top-level
// windows (and their child window threads). This is enough to receive messages in the
// Explorer UI/desktop/taskbar threads and install the DefView subclasses, while avoiding
// dozens of Explorer worker threads and never injecting into other processes.
void sync_explorer_hooks(bool verbose)
{
    if (!g_hook_proc || !g_hook_dll)
        return;
    const std::vector<DWORD> pids = explorer_pids();
    auto is_explorer_pid = [&](DWORD pid) {
        for (DWORD p : pids)
            if (p == pid)
                return true;
        return false;
    };
    struct Collector {
        const std::vector<DWORD>* pids = nullptr;
        std::vector<THREADENTRY32>* threads = nullptr;
        void add(HWND h)
        {
            DWORD pid = 0;
            const DWORD tid = GetWindowThreadProcessId(h, &pid);
            if (!pid || !tid)
                return;
            bool allowed = false;
            for (DWORD p : *pids)
                if (p == pid) {
                    allowed = true;
                    break;
                }
            if (!allowed)
                return;
            for (const auto& te : *threads)
                if (te.th32ThreadID == tid)
                    return;
            THREADENTRY32 te{};
            te.dwSize = sizeof(te);
            te.th32ThreadID = tid;
            te.th32OwnerProcessID = pid;
            threads->push_back(te);
        }
    };
    std::vector<THREADENTRY32> live_threads;
    Collector collector{ &pids, &live_threads };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Collector*>(lp);
        c->add(h);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&collector));
    // Child windows normally share their top-level thread, but include any cross-thread child
    // (desktop DefView) explicitly so its message pump is covered too.
    std::vector<HWND> tops;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* v = reinterpret_cast<std::vector<HWND>*>(lp);
        v->push_back(h);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&tops));
    for (HWND top : tops) {
        DWORD pid = 0;
        GetWindowThreadProcessId(top, &pid);
        if (!is_explorer_pid(pid))
            continue;
        EnumChildWindows(top, [](HWND child, LPARAM lp) -> BOOL {
            reinterpret_cast<Collector*>(lp)->add(child);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&collector));
    }
    auto thread_live = [&](DWORD tid, DWORD pid) {
        for (const auto& te : live_threads)
            if (te.th32ThreadID == tid && te.th32OwnerProcessID == pid)
                return true;
        return false;
    };
    int removed = 0;
    for (size_t i = 0; i < g_thread_hooks.size();) {
        if (!thread_live(g_thread_hooks[i].tid, g_thread_hooks[i].pid)) {
            ++removed;
            unhook_thread(g_thread_hooks[i]);
            g_thread_hooks.erase(g_thread_hooks.begin() + static_cast<long long>(i));
        } else {
            ++i;
        }
    }
    int attached = 0;
    int failed = 0;
    for (const auto& te : live_threads) {
        bool known = false;
        for (const auto& th : g_thread_hooks) {
            if (th.tid == te.th32ThreadID) {
                known = true;
                break;
            }
        }
        if (known)
            continue;
        ThreadHook th;
        th.tid = te.th32ThreadID;
        th.pid = te.th32OwnerProcessID;
        th.hook = SetWindowsHookExW(WH_GETMESSAGE, g_hook_proc, g_hook_dll, te.th32ThreadID);
        if (th.hook) {
            ++attached;
            setup_trace(L"hookhost", L"attach tid=%lu pid=%lu", th.tid, th.pid);
        } else {
            ++failed;
        }
        g_thread_hooks.push_back(th);
    }
    static bool logged_no_explorer = false;
    static size_t last_hooks = static_cast<size_t>(-1);
    if (pids.empty()) {
        if (!logged_no_explorer) {
            logged_no_explorer = true;
            setup_trace(L"hookhost", L"sync: no explorer yet");
        }
        return;
    }
    logged_no_explorer = false;
    if (verbose || attached || removed || failed || g_thread_hooks.size() != last_hooks) {
        last_hooks = g_thread_hooks.size();
        setup_trace(L"hookhost",
                    L"sync explorers=%zu ui_threads=%zu hooks=%zu attached=%d removed=%d failed=%d",
                    pids.size(), live_threads.size(), g_thread_hooks.size(), attached, removed,
                    failed);
    }
}

bool is_light_explorer_hwnd(HWND hwnd)
{
    if (!hwnd)
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid)
        return false;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc)
        return false;
    wchar_t path[32768]{};
    DWORD size = static_cast<DWORD>(std::size(path));
    const bool ok = QueryFullProcessImageNameW(proc, 0, path, &size) != 0;
    CloseHandle(proc);
    if (!ok || size == 0)
        return false;
    const wchar_t* slash = wcsrchr(path, L'\\');
    const wchar_t* base = slash ? slash + 1 : path;
    if (_wcsnicmp(base, L"LightExplorerHookHost", 21) == 0 ||
        _wcsnicmp(base, L"LightExplorerSetup", 18) == 0)
        return false;
    return _wcsnicmp(base, L"LightExplorer", 13) == 0 ||
           _wcsnicmp(base, L"LightExplorer-DEV", 17) == 0;
}

bool is_desktop_defview(HWND h)
{
    if (!h)
        return true;
    wchar_t cls[64]{};
    HWND cur = h;
    for (int depth = 0; depth < 8 && cur; ++depth) {
        if (GetClassNameW(cur, cls, 63) &&
            (_wcsicmp(cls, L"Progman") == 0 || _wcsicmp(cls, L"WorkerW") == 0))
            return true;
        cur = GetParent(cur);
    }
    return false;
}

void track_light_explorer_foreground()
{
    if (is_light_explorer_hwnd(GetForegroundWindow()))
        g_last_le_foreground_tick = GetTickCount();
}

void set_desktop_menu_enabled(DWORD value)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\LightExplorer", 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(key, L"DesktopMenuEnabled", 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&value), sizeof(value));
        RegCloseKey(key);
    }
}

void suppress_desktop_menu_for_fallback()
{
    g_desktop_menu_reg_existed = false;
    g_desktop_menu_reg_prev = 0;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\LightExplorer", 0, KEY_READ | KEY_SET_VALUE, &key) !=
        ERROR_SUCCESS)
        return;
    DWORD type = 0, bytes = sizeof(g_desktop_menu_reg_prev);
    if (RegQueryValueExW(key, L"DesktopMenuEnabled", nullptr, &type,
                         reinterpret_cast<BYTE*>(&g_desktop_menu_reg_prev), &bytes) == ERROR_SUCCESS &&
        type == REG_DWORD)
        g_desktop_menu_reg_existed = true;
    const DWORD zero = 0;
    RegSetValueExW(key, L"DesktopMenuEnabled", 0, REG_DWORD,
                   reinterpret_cast<const BYTE*>(&zero), sizeof(zero));
    RegCloseKey(key);
}

void restore_desktop_menu_after_fallback()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\LightExplorer", 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return;
    if (g_desktop_menu_reg_existed)
        RegSetValueExW(key, L"DesktopMenuEnabled", 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&g_desktop_menu_reg_prev),
                       sizeof(g_desktop_menu_reg_prev));
    else
        RegDeleteValueW(key, L"DesktopMenuEnabled");
    RegCloseKey(key);
}

LRESULT CALLBACK host_wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == kMsgQuit) {
        g_quit_requested = true;
        setup_trace(L"hookhost", L"quit requested");
        unhook_all_thread_hooks();
        KillTimer(h, kTimerForeground);
        KillTimer(h, kTimerWarm);
        KillTimer(h, kTimerRescan);
        KillTimer(h, kTimerRestore);
        PostQuitMessage(0);
        return 0;
    }
    if (msg == WM_TIMER && wp == kTimerRescan) {
        sync_explorer_hooks(false);
        return 0;
    }
    if (msg == kMsgShow) {
        track_light_explorer_foreground();
        g_pending_x = GET_X_LPARAM(lp);
        g_pending_y = GET_Y_LPARAM(lp);
        g_pending_origin = (lp >> 32) != 0 ? 1 : 0;
        g_defview = reinterpret_cast<HWND>(wp);
        // Right-clicking the desktop can activate the desktop before WM_CONTEXTMENU, losing
        // the previous foreground app. If LightExplorer was foreground just before this
        // desktop menu, treat the origin as LightExplorer (offer "Open in Windows Explorer").
        if (!g_pending_origin && is_desktop_defview(g_defview) && g_last_le_foreground_tick != 0 &&
            GetTickCount() - g_last_le_foreground_tick <= 1500)
            g_pending_origin = 1;
        // Wake the main loop so the menu is handled outside WindowProc dispatch (needed for
        // out-of-process shell COM / IShellWindows desktop lookup).
        g_pending_menu = true;
        PostMessageW(h, kMsgRun, 0, 0);
        return 2;  // accepted
    }
    if (msg == WM_TIMER && wp == kTimerRestore) {
        KillTimer(h, kTimerRestore);
        restore_desktop_menu_after_fallback();
        return 0;
    }
    if (msg == kMsgWarm) {
        // Desktop DefView is ready: warm the cached shell menu from the main loop.
        g_pending_warm = true;
        PostMessageW(h, kMsgRun, 1, 0);
        return 0;
    }
    if (msg == WM_TIMER && wp == kTimerForeground) {
        track_light_explorer_foreground();
        return 0;
    }
    if (msg == WM_TIMER && wp == kTimerWarm) {
        KillTimer(h, kTimerWarm);
        if (g_warm_menu && g_warm_menu(1) == 0)
            SetTimer(h, kTimerWarm, 1000, nullptr);  // shell not ready yet: retry
        return 0;
    }
    if (msg == WM_CLOSE) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

std::wstring newest_hook_dll(const std::wstring& dir)
{
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW((dir + L"\\LightExplorerHook*.dll").c_str(), &fd);
    std::wstring best;
    ULONGLONG best_time = 0;
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                continue;
            const ULONGLONG ft = (static_cast<ULONGLONG>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                                 fd.ftLastWriteTime.dwLowDateTime;
            if (best.empty() || ft > best_time) {
                best = fd.cFileName;
                best_time = ft;
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    return dir + L"\\" + (best.empty() ? std::wstring(L"LightExplorerHook.dll") : best);
}
}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    // Match Explorer's per-monitor DPI so coordinates and menu scaling are physical pixels
    // on mixed-DPI multi-monitor desktops.
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using SetCtxFn = BOOL(WINAPI*)(HANDLE);
        auto set_ctx = reinterpret_cast<SetCtxFn>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (!set_ctx || !set_ctx(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)))) {
            using SetAwareFn = BOOL(WINAPI*)();
            if (auto set_aware = reinterpret_cast<SetAwareFn>(GetProcAddress(user32, "SetProcessDPIAware")))
                set_aware();
        }
    }
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\LightExplorerHookHost");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        // An active host owns its hidden window. If only a stale/terminating process left the
        // named mutex behind, continue without it instead of blocking future hosts.
        if (FindWindowW(L"LightExplorerHookHostWnd", nullptr)) {
            CloseHandle(mutex);
            return 0;
        }
        setup_trace(L"hookhost", L"stale host mutex without window; continuing");
        CloseHandle(mutex);
        mutex = nullptr;
    }
    if (!mutex)
        setup_trace(L"hookhost", L"mutex create failed err=%lu; continuing without singleton",
                    GetLastError());
    wchar_t self[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    std::wstring path(self);
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring dir = slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
    const std::wstring dll_path = newest_hook_dll(dir);
    HMODULE dll = LoadLibraryW(dll_path.c_str());
    if (!dll)
        return 1;
    using ProcFn = LRESULT(CALLBACK*)(int, WPARAM, LPARAM);
    auto proc = reinterpret_cast<ProcFn>(GetProcAddress(dll, "LightExplorerHookProc"));
    g_show_menu = reinterpret_cast<ShowMenuFn>(GetProcAddress(dll, "LightExplorerShowDesktopMenu"));
    g_show_menu_ex =
        reinterpret_cast<ShowMenuExFn>(GetProcAddress(dll, "LightExplorerShowContextMenu"));
    g_warm_menu = reinterpret_cast<WarmMenuFn>(GetProcAddress(dll, "LightExplorerWarmDesktopMenu"));
    if (!proc || (!g_show_menu && !g_show_menu_ex))
        return 1;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &host_wnd_proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"LightExplorerHookHostWnd";
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return 1;
    HWND host_wnd = CreateWindowExW(0, L"LightExplorerHookHostWnd", L"", WS_OVERLAPPED,
                                    0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!host_wnd)
        return 1;
    g_host_wnd = host_wnd;
    track_light_explorer_foreground();
    SetTimer(host_wnd, kTimerForeground, 30, nullptr);

    if (!proc) {
        setup_trace(L"hookhost", L"hook init failed proc=%p dll=%p", reinterpret_cast<void*>(proc),
                    reinterpret_cast<void*>(dll));
        return 1;
    }
    g_hook_proc = proc;
    g_hook_dll = dll;
    g_hook_session = 0;
    g_have_session = ProcessIdToSessionId(GetCurrentProcessId(), &g_hook_session) != 0;
    setup_trace(L"hookhost", L"start pid=%lu dll=%ls", GetCurrentProcessId(), dll_path.c_str());
    // Targeted per-Explorer-thread injection (WH_GETMESSAGE) + periodic rescan for new
    // Explorer windows/threads. No hooks are installed in any other application process.
    sync_explorer_hooks(true);
    SetTimer(host_wnd, kTimerRescan, 500, nullptr);
    // Pre-warm the cached desktop context menu so the first right-click is already fast.
    if (g_warm_menu && g_warm_menu(0) == 0)
        SetTimer(host_wnd, kTimerWarm, 1000, nullptr);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (g_pending_warm) {
            g_pending_warm = false;
            if (g_warm_menu && g_warm_menu(1) == 0)
                SetTimer(host_wnd, kTimerWarm, 800, nullptr);
        }
        if (g_pending_menu) {
            g_pending_menu = false;
            const int out = g_show_menu_ex
                                ? g_show_menu_ex(host_wnd, g_defview, g_pending_x, g_pending_y,
                                                 g_pending_origin)
                                : g_show_menu(host_wnd, g_pending_x, g_pending_y);
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            // Refresh the cached shell menu shortly after each use (dynamic Paste/Undo/New
            // state changes) without delaying the next open.
            if (g_warm_menu)
                SetTimer(host_wnd, kTimerWarm, 180, nullptr);
            if (out == 0 && g_defview && IsWindow(g_defview)) {
                // Show more options / menu setup failure / non-My-PC window: briefly disable our
                // desktop menu hook so DefView draws its stock Windows menu, then restore.
                suppress_desktop_menu_for_fallback();
                PostMessageW(g_defview, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(g_defview),
                             MAKELPARAM(g_pending_x, g_pending_y));
                SetTimer(host_wnd, kTimerRestore, 150, nullptr);
            }
        }
    }
    unhook_all_thread_hooks();
    if (IsWindow(host_wnd))
        DestroyWindow(host_wnd);
    setup_trace(L"hookhost", L"exit pid=%lu quit=%d", GetCurrentProcessId(),
                g_quit_requested ? 1 : 0);
    // All hooks are already removed and the window destroyed. Terminate directly instead of
    // returning through CRT/DLL detach: the prewarmed GDI+/COM state could otherwise leave a
    // single zombie thread after a graceful quit, making the next stop wait for timeout.
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}
