#pragma once

// Deep DEV-only diagnostics for LightExplorer.
//
// Activation (opt-in; normal production runs never write a log):
//   * LIGHTEXPLORER_DEVDIAG=1|0|<path>   DEV only (ignored unless the process is DEV:
//                                        *-DEV.exe, --dev, or LIGHTEXPLORER_DEV=1).
//   * --dev-diag[=<path>]                 DEV only CLI flag (handled in main.cpp).
//   * LIGHTEXPLORER_DIAG_LOG=<path>|1|0   legacy explicit opt-in (any build).
// Default path: %LOCALAPPDATA%\LightExplorer-DEV\devdiag.log (DEV) or
//               %LOCALAPPDATA%\LightExplorer\diag.log (legacy non-DEV opt-in).
// Tunables:
//   LIGHTEXPLORER_DIAG_LEVEL=debug|info|warn|error (default info)
//   LIGHTEXPLORER_DIAG_CATS=startup,nav,ui,async,com,shell,settings,health,slow,crash,update,lightlink
//                           comma list; empty = all; crash/health/slow always emitted
//   LIGHTEXPLORER_DIAG_SLOW_MS=120       slow-operation warning threshold (ms)
//   LIGHTEXPLORER_DIAG_MAX_BYTES=4194304 rotation size (one .1 backup kept)
//   LIGHTEXPLORER_DIAG_HEALTH_MS=30000   periodic health snapshot interval (0 = off)
//
// Line format (one UTF-8 line per event, keys in fixed order):
//   <YYYY-MM-DDTHH:MM:SS.mmm> pid=.. tid=.. seq=.. lvl=info cat=nav event=navigate path="..."

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

#ifndef DIAG_CAT_MAX
#define DIAG_CAT_MAX 15
#endif

namespace core {
namespace diag {

enum class Level : int { Debug = 0, Info = 1, Warn = 2, Error = 3 };

struct Health {
    uint64_t private_bytes = 0;
    uint64_t working_set = 0;
    uint64_t pagefile_bytes = 0;
    uint64_t peak_working_set = 0;
    uint64_t peak_pagefile = 0;
    uint64_t quota_paged_pool = 0;
    uint64_t quota_nonpaged_pool = 0;
    uint32_t handle_count = 0;
    uint32_t gdi_count = 0;
    uint32_t user_count = 0;
    uint32_t thread_count = 0;
    uint64_t io_read_bytes = 0;
    uint64_t io_write_bytes = 0;
    uint64_t io_other_bytes = 0;
    uint64_t cpu_user_ms = 0;
    uint64_t cpu_kernel_ms = 0;
    int64_t com_live = 0;
    uint64_t com_total = 0;
};

namespace detail {

struct State {
    SRWLOCK lock = SRWLOCK_INIT;
    HANDLE file = INVALID_HANDLE_VALUE;
    bool configured = false;
    bool enabled = false;
    bool dev = false;
    std::wstring path;
    uint64_t max_bytes = 4u * 1024u * 1024u;
    int min_level = static_cast<int>(Level::Info);
    std::string cats;  // lowercase comma list; empty = all except crash/health/slow always on
    int slow_ms = 120;
    int health_ms = 30000;
    std::atomic<uint64_t> seq{ 0 };
    std::atomic<int64_t> com_live{ 0 };
    std::atomic<uint64_t> com_total{ 0 };
};

inline State& state()
{
    static State s;
    return s;
}

inline std::atomic<int64_t>& com_live_counter()
{
    return state().com_live;
}

inline std::atomic<uint64_t>& com_total_counter()
{
    return state().com_total;
}

inline std::wstring get_env(const wchar_t* name)
{
    wchar_t buf[32768]{};
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf))
        return std::wstring();
    return std::wstring(buf, n);
}

inline std::string to_utf8(const wchar_t* text, int len = -1)
{
    if (!text || !*text)
        return std::string();
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text, len, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0)
        return std::string();
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, len, &out[0], bytes, nullptr, nullptr);
    return out;
}

inline std::wstring to_wide(const std::string& text)
{
    if (text.empty())
        return std::wstring();
    const int chars = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    if (chars <= 0)
        return std::wstring();
    std::wstring out(static_cast<size_t>(chars), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), &out[0], chars);
    return out;
}

inline bool looks_like_path(const std::wstring& v)
{
    return v.find(L'\\') != std::wstring::npos || v.find(L'/') != std::wstring::npos ||
           (v.size() > 4 && _wcsicmp(v.c_str() + v.size() - 4, L".log") == 0);
}

inline bool detect_dev_process()
{
    const std::wstring env_dev = get_env(L"LIGHTEXPLORER_DEV");
    if (!env_dev.empty() && env_dev != L"0")
        return true;
    wchar_t exe[MAX_PATH * 2]{};
    const DWORD n = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    if (n > 0 && n < std::size(exe)) {
        const std::wstring path(exe, n);
        const size_t slash = path.find_last_of(L"\\/");
        const std::wstring base = slash == std::wstring::npos ? path : path.substr(slash + 1);
        std::wstring lower = base;
        for (wchar_t& c : lower)
            if (c >= L'A' && c <= L'Z')
                c = static_cast<wchar_t>(c + 32);
        if (lower.find(L"-dev.") != std::wstring::npos)
            return true;
    }
    const wchar_t* cmd = GetCommandLineW();
    if (cmd) {
        const std::wstring line(cmd);
        if (line.find(L"--dev ") != std::wstring::npos || line.find(L"--dev\"") != std::wstring::npos ||
            (line.size() >= 5 && line.compare(line.size() - 5, 5, L"--dev") == 0))
            return true;
    }
    return false;
}

inline std::wstring default_path(bool dev)
{
    std::wstring local = get_env(L"LOCALAPPDATA");
    if (local.empty())
        local = L".";
    const std::wstring dir = local + (dev ? L"\\LightExplorer-DEV" : L"\\LightExplorer");
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + (dev ? L"\\devdiag.log" : L"\\diag.log");
}

inline int parse_level(const std::wstring& v)
{
    std::wstring l = v;
    for (wchar_t& c : l)
        if (c >= L'A' && c <= L'Z')
            c = static_cast<wchar_t>(c + 32);
    if (l == L"debug")
        return static_cast<int>(Level::Debug);
    if (l == L"warn" || l == L"warning")
        return static_cast<int>(Level::Warn);
    if (l == L"error" || l == L"err")
        return static_cast<int>(Level::Error);
    return static_cast<int>(Level::Info);
}

inline void close_file_locked()
{
    State& s = state();
    if (s.file != INVALID_HANDLE_VALUE) {
        CloseHandle(s.file);
        s.file = INVALID_HANDLE_VALUE;
    }
}

inline void configure(bool dev_mode, const std::wstring& cli_path)
{
    State& s = state();
    const std::wstring prev_path = s.path;
    if (s.file != INVALID_HANDLE_VALUE && !prev_path.empty()) {
        // Re-init (e.g. CLI override after lazy init): close so the path can change.
        AcquireSRWLockExclusive(&s.lock);
        close_file_locked();
        ReleaseSRWLockExclusive(&s.lock);
    }
    s.dev = dev_mode;
    s.enabled = false;
    s.path.clear();
    s.cats.clear();
    s.min_level = static_cast<int>(Level::Info);
    s.max_bytes = 4u * 1024u * 1024u;
    s.slow_ms = 120;
    s.health_ms = 30000;

    std::wstring path;
    const std::wstring devdiag = get_env(L"LIGHTEXPLORER_DEVDIAG");
    if (!devdiag.empty() && devdiag != L"0") {
        if (dev_mode) {
            s.enabled = true;
            path = (devdiag != L"1" && looks_like_path(devdiag)) ? devdiag : default_path(true);
        }
    }
    const std::wstring legacy = get_env(L"LIGHTEXPLORER_DIAG_LOG");
    if (!legacy.empty() && legacy != L"0") {
        s.enabled = true;
        path = (legacy != L"1" && looks_like_path(legacy)) ? legacy : default_path(dev_mode);
    }
    if (dev_mode && !cli_path.empty() && cli_path != L"0") {
        s.enabled = true;
        path = (cli_path != L"1" && looks_like_path(cli_path)) ? cli_path : default_path(true);
    }
    if (!s.enabled)
        return;
    s.path = path;
    const std::wstring level = get_env(L"LIGHTEXPLORER_DIAG_LEVEL");
    if (!level.empty())
        s.min_level = parse_level(level);
    const std::wstring cats = get_env(L"LIGHTEXPLORER_DIAG_CATS");
    if (!cats.empty()) {
        for (wchar_t c : cats) {
            if (c == L' ' || c == L'\t')
                continue;
            if (c >= L'A' && c <= L'Z')
                c = static_cast<wchar_t>(c + 32);
            if (c == L',') {
                s.cats.push_back(',');
            } else {
                const int ch = static_cast<unsigned char>(c);
                if (ch < 128)
                    s.cats.push_back(static_cast<char>(ch));
            }
        }
    }
    const std::wstring slow = get_env(L"LIGHTEXPLORER_DIAG_SLOW_MS");
    if (!slow.empty())
        s.slow_ms = std::max(0, _wtoi(slow.c_str()));
    const std::wstring hms = get_env(L"LIGHTEXPLORER_DIAG_HEALTH_MS");
    if (!hms.empty())
        s.health_ms = std::max(0, _wtoi(hms.c_str()));
    const std::wstring maxb = get_env(L"LIGHTEXPLORER_DIAG_MAX_BYTES");
    if (!maxb.empty()) {
        const long long v = _wtoi64(maxb.c_str());
        if (v >= 4096)
            s.max_bytes = static_cast<uint64_t>(v);
    }
    s.configured = true;
}

inline void ensure_configured()
{
    State& s = state();
    if (!s.configured)
        configure(detect_dev_process(), std::wstring());
}

inline bool category_allowed(const char* cat)
{
    State& s = state();
    if (!cat || !*cat)
        return true;
    if (s.cats.empty())
        return true;
    if (strcmp(cat, "crash") == 0 || strcmp(cat, "health") == 0 || strcmp(cat, "slow") == 0)
        return true;
    char lower[64]{};
    size_t i = 0;
    for (; cat[i] && i + 1 < sizeof(lower); ++i)
        lower[i] = (cat[i] >= 'A' && cat[i] <= 'Z') ? static_cast<char>(cat[i] + 32) : cat[i];
    size_t start = 0;
    while (start <= s.cats.size()) {
        size_t comma = s.cats.find(',', start);
        const size_t end = comma == std::string::npos ? s.cats.size() : comma;
        const size_t len = end - start;
        if (len == i && (len == 0 || s.cats.compare(start, len, lower, len) == 0))
            return true;
        if (comma == std::string::npos)
            break;
        start = comma + 1;
    }
    return false;
}

inline bool enabled_for(Level lvl, const char* cat)
{
    ensure_configured();
    State& s = state();
    if (!s.enabled)
        return false;
    if (static_cast<int>(lvl) < s.min_level)
        return false;
    if (!category_allowed(cat))
        return false;
    return true;
}

inline const char* level_name(Level lvl)
{
    switch (lvl) {
    case Level::Debug: return "debug";
    case Level::Info: return "info";
    case Level::Warn: return "warn";
    case Level::Error: return "error";
    }
    return "info";
}

// Raw write of one already-formatted UTF-8 line (ends without CRLF; CRLF is appended).
// `crash` path uses a try-lock + unbuffered append so a fatal exception still lands on disk.
inline void write_line(const char* line, size_t len, bool crash = false)
{
    State& s = state();
    if (!s.enabled || s.path.empty())
        return;
    const bool locked = crash ? TryAcquireSRWLockExclusive(&s.lock)
                              : (AcquireSRWLockExclusive(&s.lock), true);
    auto rotate_if_needed = [&]() {
        if (s.file == INVALID_HANDLE_VALUE)
            return;
        LARGE_INTEGER size{};
        if (GetFileSizeEx(s.file, &size) && static_cast<uint64_t>(size.QuadPart) + len + 2 > s.max_bytes) {
            close_file_locked();
            const std::wstring backup = s.path + L".1";
            MoveFileExW(s.path.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    };
    auto ensure_open = [&]() {
        if (s.file != INVALID_HANDLE_VALUE)
            return;
        s.file = CreateFileW(s.path.c_str(), FILE_APPEND_DATA,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    };
    auto write_all = [&]() {
        ensure_open();
        rotate_if_needed();
        ensure_open();
        if (s.file == INVALID_HANDLE_VALUE)
            return;
        char buf[16384];
        if (len + 2 > sizeof(buf)) {
            DWORD written = 0;
            WriteFile(s.file, line, static_cast<DWORD>(len), &written, nullptr);
            WriteFile(s.file, "\r\n", 2, &written, nullptr);
            return;
        }
        memcpy(buf, line, len);
        buf[len] = '\r';
        buf[len + 1] = '\n';
        DWORD written = 0;
        WriteFile(s.file, buf, static_cast<DWORD>(len + 2), &written, nullptr);
    };
    if (locked) {
        write_all();
        if (crash) {
            if (s.file != INVALID_HANDLE_VALUE) {
                FlushFileBuffers(s.file);
                close_file_locked();
            }
        }
        ReleaseSRWLockExclusive(&s.lock);
    } else if (crash) {
        // Another thread held the lock while we crashed: append directly without rotating.
        HANDLE h = CreateFileW(s.path.c_str(), FILE_APPEND_DATA,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(h, line, static_cast<DWORD>(len), &written, nullptr);
            WriteFile(h, "\r\n", 2, &written, nullptr);
            FlushFileBuffers(h);
            CloseHandle(h);
        }
    }
}

inline std::string escape_field(std::string in)
{
    for (char& c : in) {
        if (c == '\r' || c == '\n' || c == '\t')
            c = ' ';
    }
    return in;
}

inline void vlog(Level lvl, const char* cat, const char* event, const wchar_t* fmt, va_list ap)
{
    State& s = state();
    wchar_t tail[2048]{};
    if (fmt && *fmt)
        _vsnwprintf(tail, std::size(tail) - 1, fmt, ap);
    tail[std::size(tail) - 1] = L'\0';
    const std::string tail_utf8 = escape_field(to_utf8(tail));
    SYSTEMTIME st{};
    GetLocalTime(&st);
    const uint64_t seq = s.seq.fetch_add(1, std::memory_order_relaxed) + 1;
    const int prefix_len = _snprintf(nullptr, 0,
                                     "%04u-%02u-%02uT%02u:%02u:%02u.%03u pid=%lu tid=%lu seq=%llu lvl=%s cat=%s event=%s",
                                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                                     st.wMilliseconds, static_cast<unsigned long>(GetCurrentProcessId()),
                                     static_cast<unsigned long>(GetCurrentThreadId()),
                                     static_cast<unsigned long long>(seq), level_name(lvl),
                                     cat ? cat : "app", event ? event : "");
    std::string line;
    line.reserve(static_cast<size_t>(std::max(0, prefix_len)) + tail_utf8.size() + 4);
    char prefix[512];
    _snprintf(prefix, sizeof(prefix) - 1,
              "%04u-%02u-%02uT%02u:%02u:%02u.%03u pid=%lu tid=%lu seq=%llu lvl=%s cat=%s event=%s",
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
              static_cast<unsigned long>(GetCurrentProcessId()),
              static_cast<unsigned long>(GetCurrentThreadId()), static_cast<unsigned long long>(seq),
              level_name(lvl), cat ? cat : "app", event ? event : "");
    prefix[sizeof(prefix) - 1] = '\0';
    line.assign(prefix);
    if (!tail_utf8.empty()) {
        line.push_back(' ');
        line += tail_utf8;
    }
    write_line(line.c_str(), line.size(), false);
}

inline int64_t s_com_live()
{
    return com_live_counter().load(std::memory_order_relaxed);
}

inline uint64_t s_com_total()
{
    return com_total_counter().load(std::memory_order_relaxed);
}

inline Health capture_health_impl(bool count_threads = true)
{
    Health h;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                             sizeof(pmc))) {
        h.private_bytes = static_cast<uint64_t>(pmc.PrivateUsage);
        h.working_set = static_cast<uint64_t>(pmc.WorkingSetSize);
        h.pagefile_bytes = static_cast<uint64_t>(pmc.PagefileUsage);
        h.peak_working_set = static_cast<uint64_t>(pmc.PeakWorkingSetSize);
        h.peak_pagefile = static_cast<uint64_t>(pmc.PeakPagefileUsage);
        h.quota_paged_pool = static_cast<uint64_t>(pmc.QuotaPagedPoolUsage);
        h.quota_nonpaged_pool = static_cast<uint64_t>(pmc.QuotaNonPagedPoolUsage);
    }
    DWORD handles = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &handles))
        h.handle_count = handles;
    h.gdi_count = static_cast<uint32_t>(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS));
    h.user_count = static_cast<uint32_t>(GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS));
    if (count_threads) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            THREADENTRY32 te{};
            te.dwSize = sizeof(te);
            const DWORD pid = GetCurrentProcessId();
            if (Thread32First(snap, &te)) {
                do {
                    if (te.dwSize >= FIELD_OFFSET(THREADENTRY32, th32OwnerProcessID) +
                                         sizeof(te.th32OwnerProcessID) &&
                        te.th32OwnerProcessID == pid)
                        ++h.thread_count;
                } while (Thread32Next(snap, &te));
            }
            CloseHandle(snap);
        }
    }
    IO_COUNTERS io{};
    if (GetProcessIoCounters(GetCurrentProcess(), &io)) {
        h.io_read_bytes = io.ReadTransferCount;
        h.io_write_bytes = io.WriteTransferCount;
        h.io_other_bytes = io.OtherTransferCount;
    }
    FILETIME creation{}, exit_t, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exit_t, &kernel, &user)) {
        const uint64_t k = (static_cast<uint64_t>(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime;
        const uint64_t u = (static_cast<uint64_t>(user.dwHighDateTime) << 32) | user.dwLowDateTime;
        h.cpu_kernel_ms = k / 10000u;
        h.cpu_user_ms = u / 10000u;
    }
    h.com_live = s_com_live();
    h.com_total = s_com_total();
    return h;
}

inline void format_health_fields(const Health& h, char* out, size_t out_size)
{
    _snprintf(out, out_size - 1,
              "priv_bytes=%llu ws_bytes=%llu pagefile_bytes=%llu peak_ws_bytes=%llu "
              "peak_pagefile_bytes=%llu paged_pool=%llu nonpaged_pool=%llu handles=%lu gdi=%lu "
              "user=%lu threads=%lu io_read=%llu io_write=%llu cpu_user_ms=%llu cpu_kernel_ms=%llu "
              "com_live=%lld com_total=%llu",
              static_cast<unsigned long long>(h.private_bytes),
              static_cast<unsigned long long>(h.working_set),
              static_cast<unsigned long long>(h.pagefile_bytes),
              static_cast<unsigned long long>(h.peak_working_set),
              static_cast<unsigned long long>(h.peak_pagefile),
              static_cast<unsigned long long>(h.quota_paged_pool),
              static_cast<unsigned long long>(h.quota_nonpaged_pool),
              static_cast<unsigned long>(h.handle_count), static_cast<unsigned long>(h.gdi_count),
              static_cast<unsigned long>(h.user_count), static_cast<unsigned long>(h.thread_count),
              static_cast<unsigned long long>(h.io_read_bytes),
              static_cast<unsigned long long>(h.io_write_bytes),
              static_cast<unsigned long long>(h.cpu_user_ms),
              static_cast<unsigned long long>(h.cpu_kernel_ms), static_cast<long long>(h.com_live),
              static_cast<unsigned long long>(h.com_total));
    out[out_size - 1] = '\0';
}

}  // namespace detail

// ---- configuration -------------------------------------------------------------------------

inline void init(bool dev_mode, const std::wstring& cli_path = std::wstring())
{
    detail::configure(dev_mode, cli_path);
}

inline bool enabled()
{
    detail::ensure_configured();
    return detail::state().enabled;
}

inline bool is_dev_process()
{
    detail::ensure_configured();
    return detail::state().dev;
}

inline const std::wstring& log_path()
{
    detail::ensure_configured();
    return detail::state().path;
}

inline int slow_threshold_ms()
{
    detail::ensure_configured();
    return detail::state().slow_ms;
}

inline int health_interval_ms()
{
    detail::ensure_configured();
    return detail::state().health_ms;
}

inline void close()
{
    detail::State& s = detail::state();
    AcquireSRWLockExclusive(&s.lock);
    detail::close_file_locked();
    ReleaseSRWLockExclusive(&s.lock);
}

// Optional application-level COM reference tracking (increment on wrapper Acquire, decrement on
// Release). Health snapshots report com_live/com_total so agents can spot COM ref leaks.
inline void track_com(int delta)
{
    detail::com_live_counter().fetch_add(delta, std::memory_order_relaxed);
    if (delta > 0)
        detail::com_total_counter().fetch_add(static_cast<uint64_t>(delta), std::memory_order_relaxed);
}

// ---- structured logging --------------------------------------------------------------------

inline void log(Level lvl, const char* cat, const char* event, const wchar_t* fmt, ...)
{
    if (!detail::enabled_for(lvl, cat))
        return;
    va_list ap;
    va_start(ap, fmt);
    detail::vlog(lvl, cat, event, fmt, ap);
    va_end(ap);
}

inline void log_raw_utf8(Level lvl, const char* cat, const char* event, const std::string& fields)
{
    if (!detail::enabled_for(lvl, cat))
        return;
    detail::State& s = detail::state();
    SYSTEMTIME st{};
    GetLocalTime(&st);
    const uint64_t seq = s.seq.fetch_add(1, std::memory_order_relaxed) + 1;
    char prefix[512];
    _snprintf(prefix, sizeof(prefix) - 1,
              "%04u-%02u-%02uT%02u:%02u:%02u.%03u pid=%lu tid=%lu seq=%llu lvl=%s cat=%s event=%s",
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
              static_cast<unsigned long>(GetCurrentProcessId()),
              static_cast<unsigned long>(GetCurrentThreadId()), static_cast<unsigned long long>(seq),
              detail::level_name(lvl), cat ? cat : "app", event ? event : "");
    prefix[sizeof(prefix) - 1] = '\0';
    std::string line(prefix);
    if (!fields.empty()) {
        line.push_back(' ');
        line += detail::escape_field(fields);
    }
    detail::write_line(line.c_str(), line.size(), false);
}

// ---- health snapshot -----------------------------------------------------------------------

inline Health capture_health(bool count_threads = true)
{
    return detail::capture_health_impl(count_threads);
}

inline void log_health(Level lvl, const char* cat, const char* event, const wchar_t* extra_fmt = nullptr, ...)
{
    if (!detail::enabled_for(lvl, cat))
        return;
    const Health h = detail::capture_health_impl(true);
    char fields[1024];
    detail::format_health_fields(h, fields, sizeof(fields));
    wchar_t extra[1024]{};
    if (extra_fmt && *extra_fmt) {
        va_list ap;
        va_start(ap, extra_fmt);
        _vsnwprintf(extra, std::size(extra) - 1, extra_fmt, ap);
        va_end(ap);
    }
    log(lvl, cat, event, L"%hs %ls", fields, extra);
}

// ---- slow-operation timing -----------------------------------------------------------------

struct SlowTimer {
    const char* cat = nullptr;
    const char* event = nullptr;
    bool active = false;
    LARGE_INTEGER start{};

    SlowTimer(const char* category, const char* ev) : cat(category), event(ev)
    {
        if (!detail::enabled_for(Level::Info, category))
            return;
        active = true;
        QueryPerformanceCounter(&start);
    }
    ~SlowTimer()
    {
        if (!active)
            return;
        LARGE_INTEGER freq{}, now{};
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        const double ms = freq.QuadPart > 0
                              ? static_cast<double>(now.QuadPart - start.QuadPart) * 1000.0 /
                                    static_cast<double>(freq.QuadPart)
                              : 0.0;
        if (ms >= static_cast<double>(slow_threshold_ms()))
            log(Level::Warn, "slow", event, L"category=%hs elapsed_ms=%.2f threshold_ms=%d",
                cat ? cat : "app", ms, slow_threshold_ms());
    }
    SlowTimer(const SlowTimer&) = delete;
    SlowTimer& operator=(const SlowTimer&) = delete;
};

// ---- crash diagnostics (DEV only; installed explicitly from main.cpp) ----------------------

namespace detail {
inline LPTOP_LEVEL_EXCEPTION_FILTER g_prev_filter = nullptr;
inline void (*g_prev_terminate)() = nullptr;
inline bool g_crash_installed = false;

inline std::string module_offset_for(void* address, std::string* module_out)
{
    HMODULE mod = nullptr;
    if (!address || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                        reinterpret_cast<LPCWSTR>(address), &mod) ||
        !mod) {
        if (module_out)
            module_out->clear();
        return "0x0";
    }
    wchar_t path[MAX_PATH * 2]{};
    const DWORD n = GetModuleFileNameW(mod, path, static_cast<DWORD>(std::size(path)));
    if (module_out)
        *module_out = (n > 0 && n < std::size(path)) ? to_utf8(path, static_cast<int>(n)) : std::string();
    char off[32];
    const uintptr_t offset = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(mod);
    _snprintf(off, sizeof(off) - 1, "0x%llx", static_cast<unsigned long long>(offset));
    return std::string(off);
}

inline void write_crash_line(const std::string& fields)
{
    State& s = state();
    if (!s.enabled)
        return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    const uint64_t seq = s.seq.fetch_add(1, std::memory_order_relaxed) + 1;
    char prefix[512];
    _snprintf(prefix, sizeof(prefix) - 1,
              "%04u-%02u-%02uT%02u:%02u:%02u.%03u pid=%lu tid=%lu seq=%llu lvl=error cat=crash event=%s",
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
              static_cast<unsigned long>(GetCurrentProcessId()),
              static_cast<unsigned long>(GetCurrentThreadId()), static_cast<unsigned long long>(seq),
              fields.c_str());
    prefix[sizeof(prefix) - 1] = '\0';
    write_line(prefix, strlen(prefix), true);
}

inline LONG WINAPI diag_unhandled_filter(EXCEPTION_POINTERS* ep)
{
    std::string line = "unhandled";
    if (ep && ep->ExceptionRecord) {
        const EXCEPTION_RECORD* rec = ep->ExceptionRecord;
        std::string module;
        const std::string offset = module_offset_for(rec->ExceptionAddress, &module);
        char buf[1024];
        _snprintf(buf, sizeof(buf) - 1,
                  "unhandled exception=0x%08lx address=%p module=\"%s\" module_offset=%s",
                  static_cast<unsigned long>(rec->ExceptionCode), rec->ExceptionAddress,
                  module.c_str(), offset.c_str());
        buf[sizeof(buf) - 1] = '\0';
        line = buf;
        if (rec->NumberParameters > 0) {
            char extra[256];
            _snprintf(extra, sizeof(extra) - 1, " params=%lu p0=0x%llx p1=0x%llx",
                      static_cast<unsigned long>(rec->NumberParameters),
                      rec->NumberParameters > 0 ? static_cast<unsigned long long>(rec->ExceptionInformation[0]) : 0ULL,
                      rec->NumberParameters > 1 ? static_cast<unsigned long long>(rec->ExceptionInformation[1]) : 0ULL);
            extra[sizeof(extra) - 1] = '\0';
            line += extra;
        }
    }
    const Health h = capture_health_impl(false);
    char hf[768];
    format_health_fields(h, hf, sizeof(hf));
    line += " ";
    line += hf;
    write_crash_line(line);
    return g_prev_filter ? g_prev_filter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

inline void diag_terminate_handler()
{
    std::string line = "terminate std::terminate called without an active exception";
    write_crash_line(line);
    if (g_prev_terminate)
        g_prev_terminate();
    std::abort();
}

inline void diag_signal_handler(int sig)
{
    char buf[256];
    _snprintf(buf, sizeof(buf) - 1, "signal signal=%d name=%s", sig,
              sig == SIGABRT ? "SIGABRT" : (sig == SIGSEGV ? "SIGSEGV" : (sig == SIGFPE ? "SIGFPE" : "SIGILL")));
    buf[sizeof(buf) - 1] = '\0';
    write_crash_line(buf);
    signal(sig, SIG_DFL);
    raise(sig);
}
}  // namespace detail

// Installs the DEV crash/SEH/unhandled-exception/terminate/signal hooks. Call only when
// core::diag::enabled() && dev_mode. Production never installs this.
inline void install_crash_handler()
{
    detail::State& s = detail::state();
    if (!s.enabled || !s.dev || detail::g_crash_installed)
        return;
    detail::g_crash_installed = true;
    detail::g_prev_filter = SetUnhandledExceptionFilter(detail::diag_unhandled_filter);
    detail::g_prev_terminate = std::set_terminate(detail::diag_terminate_handler);
    signal(SIGABRT, detail::diag_signal_handler);
    signal(SIGSEGV, detail::diag_signal_handler);
    signal(SIGFPE, detail::diag_signal_handler);
    signal(SIGILL, detail::diag_signal_handler);
}

}  // namespace diag

// ---- legacy opt-in helper (existing call sites stay valid) ---------------------------------

inline std::wstring diag_log_path()
{
    if (diag::enabled())
        return diag::log_path();
    wchar_t override_path[32768]{};
    const DWORD n = GetEnvironmentVariableW(L"LIGHTEXPLORER_DIAG_LOG", override_path,
                                            static_cast<DWORD>(std::size(override_path)));
    if (n > 0 && n < std::size(override_path))
        return std::wstring(override_path, n);
    return diag::log_path();
}

inline void diag_log(const wchar_t* fmt, ...)
{
    if (!diag::enabled())
        return;
    wchar_t msg[2048]{};
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(msg, std::size(msg) - 1, fmt, ap);
    va_end(ap);
    msg[std::size(msg) - 1] = L'\0';
    // Legacy messages are logged as cat=legacy event=msg with msg="...".
    diag::log(diag::Level::Info, "legacy", "msg", L"msg=\"%ls\"", msg);
}

}  // namespace core

#define DIAG_DEBUG(cat, ev, ...) ::core::diag::log(::core::diag::Level::Debug, cat, ev, __VA_ARGS__)
#define DIAG_INFO(cat, ev, ...) ::core::diag::log(::core::diag::Level::Info, cat, ev, __VA_ARGS__)
#define DIAG_WARN(cat, ev, ...) ::core::diag::log(::core::diag::Level::Warn, cat, ev, __VA_ARGS__)
#define DIAG_ERROR(cat, ev, ...) ::core::diag::log(::core::diag::Level::Error, cat, ev, __VA_ARGS__)
#define DIAG_HEALTH(lvl, ev, ...) ::core::diag::log_health(lvl, "health", ev, __VA_ARGS__)
