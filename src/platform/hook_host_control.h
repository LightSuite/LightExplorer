#pragma once

// Shared hook-host discovery / graceful shutdown used by both setup.exe and the installed
// app's explorer-integration CLI.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <string>
#include <vector>

#include "../core/setup_trace.h"

namespace hook_host_ctl {

constexpr wchar_t kHostWindowClass[] = L"LightExplorerHookHostWnd";
constexpr UINT kMsgQuit = WM_APP + 0x54;

inline bool is_hook_host_exe(const wchar_t* name)
{
    if (!name)
        return false;
    if (_wcsnicmp(name, L"LightExplorerHookHost", 21) != 0)
        return false;
    const size_t n = wcslen(name);
    return n >= 4 && _wcsicmp(name + n - 4, L".exe") == 0;
}

inline bool process_is_active(DWORD pid)
{
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p)
        return false;
    DWORD code = STILL_ACTIVE;
    const bool ok = GetExitCodeProcess(p, &code) != FALSE;
    CloseHandle(p);
    return ok && code == STILL_ACTIVE;
}

inline std::vector<DWORD> hook_host_pids()
{
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (is_hook_host_exe(pe.szExeFile) && process_is_active(pe.th32ProcessID))
                pids.push_back(pe.th32ProcessID);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pids;
}

inline HWND find_hook_host_window(DWORD pid)
{
    struct Ctx {
        DWORD pid;
        HWND found;
    } ctx{ pid, nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        DWORD wpid = 0;
        GetWindowThreadProcessId(h, &wpid);
        if (wpid != c->pid)
            return TRUE;
        wchar_t cls[64]{};
        if (GetClassNameW(h, cls, 63) && _wcsicmp(cls, kHostWindowClass) == 0) {
            c->found = h;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

inline void log_pids(const wchar_t* tag, const wchar_t* what, const std::vector<DWORD>& pids)
{
    std::wstring list;
    for (size_t i = 0; i < pids.size(); ++i) {
        if (i)
            list += L",";
        list += std::to_wstring(pids[i]);
    }
    setup_trace(tag, L"%ls pids=[%ls]", what, list.c_str());
}

// Ask the host to unhook and exit; terminate only if it does not exit within wait_ms.
inline void stop_hook_host_graceful(const wchar_t* tag, DWORD wait_ms = 1200)
{
    const std::vector<DWORD> pids = hook_host_pids();
    if (pids.empty()) {
        setup_trace(tag, L"hook host stop: none running");
        return;
    }
    log_pids(tag, L"hook host stop begin", pids);
    struct Entry {
        DWORD pid;
        HANDLE proc;
        bool posted;
    };
    std::vector<Entry> entries;
    for (DWORD pid : pids) {
        HANDLE p = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                               FALSE, pid);
        if (!p)
            continue;
        HWND w = find_hook_host_window(pid);
        const bool posted = w && PostMessageW(w, kMsgQuit, 0, 0);
        entries.push_back(Entry{ pid, p, posted });
        setup_trace(tag, L"hook host pid=%lu quit_posted=%d hwnd=%p", pid, posted ? 1 : 0,
                    static_cast<void*>(w));
    }
    if (entries.empty())
        return;
    std::vector<HANDLE> handles;
    for (const auto& e : entries)
        handles.push_back(e.proc);
    const ULONGLONG t0 = GetTickCount64();
    const DWORD r = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), TRUE,
                                           wait_ms);
    const ULONGLONG waited = GetTickCount64() - t0;
    setup_trace(tag, L"hook host wait result=%lu after=%llums", r, waited);
    for (auto& e : entries) {
        DWORD code = STILL_ACTIVE;
        GetExitCodeProcess(e.proc, &code);
        if (code == STILL_ACTIVE) {
            setup_trace(tag, L"hook host pid=%lu did not exit gracefully: terminating", e.pid);
            TerminateProcess(e.proc, 1);
            WaitForSingleObject(e.proc, 1000);
            GetExitCodeProcess(e.proc, &code);
        }
        setup_trace(tag, L"hook host pid=%lu exit_code=%lu", e.pid, code);
        CloseHandle(e.proc);
    }
    setup_trace(tag, L"hook host stop done elapsed=%llums", GetTickCount64() - t0);
}

inline bool start_hook_host_traced(const std::wstring& host_path, const std::wstring& cmd,
                                   DWORD wait_window_ms = 2000)
{
    if (!hook_host_pids().empty()) {
        setup_trace(L"hookhost", L"start skipped: already running");
        return true;
    }
    if (GetFileAttributesW(host_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        setup_trace(L"hookhost", L"start failed: missing path=%ls", host_path.c_str());
        return false;
    }
    std::wstring mutable_cmd = cmd;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const ULONGLONG t0 = GetTickCount64();
    if (!CreateProcessW(host_path.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        setup_trace(L"hookhost", L"start failed CreateProcess err=%lu path=%ls", GetLastError(),
                    host_path.c_str());
        return false;
    }
    setup_trace(L"hookhost", L"start pid=%lu path=%ls", pi.dwProcessId, host_path.c_str());
    CloseHandle(pi.hThread);
    HANDLE proc = pi.hProcess;
    HWND wnd = nullptr;
    bool exited = false;
    DWORD exit_code = 0;
    for (;;) {
        wnd = find_hook_host_window(pi.dwProcessId);
        if (wnd)
            break;
        if (WaitForSingleObject(proc, 20) == WAIT_OBJECT_0) {
            exited = true;
            GetExitCodeProcess(proc, &exit_code);
            break;
        }
        if (GetTickCount64() - t0 >= wait_window_ms)
            break;
    }
    const bool ok = !exited && wnd != nullptr;
    setup_trace(L"hookhost", L"start pid=%lu ready=%d hwnd=%p elapsed=%llums exit_code=%lu",
                pi.dwProcessId, ok ? 1 : 0, static_cast<void*>(wnd),
                GetTickCount64() - t0, exit_code);
    CloseHandle(proc);
    return ok;
}

}  // namespace hook_host_ctl
