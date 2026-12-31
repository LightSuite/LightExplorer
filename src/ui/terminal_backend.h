#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace ui {

// Embedded terminal shells (base shell hosted in the hidden console).
enum class TerminalShell {
    PowerShell = 0,  // pwsh.exe when installed, otherwise Windows PowerShell
    Cmd = 1,         // cmd.exe
};

// One persistent embedded session per menu entry: normal and elevated variants of each shell.
enum class TerminalMode {
    PowerShell = 0,
    Terminal = 1,
    PowerShellAdmin = 2,
    TerminalAdmin = 3,
};

inline bool terminal_mode_is_admin(TerminalMode mode)
{
    return mode == TerminalMode::PowerShellAdmin || mode == TerminalMode::TerminalAdmin;
}

inline TerminalShell terminal_mode_shell(TerminalMode mode)
{
    return (mode == TerminalMode::Terminal || mode == TerminalMode::TerminalAdmin) ? TerminalShell::Cmd
                                                                                  : TerminalShell::PowerShell;
}

struct TerminalLaunchSpec {
    TerminalShell shell = TerminalShell::PowerShell;
    std::wstring cwd;
};

// Test/smoke override for the elevated helper launcher. Production uses the current exe with
// ShellExecuteEx("runas"); the smoke probe supplies a separate helper test executable and
// elevate=false so the pipe protocol/helper can be exercised without auto-accepting UAC.
struct TerminalAdminHelperOptions {
    std::wstring helper_exe;
    bool elevate = true;
};

// Platform seam for the terminal pane. The real implementations are the hidden Win32 console
// backend (terminal_console.cpp) and the elevated named-pipe helper backend (terminal_admin.cpp);
// the render harness injects deterministic fakes.
class TerminalBackend {
public:
    virtual ~TerminalBackend() = default;

    // Called from a reader thread whenever new output or process exit is available.
    virtual void set_output_callback(std::function<void()> cb) = 0;
    // Starts a fresh embedded session in `cwd`. Fails with a user-facing error message.
    virtual bool start(const TerminalLaunchSpec& spec, int cols, int rows, std::wstring& error) = 0;
    // Sends UTF-8 input bytes to the running session.
    virtual void write(const std::string& bytes) = 0;
    // Resizes the hosted console (and therefore the shell).
    virtual void resize(int cols, int rows) = 0;
    // Appends pending UTF-8 output to `out`; returns the number of bytes appended.
    virtual size_t drain(std::string& out) = 0;
    virtual bool running() const = 0;
    virtual bool exited() const = 0;
    // Attaches/detaches (or pauses/resumes for the pipe-backed admin backend) without killing
    // the child shell; only one hidden console is attached to the host process at a time.
    virtual bool set_active(bool active) = 0;
    // Forces the next output chunk to be a full-screen VT snapshot (after being inactive).
    virtual void request_full_redraw() {}
    // OS process id of the live helper/shell (0 when not running); used by smoke probes.
    virtual unsigned long process_id() const { return 0; }
    // Terminates the process tree and releases every handle/thread.
    virtual void stop() = 0;
    // Human-readable error from the last failed start (e.g. UAC cancelled).
    virtual const std::wstring& last_error() const
    {
        static const std::wstring empty;
        return empty;
    }
};

// Non-elevated embedded backend: hidden windowless console attached to the host process.
std::unique_ptr<TerminalBackend> make_win32_terminal_backend();
// Elevated embedded backend: UAC-elevated helper process bridged over a user-only named pipe.
std::unique_ptr<TerminalBackend> make_win32_admin_terminal_backend(
    const TerminalAdminHelperOptions* options = nullptr);
// Helper entry point for `LightExplorer.exe --terminal-admin-helper <pipe> <shell> <cwd> <cols>
// <rows>`. Returns true when the command line is the admin helper; main() must return
// *exit_code immediately without creating any window (see docs/agents/memory.md).
bool handle_terminal_admin_helper_command_line(const wchar_t* cmdline, int* exit_code);

}  // namespace ui
