// Embedded terminal backend: a real hidden Win32 console (CREATE_NO_WINDOW) hosting
// PowerShell / cmd, mirrored into the app's VT screen by polling the console screen buffer and
// driven by injected console input records. ConPTY is deliberately not used: on current
// Windows 11 builds (e.g. 10.0.26300) ConPTY starts conhost but the child shell renders to the
// parent's console/stdout instead of binding to the pseudoconsole, so the pane would stay
// blank. The console buffer proxy works on those builds and keeps native shell editing intact.
// External elevated / Windows Terminal launches use ShellExecuteEx ("runas"/"open").

#include "ui/terminal_backend.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

namespace ui {

namespace {

bool file_exists(const std::wstring& path)
{
    if (path.empty())
        return false;
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring search_exe(const wchar_t* name)
{
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = SearchPathW(nullptr, name, nullptr, MAX_PATH * 2, buf, nullptr);
    if (n > 0 && n < MAX_PATH * 2)
        return std::wstring(buf, n);
    return {};
}

std::wstring env_path(const wchar_t* variable)
{
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetEnvironmentVariableW(variable, buf, MAX_PATH * 2);
    if (n == 0 || n >= MAX_PATH * 2)
        return {};
    return std::wstring(buf, n);
}

std::wstring quote_arg(const std::wstring& value)
{
    std::wstring out = L"\"";
    for (wchar_t ch : value) {
        if (ch == L'"')
            out += L'\\';
        out += ch;
    }
    out += L'"';
    return out;
}

void append_utf8(std::string& out, uint32_t cp)
{
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

// Decodes UTF-8 bytes into codepoints; invalid bytes are skipped.
void decode_utf8(const std::string& bytes, std::vector<uint32_t>& out)
{
    for (size_t i = 0; i < bytes.size();) {
        const unsigned char b = static_cast<unsigned char>(bytes[i]);
        uint32_t cp = 0;
        int extra = 0;
        if (b < 0x80) {
            cp = b;
        } else if ((b & 0xE0) == 0xC0) {
            cp = b & 0x1F;
            extra = 1;
        } else if ((b & 0xF0) == 0xE0) {
            cp = b & 0x0F;
            extra = 2;
        } else if ((b & 0xF8) == 0xF0) {
            cp = b & 0x07;
            extra = 3;
        } else {
            ++i;
            continue;
        }
        if (i + static_cast<size_t>(extra) >= bytes.size() + (extra == 0 ? 1 : 0)) {
            ++i;
            continue;
        }
        bool ok = true;
        for (int k = 1; k <= extra; ++k) {
            if (i + static_cast<size_t>(k) >= bytes.size()) {
                ok = false;
                break;
            }
            const unsigned char c = static_cast<unsigned char>(bytes[i + static_cast<size_t>(k)]);
            if ((c & 0xC0) != 0x80) {
                ok = false;
                break;
            }
            cp = (cp << 6) | (c & 0x3F);
        }
        if (!ok) {
            ++i;
            continue;
        }
        out.push_back(cp);
        i += static_cast<size_t>(extra) + 1;
    }
}

int console_color_to_sgr(int color, bool background)
{
    if (color < 8)
        return (background ? 40 : 30) + color;
    return (background ? 100 : 90) + (color - 8);
}

struct ConsoleCell {
    wchar_t ch = L' ';
    WORD attr = 7;
    bool operator==(const ConsoleCell& o) const { return ch == o.ch && attr == o.attr; }
};

struct ConsoleSnapshot {
    int cols = 0;
    int rows = 0;
    int left = 0;
    int top = 0;
    int cursor_x = 0;
    int cursor_y = 0;
    bool cursor_visible = false;
    std::wstring title;
    std::vector<ConsoleCell> cells;
    bool operator==(const ConsoleSnapshot& o) const
    {
        return cols == o.cols && rows == o.rows && left == o.left && top == o.top &&
               cursor_x == o.cursor_x && cursor_y == o.cursor_y &&
               cursor_visible == o.cursor_visible && title == o.title && cells == o.cells;
    }
};

class Win32TerminalBackend final : public TerminalBackend {
public:
    Win32TerminalBackend()
    {
        pwsh_exe_ = search_exe(L"pwsh.exe");
        if (pwsh_exe_.empty()) {
            const std::wstring pf = env_path(L"ProgramFiles");
            if (!pf.empty()) {
                const std::wstring p = pf + L"\\PowerShell\\7\\pwsh.exe";
                if (file_exists(p))
                    pwsh_exe_ = p;
            }
        }
        const std::wstring windir = env_path(L"SystemRoot");
        if (!windir.empty())
            powershell_exe_ = windir + L"\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
        if (!file_exists(powershell_exe_))
            powershell_exe_ = search_exe(L"powershell.exe");
        cmd_exe_ = env_path(L"ComSpec");
        if (!file_exists(cmd_exe_) && !windir.empty())
            cmd_exe_ = windir + L"\\System32\\cmd.exe";
    }

    void request_full_redraw() override
    {
        std::lock_guard<std::mutex> lock(console_mutex_);
        last_valid_ = false;
        std::lock_guard<std::mutex> mlock(mutex_);
        pending_.clear();
    }

    ~Win32TerminalBackend() override { stop(); }

    void set_output_callback(std::function<void()> cb) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback_ = std::move(cb);
    }

    bool start(const TerminalLaunchSpec& spec, int cols, int rows, std::wstring& error) override
    {
        stop();
        const std::wstring exe = spec.shell == TerminalShell::Cmd
                                     ? cmd_exe_
                                     : (pwsh_exe_.empty() ? powershell_exe_ : pwsh_exe_);
        if (!file_exists(exe)) {
            error = spec.shell == TerminalShell::Cmd ? L"cmd.exe was not found."
                                                     : L"PowerShell was not found.";
            return false;
        }
        cols = std::clamp(cols, 20, 500);
        rows = std::clamp(rows, 4, 300);

        std::wstring cmdline = quote_arg(exe);
        if (spec.shell == TerminalShell::PowerShell)
            cmdline += L" -NoLogo";
        std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
        cmd_buf.push_back(L'\0');

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        const DWORD cwd_ok = spec.cwd.empty() ? 0 : GetFileAttributesW(spec.cwd.c_str());
        const wchar_t* cwd = (cwd_ok != INVALID_FILE_ATTRIBUTES && (cwd_ok & FILE_ATTRIBUTE_DIRECTORY))
                                 ? spec.cwd.c_str()
                                 : nullptr;
        // A windowless console is created for the shell; this GUI process attaches to it to
        // read the screen buffer and inject input, so no console window ever appears.
        if (!CreateProcessW(exe.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                            nullptr, cwd, &si, &pi)) {
            const DWORD err = GetLastError();
            error = L"Unable to start the terminal process (error " + std::to_wstring(err) + L").";
            return false;
        }
        CloseHandle(pi.hThread);
        job_ = CreateJobObjectW(nullptr, nullptr);
        if (job_) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
            if (!AssignProcessToJobObject(job_, pi.hProcess)) {
                CloseHandle(job_);
                job_ = nullptr;
            }
        }
        process_ = pi.hProcess;

        // Detach from any inherited console first (the GUI host normally has none, but a
        // console-launched probe/debug run would make AttachConsole fail with access denied).
        FreeConsole();
        // AttachConsole can transiently fail right after CreateProcess; retry briefly.
        bool attached = false;
        for (int attempt = 0; attempt < 40 && !attached; ++attempt) {
            if (AttachConsole(pi.dwProcessId)) {
                attached = true;
                break;
            }
            Sleep(15);
        }
        if (!attached) {
            error = L"Unable to attach to the terminal console.";
            stop();
            return false;
        }
        attached_ = true;
        // Ignore Ctrl+C in the host process while attached (GenerateConsoleCtrlEvent targets
        // the whole console group; the shell must receive it, our UI process must not).
        SetConsoleCtrlHandler(nullptr, TRUE);
        hout_ = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
        hin_ = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
        if (!hout_ || !hin_) {
            error = L"Unable to open the terminal console.";
            stop();
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(console_mutex_);
            want_cols_ = cols;
            want_rows_ = rows;
            active_ = true;
            resize_locked(cols, rows);
            last_ = ConsoleSnapshot{};
            last_valid_ = false;
        }
        stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        running_.store(true);
        exited_.store(false);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_.clear();
        }
        poll_ = std::thread([this]() { poll_loop(); });
        return true;
    }

    void write(const std::string& bytes) override
    {
        if (bytes.empty())
            return;
        std::lock_guard<std::mutex> lock(write_mutex_);
        if (!hin_)
            return;
        std::vector<INPUT_RECORD> events;
        build_input_events(bytes, events);
        size_t offset = 0;
        while (offset < events.size()) {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(events.size() - offset, 128));
            DWORD written = 0;
            WriteConsoleInputW(hin_, events.data() + offset, chunk, &written);
            if (written == 0)
                break;
            offset += written;
        }
        if (bytes.size() == 1 && bytes[0] == 0x03 && process_) {
            // Ctrl+C: also raise the console control event so a running cmd/PowerShell pipeline
            // stops, while PSReadLine at the prompt handled the injected key event above.
            GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0);
        }
    }

    void resize(int cols, int rows) override
    {
        cols = std::clamp(cols, 20, 500);
        rows = std::clamp(rows, 4, 300);
        std::lock_guard<std::mutex> lock(console_mutex_);
        want_cols_ = cols;
        want_rows_ = rows;
        if (!attached_ || !active_ || !hout_)
            return;  // applied when this session is reattached
        resize_locked(cols, rows);
        last_valid_ = false;
    }

    bool set_active(bool want) override
    {
        if (want) {
            std::lock_guard<std::mutex> lock(console_mutex_);
            if (!process_)
                return false;
            if (attached_ && active_)
                return true;
            if (attached_) {
                if (hout_) {
                    CloseHandle(hout_);
                    hout_ = nullptr;
                }
                FreeConsole();
                attached_ = false;
            }
            if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0)
                return false;
            FreeConsole();
            const DWORD pid = GetProcessId(process_);
            bool att = false;
            for (int attempt = 0; attempt < 60 && !att; ++attempt) {
                if (AttachConsole(pid)) {
                    att = true;
                    break;
                }
                if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0)
                    return false;
                Sleep(10);
            }
            if (!att)
                return false;
            // Ignore Ctrl+C in the host process while attached.
            SetConsoleCtrlHandler(nullptr, TRUE);
            HANDLE ho = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (!ho) {
                FreeConsole();
                return false;
            }
            HANDLE hi = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (!hi) {
                CloseHandle(ho);
                FreeConsole();
                return false;
            }
            attached_ = true;
            hout_ = ho;
            {
                std::lock_guard<std::mutex> wlock(write_mutex_);
                hin_ = hi;
            }
            active_ = true;
            last_valid_ = false;
            resize_locked(want_cols_ > 0 ? want_cols_ : 80, want_rows_ > 0 ? want_rows_ : 24);
            return true;
        }
        {
            std::lock_guard<std::mutex> wlock(write_mutex_);
            if (hin_) {
                CloseHandle(hin_);
                hin_ = nullptr;
            }
        }
        std::lock_guard<std::mutex> lock(console_mutex_);
        active_ = false;
        if (hout_) {
            CloseHandle(hout_);
            hout_ = nullptr;
        }
        last_valid_ = false;
        if (attached_) {
            FreeConsole();
            SetConsoleCtrlHandler(nullptr, FALSE);
            attached_ = false;
        }
        return true;
    }

    size_t drain(std::string& out) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_.empty())
            return 0;
        out.append(pending_);
        const size_t n = pending_.size();
        pending_.clear();
        return n;
    }

    bool running() const override { return running_.load(); }
    bool exited() const override
    {
        if (exited_.load())
            return true;
        const HANDLE p = process_;
        return p && WaitForSingleObject(p, 0) == WAIT_OBJECT_0;
    }
    unsigned long process_id() const override
    {
        const HANDLE p = process_;
        return p ? static_cast<unsigned long>(GetProcessId(p)) : 0;
    }

    void stop() override
    {
        running_.store(false);
        if (stop_event_) {
            SetEvent(stop_event_);
            if (poll_.joinable())
                poll_.join();
            CloseHandle(stop_event_);
            stop_event_ = nullptr;
        } else if (poll_.joinable()) {
            poll_.join();
        }
        {
            std::lock_guard<std::mutex> lock(write_mutex_);
            if (hin_) {
                CloseHandle(hin_);
                hin_ = nullptr;
            }
        }
        {
            std::lock_guard<std::mutex> lock(console_mutex_);
            active_ = false;
            if (hout_) {
                CloseHandle(hout_);
                hout_ = nullptr;
            }
            last_valid_ = false;
            last_ = ConsoleSnapshot{};
        }
        if (attached_) {
            FreeConsole();
            SetConsoleCtrlHandler(nullptr, FALSE);
            attached_ = false;
        }
        if (job_)
            TerminateJobObject(job_, 1);
        if (process_) {
            if (!job_)
                TerminateProcess(process_, 1);
            WaitForSingleObject(process_, 500);
            CloseHandle(process_);
            process_ = nullptr;
        }
        if (job_) {
            CloseHandle(job_);
            job_ = nullptr;
        }
        running_.store(false);
        exited_.store(true);
        std::lock_guard<std::mutex> lock(mutex_);
        pending_.clear();
    }

private:
    void resize_locked(int cols, int rows)
    {
        if (!hout_)
            return;
        CONSOLE_SCREEN_BUFFER_INFOEX ex{};
        ex.cbSize = sizeof(ex);
        if (!GetConsoleScreenBufferInfoEx(hout_, &ex))
            return;
        const SHORT new_cols = static_cast<SHORT>(cols);
        const SHORT new_rows = static_cast<SHORT>(rows);
        const SHORT buf_h = std::max<SHORT>(std::max<SHORT>(ex.dwSize.Y, 300), new_rows);
        const SHORT cursor_row = ex.dwCursorPosition.Y;
        SHORT top = static_cast<SHORT>(std::max(0, static_cast<int>(cursor_row) - rows + 1));
        top = std::min<SHORT>(top, static_cast<SHORT>(std::max(0, static_cast<int>(buf_h) - rows)));
        ex.dwSize = COORD{ new_cols, buf_h };
        ex.srWindow = SMALL_RECT{ 0, top, static_cast<SHORT>(new_cols - 1),
                                  static_cast<SHORT>(top + new_rows - 1) };
        if (!SetConsoleScreenBufferInfoEx(hout_, &ex)) {
            // Fallback for consoles that reject InfoEx: resize the buffer then the window.
            SetConsoleScreenBufferSize(hout_, ex.dwSize);
            SetConsoleWindowInfo(hout_, TRUE, &ex.srWindow);
            return;
        }
        // SetConsoleScreenBufferInfoEx can clamp the window by one row on some builds; force
        // the exact requested window rect so the VT grid and console agree.
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (GetConsoleScreenBufferInfo(hout_, &info)) {
            const int w = info.srWindow.Right - info.srWindow.Left + 1;
            const int h = info.srWindow.Bottom - info.srWindow.Top + 1;
            if (w != cols || h != rows) {
                SMALL_RECT want{ 0, static_cast<SHORT>(info.srWindow.Top),
                                 static_cast<SHORT>(cols - 1),
                                 static_cast<SHORT>(info.srWindow.Top + rows - 1) };
                if (want.Bottom >= info.dwSize.Y) {
                    want.Top = static_cast<SHORT>(std::max(0, static_cast<int>(info.dwSize.Y) - rows));
                    want.Bottom = static_cast<SHORT>(want.Top + rows - 1);
                }
                SetConsoleWindowInfo(hout_, TRUE, &want);
            }
        }
    }

    bool capture_locked(ConsoleSnapshot& snap) const
    {
        if (!hout_)
            return false;
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (!GetConsoleScreenBufferInfo(hout_, &info))
            return false;
        snap.left = info.srWindow.Left;
        snap.top = info.srWindow.Top;
        snap.cols = info.srWindow.Right - info.srWindow.Left + 1;
        snap.rows = info.srWindow.Bottom - info.srWindow.Top + 1;
        if (snap.cols <= 0 || snap.rows <= 0 || snap.cols > 1000 || snap.rows > 1000)
            return false;
        snap.cells.assign(static_cast<size_t>(snap.cols) * static_cast<size_t>(snap.rows), ConsoleCell{});
        std::vector<wchar_t> chars(static_cast<size_t>(snap.cols));
        std::vector<WORD> attrs(static_cast<size_t>(snap.cols));
        for (int r = 0; r < snap.rows; ++r) {
            DWORD n = 0;
            const COORD at{ static_cast<SHORT>(snap.left), static_cast<SHORT>(snap.top + r) };
            if (!ReadConsoleOutputCharacterW(hout_, chars.data(), static_cast<DWORD>(snap.cols), at, &n))
                continue;
            DWORD a = 0;
            if (!ReadConsoleOutputAttribute(hout_, attrs.data(), static_cast<DWORD>(snap.cols), at, &a))
                continue;
            const DWORD count = std::min<DWORD>(static_cast<DWORD>(snap.cols), std::min(n, a));
            for (DWORD c = 0; c < static_cast<DWORD>(snap.cols); ++c) {
                ConsoleCell& cell = snap.cells[static_cast<size_t>(r) * snap.cols + c];
                if (c < count) {
                    cell.ch = chars[c] ? chars[c] : L' ';
                    cell.attr = attrs[c];
                } else {
                    cell.ch = L' ';
                    cell.attr = info.wAttributes;
                }
            }
        }
        snap.cursor_x = std::clamp(static_cast<int>(info.dwCursorPosition.X) - snap.left, 0, snap.cols - 1);
        snap.cursor_y = std::clamp(static_cast<int>(info.dwCursorPosition.Y) - snap.top, 0, snap.rows - 1);
        CONSOLE_CURSOR_INFO ci{};
        snap.cursor_visible = GetConsoleCursorInfo(hout_, &ci) && ci.bVisible;
        wchar_t title[512];
        title[0] = L'\0';
        const DWORD tn = GetConsoleTitleW(title, 512);
        // GetConsoleTitleW returns the required length when truncating; never read past buffer.
        snap.title.assign(title, std::min<DWORD>(tn, 511));
        return true;
    }

    void append_snapshot_vt(const ConsoleSnapshot& snap, const ConsoleSnapshot& prev, bool have_prev,
                            std::string& out) const
    {
        const bool same_geometry = have_prev && snap.cols == prev.cols && snap.rows == prev.rows;
        if (!same_geometry) {
            out += "\x1b[?25l\x1b[0m\x1b[2J\x1b[H";
        } else if (snap.top > prev.top) {
            // The console window scrolled up: scroll the VT screen by the same number of lines
            // so the lines that left the console window land in our scrollback.
            const int delta = std::min(snap.top - prev.top, snap.rows);
            out += "\x1b[" + std::to_string(snap.rows) + ";1H";
            for (int i = 0; i < delta; ++i)
                out += "\r\n";
        } else if (snap.top < prev.top || snap.left != prev.left) {
            out += "\x1b[0m\x1b[2J\x1b[H";
        }
        if (!have_prev || snap.title != prev.title) {
            out += "\x1b]0;";
            std::vector<uint32_t> cps;
            for (size_t i = 0; i < snap.title.size(); ++i) {
                uint32_t cp = static_cast<uint32_t>(snap.title[i]);
                if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < snap.title.size()) {
                    const uint32_t lo = static_cast<uint32_t>(snap.title[i + 1]);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        ++i;
                    }
                }
                if (cp == 0x07 || cp == 0x1b)
                    cp = L' ';
                append_utf8(out, cp);
            }
            out += "\x07";
        }
        for (int r = 0; r < snap.rows; ++r) {
            out += "\x1b[" + std::to_string(r + 1) + ";1H";
            int cur_fg = -1;
            int cur_bg = -1;
            for (int c = 0; c < snap.cols; ++c) {
                const ConsoleCell& cell = snap.cells[static_cast<size_t>(r) * snap.cols + c];
                const int fg = cell.attr & 0x0F;
                const int bg = (cell.attr >> 4) & 0x0F;
                if (fg != cur_fg || bg != cur_bg) {
                    cur_fg = fg;
                    cur_bg = bg;
                    out += "\x1b[0;" + std::to_string(console_color_to_sgr(fg, false)) + ";" +
                           std::to_string(console_color_to_sgr(bg, true)) + "m";
                }
                uint32_t cp = static_cast<uint32_t>(cell.ch);
                if (cp >= 0xD800 && cp <= 0xDBFF && c + 1 < snap.cols) {
                    const uint32_t lo = static_cast<uint32_t>(
                        snap.cells[static_cast<size_t>(r) * snap.cols + c + 1].ch);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        ++c;
                    }
                }
                if (cp == 0 || cp == 0x07 || cp == 0x1b || cp == 0x0A || cp == 0x0D)
                    cp = L' ';
                append_utf8(out, cp);
            }
        }
        out += "\x1b[0m\x1b[" + std::to_string(snap.cursor_y + 1) + ";" +
               std::to_string(snap.cursor_x + 1) + "H";
        out += snap.cursor_visible ? "\x1b[?25h" : "\x1b[?25l";
    }

    void poll_loop()
    {
        while (running_.load()) {
            bool changed = false;
            {
                std::lock_guard<std::mutex> lock(console_mutex_);
                if (!running_.load())
                    break;
                if (!attached_ || !active_ || !hout_)
                    goto wait_cycle;
                {
                ConsoleSnapshot snap;
                if (capture_locked(snap)) {
                    bool process_gone = process_ && WaitForSingleObject(process_, 0) == WAIT_OBJECT_0;
                    if (!last_valid_ || !(snap == last_)) {
                        std::string vt;
                        append_snapshot_vt(snap, last_, last_valid_, vt);
                        last_ = std::move(snap);
                        last_valid_ = true;
                        {
                            std::lock_guard<std::mutex> mlock(mutex_);
                            if (pending_.size() < 4u * 1024u * 1024u)
                                pending_ += vt;
                        }
                        changed = true;
                    }
                    if (process_gone) {
                        running_.store(false);
                        exited_.store(true);
                        changed = true;
                    }
                }
                }
            }
        wait_cycle:
            if (changed)
                notify();
            if (WaitForSingleObject(stop_event_, 25) == WAIT_OBJECT_0)
                break;
        }
    }

    void notify()
    {
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cb = callback_;
        }
        if (cb)
            cb();
    }

    void push_key(std::vector<INPUT_RECORD>& events, WORD vk, wchar_t ch, DWORD state) const
    {
        for (int down = 1; down >= 0; --down) {
            INPUT_RECORD rec{};
            rec.EventType = KEY_EVENT;
            rec.Event.KeyEvent.bKeyDown = down ? TRUE : FALSE;
            rec.Event.KeyEvent.wRepeatCount = 1;
            rec.Event.KeyEvent.wVirtualKeyCode = vk;
            rec.Event.KeyEvent.wVirtualScanCode =
                static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
            rec.Event.KeyEvent.uChar.UnicodeChar = ch;
            rec.Event.KeyEvent.dwControlKeyState = state;
            events.push_back(rec);
        }
    }

    void push_text(std::vector<INPUT_RECORD>& events, uint32_t cp) const
    {
        if (cp == '\r' || cp == '\n') {
            push_key(events, VK_RETURN, L'\r', 0);
            return;
        }
        if (cp == '\t') {
            push_key(events, VK_TAB, L'\t', 0);
            return;
        }
        if (cp == 0x7f || cp == 0x08) {
            push_key(events, VK_BACK, L'\b', 0);
            return;
        }
        if (cp < 0x20) {
            // Control character: Ctrl+letter with the control byte as UnicodeChar.
            if (cp == 0x03) {
                push_key(events, 'C', 0x03, LEFT_CTRL_PRESSED);
                return;
            }
            const WORD vk = static_cast<WORD>('A' + (cp - 1));
            push_key(events, vk, static_cast<wchar_t>(cp), LEFT_CTRL_PRESSED);
            return;
        }
        wchar_t units[2] = { 0, 0 };
        int count = 1;
        if (cp <= 0xFFFF) {
            units[0] = static_cast<wchar_t>(cp);
        } else {
            const uint32_t v = cp - 0x10000;
            units[0] = static_cast<wchar_t>(0xD800 + (v >> 10));
            units[1] = static_cast<wchar_t>(0xDC00 + (v & 0x3FF));
            count = 2;
        }
        for (int i = 0; i < count; ++i) {
            const wchar_t ch = units[i];
            WORD vk = 0;
            DWORD state = 0;
            if (ch < 128) {
                const SHORT scan = VkKeyScanW(ch);
                if (scan != -1) {
                    vk = static_cast<WORD>(scan & 0xFF);
                    if (scan & 0x100)
                        state |= SHIFT_PRESSED;
                }
            }
            push_key(events, vk, ch, state);
        }
    }

    void build_input_events(const std::string& bytes, std::vector<INPUT_RECORD>& events) const
    {
        if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0x1b) {
            const char second = bytes[1];
            if (second == '[' || second == 'O') {
                // CSI / SS3 key sequence (complete within one write call).
                size_t i = 2;
                std::string params;
                while (i < bytes.size() && bytes[i] >= 0x30 && bytes[i] <= 0x3F)
                    params.push_back(bytes[i++]);
                if (i >= bytes.size())
                    return;
                const char final_ch = bytes[i];
                int mod = 1;
                const size_t semi = params.find(';');
                if (semi != std::string::npos) {
                    int value = 0;
                    bool any = false;
                    for (size_t k = semi + 1; k < params.size(); ++k) {
                        if (params[k] >= '0' && params[k] <= '9') {
                            value = value * 10 + (params[k] - '0');
                            any = true;
                        }
                    }
                    if (any && value > 0)
                        mod = value;
                }
                int first = 0;
                for (size_t k = 0; k < (semi == std::string::npos ? params.size() : semi); ++k) {
                    if (params[k] >= '0' && params[k] <= '9')
                        first = first * 10 + (params[k] - '0');
                }
                DWORD state = 0;
                if ((mod - 1) & 1)
                    state |= SHIFT_PRESSED;
                if ((mod - 1) & 2)
                    state |= LEFT_ALT_PRESSED;
                if ((mod - 1) & 4)
                    state |= LEFT_CTRL_PRESSED;
                auto push_special = [&](WORD vk) { push_key(events, vk, 0, state); };
                if (second == 'O') {
                    switch (final_ch) {
                    case 'P': push_special(VK_F1); break;
                    case 'Q': push_special(VK_F2); break;
                    case 'R': push_special(VK_F3); break;
                    case 'S': push_special(VK_F4); break;
                    case 'H': push_special(VK_HOME); break;
                    case 'F': push_special(VK_END); break;
                    default: break;
                    }
                    return;
                }
                switch (final_ch) {
                case 'A': push_special(VK_UP); break;
                case 'B': push_special(VK_DOWN); break;
                case 'C': push_special(VK_RIGHT); break;
                case 'D': push_special(VK_LEFT); break;
                case 'H': push_special(VK_HOME); break;
                case 'F': push_special(VK_END); break;
                case 'Z': push_key(events, VK_TAB, L'\t', SHIFT_PRESSED); break;
                case '~':
                    switch (first) {
                    case 1:
                    case 7: push_special(VK_HOME); break;
                    case 2: push_special(VK_INSERT); break;
                    case 3: push_special(VK_DELETE); break;
                    case 4:
                    case 8: push_special(VK_END); break;
                    case 5: push_special(VK_PRIOR); break;
                    case 6: push_special(VK_NEXT); break;
                    case 11: push_special(VK_F1); break;
                    case 12: push_special(VK_F2); break;
                    case 13: push_special(VK_F3); break;
                    case 14: push_special(VK_F4); break;
                    case 15: push_special(VK_F5); break;
                    case 17: push_special(VK_F6); break;
                    case 18: push_special(VK_F7); break;
                    case 19: push_special(VK_F8); break;
                    case 20: push_special(VK_F9); break;
                    case 21: push_special(VK_F10); break;
                    case 23: push_special(VK_F11); break;
                    case 24: push_special(VK_F12); break;
                    default: break;
                    }
                    break;
                default:
                    break;
                }
                return;
            }
            // ESC + single char: Alt+char.
            std::vector<uint32_t> cps;
            decode_utf8(bytes.substr(1), cps);
            if (cps.size() == 1 && cps[0] >= 0x20 && cps[0] < 128) {
                const wchar_t ch = static_cast<wchar_t>(cps[0]);
                WORD vk = 0;
                const SHORT scan = VkKeyScanW(ch);
                if (scan != -1)
                    vk = static_cast<WORD>(scan & 0xFF);
                push_key(events, vk, ch, LEFT_ALT_PRESSED);
                return;
            }
        }
        if (bytes.size() == 1 && static_cast<unsigned char>(bytes[0]) == 0x1b) {
            push_key(events, VK_ESCAPE, 0, 0);
            return;
        }
        std::vector<uint32_t> cps;
        decode_utf8(bytes, cps);
        for (uint32_t cp : cps)
            push_text(events, cp);
    }

    std::function<void()> callback_;
    std::mutex mutex_;
    std::string pending_;
    std::mutex write_mutex_;
    std::mutex console_mutex_;
    std::thread poll_;
    HANDLE stop_event_ = nullptr;
    HANDLE hout_ = nullptr;
    HANDLE hin_ = nullptr;
    HANDLE process_ = nullptr;
    HANDLE job_ = nullptr;
    std::atomic<bool> running_{ false };
    std::atomic<bool> exited_{ false };
    bool attached_ = false;
    bool active_ = false;  // guarded by console_mutex_
    int want_cols_ = 80;   // guarded by console_mutex_; re-applied when reattached
    int want_rows_ = 24;
    ConsoleSnapshot last_;
    bool last_valid_ = false;

    std::wstring pwsh_exe_;
    std::wstring powershell_exe_;
    std::wstring cmd_exe_;
};

}  // namespace

std::unique_ptr<TerminalBackend> make_win32_terminal_backend()
{
    return std::make_unique<Win32TerminalBackend>();
}

}  // namespace ui
