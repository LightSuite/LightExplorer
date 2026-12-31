// Embedded elevated terminal sessions: the non-elevated app creates a user-only named pipe
// and launches LightExplorer.exe itself with `--terminal-admin-helper <pipe> <shell> <cwd>
// <cols> <rows>` via ShellExecuteEx("runas"). The elevated helper hosts the real shell in a
// hidden console (reusing Win32TerminalBackend logic) and bridges UTF-8 VT output, input,
// resize and lifecycle over the pipe, so the admin shell renders in the same right-pane terminal
// with the same font/persistence/close-X behavior as non-admin sessions. The helper exits when
// the pipe closes (parent close X / shutdown / crash) and kills its shell process tree.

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
#include <sddl.h>

#ifndef PIPE_REJECT_REMOTE_CLIENTS
#define PIPE_REJECT_REMOTE_CLIENTS 0x00000008
#endif

namespace ui {

namespace {

enum FrameType : uint32_t {
    kFrameOutput = 1,  // helper -> app: UTF-8 VT output bytes
    kFrameInput = 2,   // app -> helper: UTF-8 input bytes
    kFrameResize = 3,  // app -> helper: int32 cols, int32 rows
    kFramePid = 4,     // helper -> app: uint32 helper pid
    kFrameExited = 5,  // helper -> app: int32 exit code
    kFrameActive = 6,  // app -> helper: uint8 active (1 = stream output, 0 = paused)
    kFrameError = 8,   // helper -> app: UTF-8 error message
    kFrameReady = 9,   // helper -> app: uint32 helper pid (shell started)
};

constexpr uint32_t kMaxFrameBytes = 4u * 1024u * 1024u;
constexpr int kConnectTimeoutMs = 20000;

#pragma pack(push, 1)
struct FrameHeader {
    uint32_t type = 0;
    uint32_t len = 0;
};
#pragma pack(pop)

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

bool write_exact(HANDLE pipe, const void* data, size_t len)
{
    const char* p = static_cast<const char*>(data);
    size_t offset = 0;
    while (offset < len) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - offset, 64u * 1024u));
        if (!WriteFile(pipe, p + offset, chunk, &written, nullptr) || written == 0)
            return false;
        offset += written;
    }
    return true;
}

bool read_exact(HANDLE pipe, void* data, size_t len)
{
    char* p = static_cast<char*>(data);
    size_t offset = 0;
    while (offset < len) {
        DWORD got = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - offset, 64u * 1024u));
        if (!ReadFile(pipe, p + offset, chunk, &got, nullptr) || got == 0)
            return false;
        offset += got;
    }
    return true;
}

bool write_frame(HANDLE pipe, uint32_t type, const void* data, uint32_t len)
{
    if (!pipe || len > kMaxFrameBytes)
        return false;
    FrameHeader hdr{ type, len };
    if (!write_exact(pipe, &hdr, sizeof(hdr)))
        return false;
    return len == 0 || write_exact(pipe, data, len);
}

bool read_frame(HANDLE pipe, uint32_t& type, std::string& payload)
{
    FrameHeader hdr{};
    if (!read_exact(pipe, &hdr, sizeof(hdr)))
        return false;
    if (hdr.len > kMaxFrameBytes)
        return false;
    type = hdr.type;
    payload.resize(hdr.len);
    return hdr.len == 0 || read_exact(pipe, payload.data(), hdr.len);
}

std::wstring current_exe_path()
{
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    if (n == 0 || n >= MAX_PATH * 2)
        return {};
    return std::wstring(buf, n);
}

std::wstring make_pipe_name()
{
    static std::atomic<uint32_t> counter{ 0 };
    const uint32_t seq = ++counter;
    wchar_t buf[160];
    swprintf(buf, 160, L"\\\\.\\pipe\\LightExplorerTermAdmin-%lu-%llu-%lu", GetCurrentProcessId(),
             static_cast<unsigned long long>(GetTickCount64()), seq);
    return buf;
}

// SECURITY_DESCRIPTOR whose DACL allows only SYSTEM, Administrators and the current user
// (the elevated helper runs with the same user SID).
bool make_user_pipe_security(std::vector<unsigned char>& sd_storage)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> buf(size);
    bool ok = size > 0 && GetTokenInformation(token, TokenUser, buf.data(), size, &size);
    CloseHandle(token);
    if (!ok)
        return false;
    auto* tu = reinterpret_cast<TOKEN_USER*>(buf.data());
    LPWSTR sid_str = nullptr;
    if (!ConvertSidToStringSidW(tu->User.Sid, &sid_str) || !sid_str)
        return false;
    std::wstring sddl = L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;";
    sddl += sid_str;
    sddl += L")";
    LocalFree(sid_str);
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr) || !sd)
        return false;
    // Copy into our storage so the caller owns a plain buffer.
    const DWORD sd_size = GetSecurityDescriptorLength(sd);
    sd_storage.resize(sd_size);
    memcpy(sd_storage.data(), sd, sd_size);
    LocalFree(sd);
    return true;
}

// ---- helper side ----

int run_admin_helper(const std::wstring& pipe_name, const std::wstring& shell_token,
                     const std::wstring& cwd, int cols, int rows)
{
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 500; ++attempt) {
        pipe = CreateFileW(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE)
            break;
        Sleep(10);
    }
    if (pipe == INVALID_HANDLE_VALUE)
        return 1;

    auto backend = make_win32_terminal_backend();
    TerminalLaunchSpec spec;
    spec.shell = (shell_token == L"cmd") ? TerminalShell::Cmd : TerminalShell::PowerShell;
    spec.cwd = cwd;
    std::wstring err;
    if (!backend->start(spec, cols, rows, err)) {
        const uint32_t type = kFrameError;
        write_frame(pipe, type, err.c_str(), static_cast<uint32_t>(err.size() * sizeof(wchar_t)));
        write_frame(pipe, kFrameExited, nullptr, 0);
        CloseHandle(pipe);
        return 1;
    }
    backend->set_output_callback([]() {});

    const uint32_t self_pid = static_cast<uint32_t>(GetCurrentProcessId());
    write_frame(pipe, kFrameReady, &self_pid, sizeof(self_pid));
    write_frame(pipe, kFramePid, &self_pid, sizeof(self_pid));

    std::atomic<bool> pipe_closed{ false };
    std::atomic<bool> active{ true };
    std::mutex write_mutex;
    std::atomic<HANDLE> reader_native{ nullptr };
    std::thread reader([&]() {
        HANDLE dup = nullptr;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &dup, 0, FALSE,
                        DUPLICATE_SAME_ACCESS);
        reader_native.store(dup);
        uint32_t type = 0;
        std::string payload;
        while (!pipe_closed.load()) {
            if (!read_frame(pipe, type, payload))
                break;
            if (type == kFrameInput) {
                backend->write(payload);
            } else if (type == kFrameResize && payload.size() >= 8) {
                int32_t c = 0, r = 0;
                memcpy(&c, payload.data(), 4);
                memcpy(&r, payload.data() + 4, 4);
                backend->resize(c, r);
            } else if (type == kFrameActive && !payload.empty()) {
                const bool on = payload[0] != 0;
                active.store(on);
                if (on)
                    backend->request_full_redraw();
            }
        }
        pipe_closed.store(true);
    });

    auto send_output = [&](const std::string& out) {
        if (out.empty())
            return true;
        std::lock_guard<std::mutex> lock(write_mutex);
        return write_frame(pipe, kFrameOutput, out.data(), static_cast<uint32_t>(out.size()));
    };

    while (!pipe_closed.load() && !backend->exited()) {
        if (active.load()) {
            std::string out;
            if (backend->drain(out) > 0 && !send_output(out)) {
                pipe_closed.store(true);
                break;
            }
        }
        Sleep(15);
    }
    if (active.load() && !pipe_closed.load()) {
        std::string out;
        if (backend->drain(out) > 0)
            send_output(out);
        write_frame(pipe, kFrameExited, nullptr, 0);
    }
    backend->stop();
    if (!pipe_closed.load()) {
        // Unblock the reader thread waiting on ReadFile.
        HANDLE rn = reader_native.load();
        if (rn)
            CancelSynchronousIo(rn);
    }
    if (reader.joinable())
        reader.join();
    HANDLE rn = reader_native.exchange(nullptr);
    if (rn)
        CloseHandle(rn);
    CloseHandle(pipe);
    return 0;
}

// ---- app side (pipe client to the elevated helper) ----

class AdminTerminalBackend final : public TerminalBackend {
public:
    explicit AdminTerminalBackend(TerminalAdminHelperOptions options) : options_(std::move(options)) {}
    ~AdminTerminalBackend() override { stop(); }

    void set_output_callback(std::function<void()> cb) override
    {
        std::lock_guard<std::mutex> lock(cb_mutex_);
        callback_ = std::move(cb);
    }

    bool start(const TerminalLaunchSpec& spec, int cols, int rows, std::wstring& error) override
    {
        stop();
        error_.clear();
        cols = std::clamp(cols, 20, 500);
        rows = std::clamp(rows, 4, 300);
        const std::wstring helper_exe = options_.helper_exe.empty() ? current_exe_path() : options_.helper_exe;
        if (helper_exe.empty()) {
            error = error_ = L"Unable to locate the terminal helper executable.";
            return false;
        }

        const std::wstring pipe_name = make_pipe_name();
        std::vector<unsigned char> sd_storage;
        SECURITY_ATTRIBUTES sa{};
        if (!make_user_pipe_security(sd_storage)) {
            error = error_ = L"Unable to secure the elevated terminal pipe.";
            return false;
        }
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = sd_storage.data();
        sa.bInheritHandle = FALSE;
        HANDLE pipe = CreateNamedPipeW(
            pipe_name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
            64u * 1024u, 64u * 1024u, 0, &sa);
        if (pipe == INVALID_HANDLE_VALUE) {
            error = error_ = L"Unable to create the elevated terminal pipe.";
            return false;
        }

        std::wstring params = L"--terminal-admin-helper " + quote_arg(pipe_name) +
                              (spec.shell == TerminalShell::Cmd ? L" cmd " : L" powershell ") +
                              quote_arg(spec.cwd) + L" " + std::to_wstring(cols) + L" " +
                              std::to_wstring(rows);
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_FLAG_NO_UI;
        sei.lpVerb = options_.elevate ? L"runas" : L"open";
        sei.lpFile = helper_exe.c_str();
        sei.lpParameters = params.c_str();
        sei.lpDirectory = spec.cwd.empty() ? nullptr : spec.cwd.c_str();
        sei.nShow = SW_HIDE;
        if (!ShellExecuteExW(&sei)) {
            const DWORD err = GetLastError();
            CloseHandle(pipe);
            if (err == ERROR_CANCELLED) {
                error = error_ = L"Elevation was canceled.";
            } else {
                error = error_ = L"Unable to start the elevated terminal helper (error " +
                                 std::to_wstring(err) + L").";
            }
            return false;
        }

        // Accept the helper connection with a timeout (UAC prompt time is excluded because
        // ShellExecuteEx returns only after the user accepted and the helper started).
        std::atomic<bool> connect_done{ false };
        std::atomic<bool> connect_ok{ false };
        std::atomic<HANDLE> connect_native{ nullptr };
        std::thread connector([&]() {
            HANDLE dup = nullptr;
            DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &dup, 0, FALSE,
                            DUPLICATE_SAME_ACCESS);
            connect_native.store(dup);
            const BOOL ok = ConnectNamedPipe(pipe, nullptr);
            const DWORD e = GetLastError();
            connect_ok.store(ok != FALSE || e == ERROR_PIPE_CONNECTED);
            connect_done.store(true);
        });
        const ULONGLONG wait_start = GetTickCount64();
        while (!connect_done.load() && GetTickCount64() - wait_start < kConnectTimeoutMs)
            Sleep(5);
        if (!connect_done.load()) {
            HANDLE cn = connect_native.load();
            if (cn)
                CancelSynchronousIo(cn);
            connector.join();
            cn = connect_native.exchange(nullptr);
            if (cn)
                CloseHandle(cn);
            CloseHandle(pipe);
            error = error_ = L"Timed out waiting for the elevated terminal helper.";
            return false;
        }
        connector.join();
        HANDLE cn = connect_native.exchange(nullptr);
        if (cn)
            CloseHandle(cn);
        if (!connect_ok.load()) {
            CloseHandle(pipe);
            error = error_ = L"Unable to connect to the elevated terminal helper.";
            return false;
        }

        // Wait for Ready (or Error) before exposing the session.
        const ULONGLONG ready_start = GetTickCount64();
        bool ready = false;
        while (GetTickCount64() - ready_start < kConnectTimeoutMs && !ready) {
            DWORD avail = 0;
            if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) {
                error = error_ = L"The elevated terminal helper disconnected.";
                break;
            }
            if (avail >= sizeof(FrameHeader)) {
                uint32_t type = 0;
                std::string payload;
                if (!read_frame(pipe, type, payload)) {
                    error = error_ = L"The elevated terminal helper disconnected.";
                    break;
                }
                if (type == kFrameReady && payload.size() >= 4) {
                    uint32_t pid = 0;
                    memcpy(&pid, payload.data(), 4);
                    pid_.store(pid);
                    ready = true;
                } else if (type == kFramePid && payload.size() >= 4) {
                    uint32_t pid = 0;
                    memcpy(&pid, payload.data(), 4);
                    pid_.store(pid);
                } else if (type == kFrameError) {
                    const size_t chars = payload.size() / sizeof(wchar_t);
                    if (chars > 0) {
                        std::wstring msg(chars, L'\0');
                        memcpy(msg.data(), payload.data(), chars * sizeof(wchar_t));
                        error = error_ = msg;
                    } else {
                        error = error_ = L"Unable to start the elevated terminal shell.";
                    }
                    break;
                } else if (type == kFrameExited) {
                    error = error_ = L"The elevated terminal shell exited during startup.";
                    break;
                }
            } else {
                Sleep(10);
            }
        }
        if (!ready) {
            if (error_.empty())
                error = error_ = L"Timed out waiting for the elevated terminal helper.";
            else
                error = error_;
            CloseHandle(pipe);
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(write_mutex_);
            pipe_ = pipe;
        }
        running_.store(true);
        exited_.store(false);
        active_.store(true);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_.clear();
            need_reset_prefix_ = false;
        }
        reader_ = std::thread([this, pipe]() { reader_loop(pipe); });
        return true;
    }

    void write(const std::string& bytes) override
    {
        if (bytes.empty())
            return;
        std::lock_guard<std::mutex> lock(write_mutex_);
        if (pipe_ && running_.load())
            write_frame(pipe_, kFrameInput, bytes.data(), static_cast<uint32_t>(bytes.size()));
    }

    void resize(int cols, int rows) override
    {
        std::lock_guard<std::mutex> lock(write_mutex_);
        if (!pipe_)
            return;
        int32_t payload[2] = { std::clamp(cols, 20, 500), std::clamp(rows, 4, 300) };
        write_frame(pipe_, kFrameResize, payload, sizeof(payload));
    }

    size_t drain(std::string& out) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_.load() || pending_.empty())
            return 0;
        out.append(pending_);
        const size_t n = pending_.size();
        pending_.clear();
        return n;
    }

    bool running() const override { return running_.load(); }
    bool exited() const override { return exited_.load(); }

    bool set_active(bool want) override
    {
        if (!running_.load() || exited_.load())
            return false;
        uint8_t payload = want ? 1 : 0;
        {
            std::lock_guard<std::mutex> wlock(write_mutex_);
            if (!pipe_)
                return false;
            if (!write_frame(pipe_, kFrameActive, &payload, 1))
                return false;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            active_.store(want);
            if (!want) {
                pending_.clear();
                need_reset_prefix_ = false;
            } else {
                pending_.clear();
                need_reset_prefix_ = true;
            }
        }
        return true;
    }

    unsigned long process_id() const override { return pid_.load(); }

    const std::wstring& last_error() const override { return error_; }

    void stop() override
    {
        running_.store(false);
        exited_.store(true);
        active_.store(false);
        // Cancel a blocked ReadFile in the reader thread, then join before closing handles.
        HANDLE rn = reader_native_.load();
        if (reader_.joinable()) {
            if (rn)
                CancelSynchronousIo(rn);
            reader_.join();
        }
        rn = reader_native_.exchange(nullptr);
        if (rn)
            CloseHandle(rn);
        {
            std::lock_guard<std::mutex> lock(write_mutex_);
            if (pipe_) {
                CloseHandle(pipe_);
                pipe_ = nullptr;
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_.clear();
            need_reset_prefix_ = false;
        }
        pid_.store(0);
    }

private:
    void reader_loop(HANDLE pipe)
    {
        HANDLE dup = nullptr;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &dup, 0, FALSE,
                        DUPLICATE_SAME_ACCESS);
        reader_native_.store(dup);
        uint32_t type = 0;
        std::string payload;
        while (running_.load()) {
            if (!read_frame(pipe, type, payload))
                break;
            if (type == kFrameOutput) {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (active_.load()) {
                        if (need_reset_prefix_) {
                            // Reset any partial VT sequence from before the pause, then the
                            // helper's full-screen snapshot is parsed from ground state.
                            pending_.append("\x07\x1b\x1b", 3);
                            need_reset_prefix_ = false;
                        }
                        if (pending_.size() < 8u * 1024u * 1024u)
                            pending_.append(payload);
                    }
                }
                notify();
            } else if (type == kFramePid && payload.size() >= 4) {
                uint32_t pid = 0;
                memcpy(&pid, payload.data(), 4);
                pid_.store(pid);
            } else if (type == kFrameError) {
                const size_t chars = payload.size() / sizeof(wchar_t);
                if (chars > 0) {
                    std::wstring msg(chars, L'\0');
                    memcpy(msg.data(), payload.data(), chars * sizeof(wchar_t));
                    error_ = msg;
                }
            } else if (type == kFrameExited) {
                exited_.store(true);
                running_.store(false);
                notify();
            }
        }
        // Pipe EOF (helper exited or parent stopped): mark exited unless we are stopping.
        if (running_.exchange(false)) {
            exited_.store(true);
            notify();
        }
    }

    void notify()
    {
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lock(cb_mutex_);
            cb = callback_;
        }
        if (cb)
            cb();
    }

    TerminalAdminHelperOptions options_;
    std::function<void()> callback_;
    std::mutex cb_mutex_;
    std::mutex write_mutex_;
    std::mutex mutex_;
    std::string pending_;
    bool need_reset_prefix_ = false;
    HANDLE pipe_ = nullptr;
    std::thread reader_;
    std::atomic<HANDLE> reader_native_{ nullptr };
    std::atomic<bool> running_{ false };
    std::atomic<bool> exited_{ false };
    std::atomic<bool> active_{ false };
    std::atomic<uint32_t> pid_{ 0 };
    std::wstring error_;
};

}  // namespace

std::unique_ptr<TerminalBackend> make_win32_admin_terminal_backend(const TerminalAdminHelperOptions* options)
{
    TerminalAdminHelperOptions opts;
    if (options)
        opts = *options;
    return std::make_unique<AdminTerminalBackend>(std::move(opts));
}

bool handle_terminal_admin_helper_command_line(const wchar_t* cmdline, int* exit_code)
{
    if (exit_code)
        *exit_code = 1;
    if (!cmdline)
        return false;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(cmdline, &argc);
    if (!argv)
        return false;
    bool handled = false;
    if (argc >= 2 && wcscmp(argv[1], L"--terminal-admin-helper") == 0) {
        handled = true;
        if (argc >= 7) {
            const std::wstring pipe_name = argv[2];
            const std::wstring shell = argv[3];
            const std::wstring cwd = argv[4];
            const int cols = _wtoi(argv[5]);
            const int rows = _wtoi(argv[6]);
            const int code = run_admin_helper(pipe_name, shell, cwd, cols, rows);
            if (exit_code)
                *exit_code = code;
        }
    }
    LocalFree(argv);
    return handled;
}

}  // namespace ui
