#pragma once

// Lightweight shared trace for setup / uninstaller and the helper processes they spawn.
// Enabled only while LIGHTEXPLORER_SETUP_LOG points at a log file (setup sets it for the
// whole install/uninstall session so spawned app/hook-host processes inherit it). Normal
// application runs have no env var and pay only one GetEnvironmentVariable call per trace.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace setup_trace_detail {

inline std::wstring env(const wchar_t* name)
{
    wchar_t buf[32768]{};
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf))
        return std::wstring();
    return std::wstring(buf, n);
}

inline std::wstring default_log_path()
{
    const std::wstring local = env(L"LOCALAPPDATA");
    if (!local.empty())
        return local + L"\\LightExplorerSetup.log";
    const std::wstring temp = env(L"TEMP");
    if (!temp.empty())
        return temp + L"\\LightExplorerSetup.log";
    return L"LightExplorerSetup.log";
}

}  // namespace setup_trace_detail

// Starts a fresh setup trace file (rotating a previous log over 2 MiB) and exports
// LIGHTEXPLORER_SETUP_LOG so child processes share the same trace.
inline std::wstring setup_trace_begin_session()
{
    std::wstring path = setup_trace_detail::env(L"LIGHTEXPLORER_SETUP_LOG");
    if (path.empty())
        path = setup_trace_detail::default_log_path();
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad) &&
        fad.nFileSizeHigh == 0 && fad.nFileSizeLow > 2u * 1024u * 1024u) {
        const std::wstring old = path + L".old";
        MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
    SetEnvironmentVariableW(L"LIGHTEXPLORER_SETUP_LOG", path.c_str());
    return path;
}

inline void setup_trace(const wchar_t* tag, const wchar_t* fmt, ...)
{
    const std::wstring path = setup_trace_detail::env(L"LIGHTEXPLORER_SETUP_LOG");
    if (path.empty())
        return;
    wchar_t msg[4096]{};
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(msg, std::size(msg) - 1, fmt, ap);
    va_end(ap);
    msg[std::size(msg) - 1] = 0;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t line[8192]{};
    _snwprintf(line, std::size(line) - 1, L"%04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu tid=%lu [%ls] %ls\r\n",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
               GetCurrentProcessId(), GetCurrentThreadId(), tag, msg);
    line[std::size(line) - 1] = 0;
    const int len = WideCharToMultiByte(CP_UTF8, 0, line, static_cast<int>(wcslen(line)), nullptr, 0,
                                        nullptr, nullptr);
    if (len <= 0)
        return;
    std::string utf8(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, line, static_cast<int>(wcslen(line)), &utf8[0], len, nullptr,
                        nullptr);
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(h, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    CloseHandle(h);
}
