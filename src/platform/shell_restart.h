#pragma once

// Robust, instrumented Explorer shell restart shared by the setup/uninstaller and the
// installed app. Instead of killing all explorers and immediately checking for any
// Shell_TrayWnd/Progman (which can belong to the dying shell), this waits for the old
// processes with a single batched wait, adopts Windows' own auto-restart when it happens,
// launches explorer once only if needed, and waits until the new shell owns both the
// taskbar and the desktop window plus a short stabilization window.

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

namespace shell_restart {

struct ExplorerInfo {
    DWORD pid = 0;
    ULONGLONG created = 0;
};

inline bool same_session_explorers(DWORD session, bool have_session, std::vector<ExplorerInfo>& out)
{
    out.clear();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"explorer.exe") != 0)
                continue;
            DWORD sess = 0;
            if (have_session && ProcessIdToSessionId(pe.th32ProcessID, &sess) && sess != session)
                continue;
            ExplorerInfo info;
            info.pid = pe.th32ProcessID;
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, info.pid);
            if (proc) {
                FILETIME creation{}, exit_f{}, kernel{}, user{};
                if (GetProcessTimes(proc, &creation, &exit_f, &kernel, &user)) {
                    info.created = (static_cast<ULONGLONG>(creation.dwHighDateTime) << 32) |
                                   creation.dwLowDateTime;
                }
                CloseHandle(proc);
            }
            out.push_back(info);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return true;
}

inline std::wstring pid_list(const std::vector<ExplorerInfo>& list)
{
    std::wstring s;
    for (size_t i = 0; i < list.size(); ++i) {
        if (i)
            s += L",";
        s += std::to_wstring(list[i].pid);
    }
    return s;
}

inline bool contains_pid(const std::vector<ExplorerInfo>& list, DWORD pid)
{
    for (const auto& e : list)
        if (e.pid == pid)
            return true;
    return false;
}

inline bool window_owned_by(HWND hwnd, const std::vector<ExplorerInfo>& list)
{
    if (!hwnd || !IsWindow(hwnd))
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    return contains_pid(list, pid);
}

inline bool wait_old_gone(DWORD session, bool have_session, const std::vector<DWORD>& old_pids,
                          DWORD timeout_ms, std::vector<ExplorerInfo>& current)
{
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        same_session_explorers(session, have_session, current);
        bool any_old = false;
        for (const auto& e : current)
            if (std::find(old_pids.begin(), old_pids.end(), e.pid) != old_pids.end())
                any_old = true;
        if (!any_old)
            return true;
        if (GetTickCount64() - start >= timeout_ms)
            return false;
        Sleep(25);
    }
}

inline bool wait_shell_ready(DWORD session, bool have_session, const std::vector<DWORD>& old_pids,
                             DWORD timeout_ms, ULONGLONG restart_start, const wchar_t* tag)
{
    const ULONGLONG start = GetTickCount64();
    std::vector<ExplorerInfo> current;
    bool logged_new = false;
    bool logged_tray = false;
    bool logged_desktop = false;
    std::wstring stable_key;
    ULONGLONG stable_since = 0;
    bool ready_stable = false;
    while (GetTickCount64() - start < timeout_ms) {
        same_session_explorers(session, have_session, current);
        std::vector<ExplorerInfo> fresh;
        for (const auto& e : current)
            if (std::find(old_pids.begin(), old_pids.end(), e.pid) == old_pids.end())
                fresh.push_back(e);
        if (!fresh.empty() && !logged_new) {
            logged_new = true;
            setup_trace(tag, L"new explorer detected pids=[%ls] elapsed=%llums",
                        pid_list(fresh).c_str(), GetTickCount64() - restart_start);
        }
        HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
        HWND shell = GetShellWindow();
        const bool tray_ok = window_owned_by(tray, fresh) && IsWindowVisible(tray);
        const bool shell_ok = window_owned_by(shell, fresh);
        if (tray_ok && !logged_tray) {
            logged_tray = true;
            setup_trace(tag, L"Shell_TrayWnd ready hwnd=%p elapsed=%llums",
                        static_cast<void*>(tray), GetTickCount64() - restart_start);
        }
        if (shell_ok && !logged_desktop) {
            logged_desktop = true;
            setup_trace(tag, L"desktop shell window ready hwnd=%p elapsed=%llums",
                        static_cast<void*>(shell), GetTickCount64() - restart_start);
        }
        if (tray_ok && shell_ok && !fresh.empty()) {
            const std::wstring key = pid_list(fresh);
            if (key != stable_key) {
                stable_key = key;
                stable_since = GetTickCount64();
            } else if (GetTickCount64() - stable_since >= 350) {
                ready_stable = true;
                break;
            }
        } else {
            stable_key.clear();
        }
        Sleep(25);
    }
    if (ready_stable) {
        // Let the taskbar's XAML/search host finish binding before reporting the shell ready.
        Sleep(300);
        same_session_explorers(session, have_session, current);
        std::vector<ExplorerInfo> fresh;
        for (const auto& e : current)
            if (std::find(old_pids.begin(), old_pids.end(), e.pid) == old_pids.end())
                fresh.push_back(e);
        HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
        HWND shell = GetShellWindow();
        const bool still = !fresh.empty() && window_owned_by(tray, fresh) && window_owned_by(shell, fresh);
        setup_trace(tag, L"shell ready=%d pids=[%ls] stable=%llums total=%llums",
                    still ? 1 : 0, pid_list(fresh).c_str(), GetTickCount64() - stable_since,
                    GetTickCount64() - restart_start);
        return still;
    }
    setup_trace(tag, L"shell readiness TIMEOUT after %llums pids=[%ls]",
                GetTickCount64() - restart_start, pid_list(current).c_str());
    return false;
}

inline bool restart_explorer_shell_traced(const wchar_t* reason)
{
    const wchar_t* tag = L"shell";
    const ULONGLONG t0 = GetTickCount64();
    DWORD session = 0;
    const bool have_session = ProcessIdToSessionId(GetCurrentProcessId(), &session) != 0;
    std::vector<ExplorerInfo> before;
    same_session_explorers(session, have_session, before);
    setup_trace(tag, L"restart begin reason=%ls session=%lu old_pids=[%ls]", reason,
                have_session ? session : 0, pid_list(before).c_str());
    if (before.empty()) {
        setup_trace(tag, L"no explorer running: launching shell");
    }
    std::vector<DWORD> old_pids;
    std::vector<HANDLE> handles;
    for (const auto& e : before) {
        old_pids.push_back(e.pid);
        HANDLE p = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, e.pid);
        if (!p) {
            setup_trace(tag, L"open old explorer pid=%lu failed err=%lu", e.pid, GetLastError());
            continue;
        }
        if (!TerminateProcess(p, 1))
            setup_trace(tag, L"terminate old explorer pid=%lu failed err=%lu", e.pid, GetLastError());
        handles.push_back(p);
    }
    if (!handles.empty()) {
        // Batch wait in chunks of <= 60 handles (Win32 limit is MAXIMUM_WAIT_OBJECTS).
        const ULONGLONG wait_start = GetTickCount64();
        size_t offset = 0;
        while (offset < handles.size()) {
            const DWORD count = static_cast<DWORD>(
                std::min<size_t>(60, handles.size() - offset));
            const DWORD r = WaitForMultipleObjects(count, handles.data() + offset, TRUE, 2500);
            setup_trace(tag, L"wait old chunk offset=%zu count=%lu result=%lu elapsed=%llums",
                        offset, count, r, GetTickCount64() - wait_start);
            if (r == WAIT_TIMEOUT)
                break;
            offset += count;
        }
        for (HANDLE h : handles)
            CloseHandle(h);
    }
    std::vector<ExplorerInfo> current;
    bool gone = wait_old_gone(session, have_session, old_pids, 2500, current);
    setup_trace(tag, L"old explorers gone=%d elapsed=%llums current=[%ls]", gone ? 1 : 0,
                GetTickCount64() - t0, pid_list(current).c_str());
    if (!gone) {
        // One bounded retry for stubborn shell processes.
        for (const auto& e : current) {
            if (std::find(old_pids.begin(), old_pids.end(), e.pid) == old_pids.end())
                continue;
            HANDLE p = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, e.pid);
            if (!p)
                continue;
            TerminateProcess(p, 1);
            WaitForSingleObject(p, 1000);
            CloseHandle(p);
        }
        gone = wait_old_gone(session, have_session, old_pids, 1000, current);
        setup_trace(tag, L"retry old explorers gone=%d elapsed=%llums current=[%ls]", gone ? 1 : 0,
                    GetTickCount64() - t0, pid_list(current).c_str());
    }

    // Adopt Windows' own auto-restart if it appears promptly; otherwise start explorer once.
    std::vector<ExplorerInfo> fresh;
    const ULONGLONG adopt_start = GetTickCount64();
    for (;;) {
        same_session_explorers(session, have_session, current);
        fresh.clear();
        for (const auto& e : current)
            if (std::find(old_pids.begin(), old_pids.end(), e.pid) == old_pids.end())
                fresh.push_back(e);
        if (!fresh.empty())
            break;
        if (GetTickCount64() - adopt_start >= 700)
            break;
        Sleep(25);
    }
    if (!fresh.empty()) {
        setup_trace(tag, L"adopted auto-restarted explorer pids=[%ls] elapsed=%llums",
                    pid_list(fresh).c_str(), GetTickCount64() - t0);
    } else {
        wchar_t windir[MAX_PATH]{};
        const UINT n = GetWindowsDirectoryW(windir, MAX_PATH);
        const std::wstring exe =
            (n > 0 && n < MAX_PATH) ? (std::wstring(windir, n) + L"\\explorer.exe") : L"explorer.exe";
        std::wstring cmd = L"\"" + exe + L"\"";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_SHOWNORMAL;
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                           &si, &pi)) {
            setup_trace(tag, L"launched explorer pid=%lu elapsed=%llums", pi.dwProcessId,
                        GetTickCount64() - t0);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        } else {
            setup_trace(tag, L"launch explorer FAILED err=%lu elapsed=%llums", GetLastError(),
                        GetTickCount64() - t0);
        }
    }
    const bool ready = wait_shell_ready(session, have_session, old_pids, 9000, t0, tag);
    setup_trace(tag, L"restart end ok=%d total=%llums", ready ? 1 : 0, GetTickCount64() - t0);
    return ready;
}

}  // namespace shell_restart
