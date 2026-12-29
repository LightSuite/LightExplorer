// LightExplorerHookHost.exe — global WH_GETMESSAGE hook host + recovery watchdog.
//
// Loads LightExplorerHook.dll, installs the global hook for this desktop session, folds
// fail-open events into the HookHealth crash-loop state machine, and on repeated failures or
// a missing installation disables the hook (disabled flag, removes Run autostart, unhooks,
// exits) so the user is always left with the native Windows dialogs.

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include "core/hook_recovery.h"
#include "core/model.h"
#include "core/picker_protocol.h"
#include "hook/hook_integration.h"

namespace {

constexpr UINT_PTR kWatchdogTimerId = 1;
constexpr UINT kWatchdogIntervalMs = 500;

struct ThreadHook {
    DWORD pid = 0;
    DWORD tid = 0;
    HHOOK hook = nullptr;
};

struct ProcessCacheEntry {
    uint64_t created = 0;
    bool allow = false;
};

struct HostState {
    bool dev = false;
    HMODULE dll = nullptr;
    using HookProcFn = LRESULT(CALLBACK*)(int, WPARAM, LPARAM);
    HookProcFn hook_proc = nullptr;
    std::vector<ThreadHook> hooks;
    std::unordered_set<DWORD> attempted_tids;
    std::unordered_map<DWORD, ProcessCacheEntry> process_cache;
    HWND hwnd = nullptr;
    HANDLE stop_event = nullptr;
    HANDLE instance_mutex = nullptr;
    core::HookPaths paths;
    core::HookHealth health;
    std::wstring exe_path;
    std::wstring dll_path;
    std::wstring dev_allow;
    uint64_t events_offset = 0;
    bool healthy_install = true;
    bool exiting = false;
};

HostState g;

void unhook_all()
{
    for (auto& entry : g.hooks) {
        if (entry.hook)
            UnhookWindowsHookEx(entry.hook);
    }
    g.hooks.clear();
    g.attempted_tids.clear();
    g.process_cache.clear();
}

bool query_process_policy_input(DWORD pid, uint64_t& created, core::HookPolicyInput& in)
{
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc)
        return false;
    FILETIME creation{}, exit_time{}, kernel{}, user{};
    if (GetProcessTimes(proc, &creation, &exit_time, &kernel, &user))
        created = (static_cast<uint64_t>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime;
    bool ok = true;
    wchar_t buf[32768]{};
    DWORD len = static_cast<DWORD>(std::size(buf));
    if (QueryFullProcessImageNameW(proc, 0, buf, &len) && len > 0) {
        in.image_path.assign(buf, len);
        in.image_name = core::file_name(in.image_path);
    } else {
        ok = false;
    }
    BOOL wow64 = FALSE;
    if (ok && IsWow64Process(proc, &wow64) && wow64) {
        CloseHandle(proc);  // 32-bit process: this x64 host cannot inject it.
        return false;
    }
    HANDLE token = nullptr;
    if (ok && OpenProcessToken(proc, TOKEN_QUERY, &token)) {
        TOKEN_ELEVATION elevation{};
        DWORD size = 0;
        if (GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size))
            in.elevated = elevation.TokenIsElevated != 0;
        DWORD app_container = 0;
        if (GetTokenInformation(token, static_cast<TOKEN_INFORMATION_CLASS>(29), &app_container,
                                sizeof(app_container), &size))
            in.app_container = app_container != 0;
        CloseHandle(token);
    }
    CloseHandle(proc);
    return ok;
}

// Targeted injection: only threads of policy-allowed processes receive a thread-scoped
// WH_GETMESSAGE hook, so shell/Start/Search/input hosts never load the hook DLL at all and
// packaged full-trust apps (which ignore global hooks) are still covered.
void scan_and_hook_threads()
{
    if (g.exiting || !g.hook_proc || !g.dll)
        return;
    HANDLE psnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (psnap == INVALID_HANDLE_VALUE)
        return;
    std::unordered_map<DWORD, ProcessCacheEntry> next_cache;
    std::vector<DWORD> allowed;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(psnap, &pe)) {
        do {
            const DWORD pid = pe.th32ProcessID;
            if (pid == 0 || pid == 4 || pid == GetCurrentProcessId())
                continue;
            uint64_t created = 0;
            core::HookPolicyInput in;
            if (!query_process_policy_input(pid, created, in))
                continue;  // process exited or inaccessible; retried next scan
            auto cached = g.process_cache.find(pid);
            bool allow = false;
            if (cached != g.process_cache.end() && cached->second.created == created) {
                allow = cached->second.allow;
            } else {
                in.dev_test_mode = g.dev;
                in.dev_allow_list = g.dev_allow;
                allow = core::hook_target_decision(in).inject;
            }
            next_cache[pid] = ProcessCacheEntry{ created, allow };
            if (allow)
                allowed.push_back(pid);
        } while (Process32NextW(psnap, &pe));
    }
    CloseHandle(psnap);

    for (auto it = g.hooks.begin(); it != g.hooks.end();) {
        if (next_cache.find(it->pid) == next_cache.end()) {
            if (it->hook)
                UnhookWindowsHookEx(it->hook);
            it = g.hooks.erase(it);
        } else {
            ++it;
        }
    }
    g.process_cache.swap(next_cache);

    if (allowed.empty()) {
        g.attempted_tids.clear();
        return;
    }
    std::unordered_set<DWORD> allowed_set(allowed.begin(), allowed.end());
    HANDLE tsnap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (tsnap == INVALID_HANDLE_VALUE)
        return;
    std::unordered_set<DWORD> live_tids;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (Thread32First(tsnap, &te)) {
        do {
            if (allowed_set.find(te.th32OwnerProcessID) == allowed_set.end())
                continue;
            const DWORD tid = te.th32ThreadID;
            if (tid == 0 || tid == GetCurrentThreadId())
                continue;
            live_tids.insert(tid);
            if (g.attempted_tids.find(tid) != g.attempted_tids.end())
                continue;
            HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, reinterpret_cast<HOOKPROC>(g.hook_proc), g.dll, tid);
            g.attempted_tids.insert(tid);
            if (hook)
                g.hooks.push_back(ThreadHook{ te.th32OwnerProcessID, tid, hook });
        } while (Thread32Next(tsnap, &te));
    }
    CloseHandle(tsnap);
    for (auto it = g.attempted_tids.begin(); it != g.attempted_tids.end();) {
        if (live_tids.find(*it) == live_tids.end())
            it = g.attempted_tids.erase(it);
        else
            ++it;
    }
}

void write_reg_string(const wchar_t* name, const std::wstring& value)
{
    hook::write_string(g.dev, name, value);
}

void write_state_file()
{
    core::write_picker_text_file(g.paths.state_file, core::hook_health_serialize(g.health));
}

void disable_and_exit(const std::wstring& reason)
{
    if (g.exiting)
        return;
    g.exiting = true;
    core::hook_health_disable(g.health, GetTickCount64(), reason);
    write_state_file();
    hook::write_disabled_flag(g.dev, reason);
    hook::remove_run_value(g.dev);
    hook::write_dword(g.dev, L"Enabled", 0);
    hook::write_dword(g.dev, L"HostPid", 0);
    unhook_all();
    if (g.hwnd)
        DestroyWindow(g.hwnd);
    PostQuitMessage(0);
}

void clean_exit()
{
    if (g.exiting)
        return;
    g.exiting = true;
    write_state_file();
    hook::write_dword(g.dev, L"HostPid", 0);
    unhook_all();
    if (g.hwnd)
        DestroyWindow(g.hwnd);
    PostQuitMessage(0);
}

bool consume_events(uint64_t now)
{
    HANDLE file = CreateFileW(g.paths.events_file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) {
        CloseHandle(file);
        return false;
    }
    if (size.QuadPart < static_cast<LONGLONG>(g.events_offset))
        g.events_offset = 0;
    const uint64_t available = static_cast<uint64_t>(size.QuadPart) - g.events_offset;
    if (available < 4) {
        CloseHandle(file);
        return false;
    }
    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(g.events_offset);
    if (!SetFilePointerEx(file, pos, nullptr, FILE_BEGIN)) {
        CloseHandle(file);
        return false;
    }
    const size_t max_bytes = 256 * 1024;
    const DWORD to_read = static_cast<DWORD>(available > max_bytes ? max_bytes : available);
    std::vector<wchar_t> buf((to_read + 1) / 2, L'\0');
    DWORD read = 0;
    const bool ok = ReadFile(file, buf.data(), to_read & ~1u, &read, nullptr) != FALSE;
    CloseHandle(file);
    if (!ok || read < 2)
        return false;
    const size_t chars = read / 2;
    bool changed = false;
    size_t start = 0;
    for (size_t i = 0; i < chars; ++i) {
        if (buf[i] != L'\n')
            continue;
        std::wstring line(buf.begin() + static_cast<ptrdiff_t>(start),
                          buf.begin() + static_cast<ptrdiff_t>(i));
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        if (!line.empty() && line[0] == static_cast<wchar_t>(0xFEFF))
            line.erase(line.begin());
        if (line.empty()) {
            // could be a partial low surrogate; ignore blank
        } else if (core::hook_health_apply_event(g.health, line, now)) {
            changed = true;
            if (core::hook_health_should_disable(g.health, now)) {
                disable_and_exit(L"crash_loop:" + g.health.disabled_reason);
                return true;
            }
        }
        start = i + 1;
    }
    // Advance only past complete lines.
    g.events_offset += static_cast<uint64_t>(start) * sizeof(wchar_t);
    if (changed)
        write_state_file();
    return changed;
}

void watchdog_tick()
{
    if (g.exiting)
        return;
    const uint64_t now = GetTickCount64();
    if (g.stop_event && WaitForSingleObject(g.stop_event, 0) == WAIT_OBJECT_0) {
        clean_exit();
        return;
    }
    // Health: installation files must remain present; missing exe/dll tears the hook down so
    // Windows never ends up without its native dialogs.
    if (g.healthy_install &&
        (GetFileAttributesW(g.exe_path.c_str()) == INVALID_FILE_ATTRIBUTES ||
         GetFileAttributesW(g.dll_path.c_str()) == INVALID_FILE_ATTRIBUTES)) {
        disable_and_exit(L"missing_install");
        return;
    }
    scan_and_hook_threads();
    consume_events(now);
}

LRESULT CALLBACK host_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg) {
    case WM_TIMER:
        if (wparam == kWatchdogTimerId)
            watchdog_tick();
        return 0;
    case WM_QUERYENDSESSION:
        return TRUE;
    case WM_ENDSESSION:
        if (wparam)
            clean_exit();
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

void set_host_pid(unsigned long pid)
{
    hook::write_dword(g.dev, L"HostPid", pid);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool dev = core::exe_name_is_dev([] {
        wchar_t buf[MAX_PATH * 2]{};
        const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
        return std::wstring(buf, n);
    }());
    std::wstring allow_override;
    bool mode_ok = false;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg = argv[i];
            if (arg == L"--hook-host")
                mode_ok = true;
            else if (arg == L"--dev")
                dev = true;
            else if (arg == L"--allow" && i + 1 < argc)
                allow_override = argv[++i];
        }
        LocalFree(argv);
    }
    if (!mode_ok && !dev)
        return 2;
    if (dev) {
        // DEV fails closed if elevated (same rule as the rest of the app).
        HANDLE token = nullptr;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
            TOKEN_ELEVATION elevation{};
            DWORD size = 0;
            const bool elevated = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) &&
                                  elevation.TokenIsElevated != 0;
            CloseHandle(token);
            if (elevated)
                return 3;
        }
    }
    g.dev = dev;
    g.paths = core::hook_paths(dev);
    g.exe_path = hook::read_string(dev, L"ExePath");
    g.dll_path = hook::read_string(dev, L"DllPath");
    if (g.exe_path.empty() || g.dll_path.empty())
        return 2;

    // Single host per mode.
    const std::wstring mutex_name = g.paths.stop_event + L"Mutex";
    g.instance_mutex = CreateMutexW(nullptr, FALSE, mutex_name.c_str());
    if (!g.instance_mutex || GetLastError() == ERROR_ALREADY_EXISTS)
        return 0;

    // Resume crash-loop state from disk; new events only after this start.
    {
        std::wstring state_text;
        if (core::read_picker_text_file(g.paths.state_file, state_text) && !state_text.empty()) {
            g.health = core::hook_health_parse(state_text);
            if (!g.health.enabled) {
                CloseHandle(g.instance_mutex);
                return 0;
            }
        } else {
            g.health = core::HookHealth{};
        }
        DeleteFileW(g.paths.events_file.c_str());
        g.events_offset = 0;
        write_state_file();
    }
    if (dev) {
        std::wstring allow = allow_override.empty() ? hook::read_string(dev, L"DevAllow") : allow_override;
        if (allow.empty())
            allow = L"LightExplorerTestTarget.exe";
        g.dev_allow = allow;
        core::write_picker_text_file(g.paths.dev_allow_file, L"\uFEFF" + allow + L"\r\n");
        write_reg_string(L"DevAllow", allow);
    }

    g.stop_event = CreateEventW(nullptr, TRUE, FALSE, g.paths.stop_event.c_str());

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = host_wnd_proc;
    wc.hInstance = instance;
    wc.lpszClassName = L"LightExplorerHookHostWindow";
    RegisterClassExW(&wc);
    g.hwnd = CreateWindowExW(0, wc.lpszClassName, L"LightExplorerHookHost", WS_OVERLAPPED, 0, 0, 0, 0,
                             HWND_MESSAGE, nullptr, instance, nullptr);
    if (!g.hwnd) {
        CloseHandle(g.instance_mutex);
        return 2;
    }

    g.dll = LoadLibraryExW(g.dll_path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g.dll) {
        disable_and_exit(L"dll_load_failed");
        return 3;
    }
    g.hook_proc = reinterpret_cast<HostState::HookProcFn>(reinterpret_cast<void*>(
        GetProcAddress(g.dll, "LightExplorerHookGetMsgProc")));
    if (!g.hook_proc) {
        disable_and_exit(L"hook_proc_missing");
        return 3;
    }
    set_host_pid(GetCurrentProcessId());
    scan_and_hook_threads();
    SetTimer(g.hwnd, kWatchdogTimerId, kWatchdogIntervalMs, nullptr);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    unhook_all();
    hook::write_dword(g.dev, L"HostPid", 0);
    if (g.stop_event)
        CloseHandle(g.stop_event);
    if (g.dll)
        FreeLibrary(g.dll);
    if (g.instance_mutex) {
        ReleaseMutex(g.instance_mutex);
        CloseHandle(g.instance_mutex);
    }
    return 0;
}
