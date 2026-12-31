#include <algorithm>
#include <cstdint>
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
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <knownfolders.h>

#include "app_version.h"
#include "core/explorer_integration.h"
#include "core/model.h"
#include "core/taskbar_pin.h"
#include "platform/shell_menu_host.h"
#include "platform/taskbar_pin.h"
#include "platform/win32_platform.h"
#include "ui/main_window.h"
#include "ui/text.h"

namespace {

void enable_per_monitor_dpi()
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32)
        return;
    using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    auto set_context = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
        reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")));
    if (set_context) {
        if (set_context(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
            return;
        if (GetLastError() == ERROR_ACCESS_DENIED)
            return;
    }
    using SetProcessDpiAwareFn = BOOL(WINAPI*)();
    auto set_aware = reinterpret_cast<SetProcessDpiAwareFn>(
        reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDPIAware")));
    if (set_aware)
        set_aware();
}

bool is_process_elevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const bool elevated = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) &&
                          elevation.TokenIsElevated != 0;
    CloseHandle(token);
    return elevated;
}

bool exe_name_is_dev()
{
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0)
        return false;
    return core::exe_name_is_dev(std::wstring(buf, len));
}

void write_console_line(const std::wstring& text)
{
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (out && out != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            const std::wstring line = text + L"\r\n";
            WriteConsoleW(out, line.c_str(), static_cast<DWORD>(line.size()), &written, nullptr);
        }
        FreeConsole();
    }
}

// CLI result: print to the parent console when launched from a terminal; otherwise (Start Menu
// shortcut) show a brief message box. --silent suppresses both and only leaves the exit code.
void notify_cli_result(const std::wstring& text, bool is_error, bool silent)
{
    if (silent)
        return;
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        HANDLE out = GetStdHandle(is_error ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
        if (out && out != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            const std::wstring line = text + L"\r\n";
            WriteConsoleW(out, line.c_str(), static_cast<DWORD>(line.size()), &written, nullptr);
        }
        FreeConsole();
        return;
    }
    MessageBoxW(nullptr, text.c_str(), L"LightExplorer",
                (is_error ? MB_ICONERROR : MB_ICONINFORMATION) | MB_OK);
}

std::wstring ascii_lower(std::wstring s)
{
    for (wchar_t& c : s)
        if (c >= L'A' && c <= L'Z')
            c = static_cast<wchar_t>(c + 32);
    return s;
}

std::wstring known_folder_path(REFKNOWNFOLDERID id)
{
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &p)) && p)
        out = p;
    if (p)
        CoTaskMemFree(p);
    if (SUCCEEDED(hr))
        CoUninitialize();
    return out;
}

// Standard taskbar jump-list tasks shown on right-click (New window, Open Downloads/Documents).
void add_jump_task(IObjectCollection* tasks, const std::wstring& exe, const wchar_t* title,
                   const wchar_t* args)
{
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                reinterpret_cast<void**>(&link))) ||
        !link)
        return;
    link->SetPath(exe.c_str());
    if (args && *args)
        link->SetArguments(args);
    link->SetDescription(title);
    link->SetIconLocation(exe.c_str(), 0);
    tasks->AddObject(link);
    link->Release();
}

void register_jump_list_tasks(const std::wstring& exe, const wchar_t* aumid)
{
    if (exe.empty())
        return;
    ICustomDestinationList* dest = nullptr;
    if (FAILED(CoCreateInstance(CLSID_DestinationList, nullptr, CLSCTX_INPROC_SERVER,
                                IID_ICustomDestinationList, reinterpret_cast<void**>(&dest))) ||
        !dest)
        return;
    // Without an explicit AppUserModelID, SetAppID must be skipped: BeginList then deduces the
    // same system-assigned identity as the taskbar button (docs: SetAppID is for explicit IDs).
    if (aumid && *aumid)
        dest->SetAppID(aumid);
    UINT max_slots = 0;
    IObjectArray* removed = nullptr;
    if (FAILED(dest->BeginList(&max_slots, IID_IObjectArray, reinterpret_cast<void**>(&removed)))) {
        dest->Release();
        return;
    }
    if (removed)
        removed->Release();
    IObjectCollection* tasks = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IObjectCollection, reinterpret_cast<void**>(&tasks))) &&
        tasks) {
        add_jump_task(tasks, exe, L"New window", L"--new-window");
        add_jump_task(tasks, exe, L"Open Downloads", L"--new-window --path shell:Downloads");
        add_jump_task(tasks, exe, L"Open Documents", L"--new-window --path shell:Documents");
        if (SUCCEEDED(dest->AddUserTasks(tasks)))
            dest->CommitList();
        else
            dest->AbortList();
        tasks->Release();
    } else {
        dest->AbortList();
    }
    dest->Release();
}

void register_jump_list_tasks_async(std::wstring exe, std::wstring aumid)
{
    // Shell destination-list COM calls can wait on Explorer/Shell state during a cold logon.
    // Keep them off the path that creates and first-paints the main window.
    std::thread([exe = std::move(exe), aumid = std::move(aumid)]() {
        Sleep(250);  // let the first-frame and 150 ms open transition finish before shell work
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        if (SUCCEEDED(hr)) {
            register_jump_list_tasks(exe, aumid.empty() ? nullptr : aumid.c_str());
            CoUninitialize();
        }
    }).detach();
}

bool launch_real_explorer(const std::wstring& arg)
{
    wchar_t windir[MAX_PATH]{};
    const UINT n = GetWindowsDirectoryW(windir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return false;
    const std::wstring exe = std::wstring(windir, n) + L"\\explorer.exe";
    std::wstring cmd = L"\"" + exe + L"\"";
    if (!arg.empty())
        cmd += L" \"" + arg + L"\"";
    std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(exe.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE, 0,
                                   nullptr, nullptr, &si, &pi);
    if (ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return ok != FALSE;
}

// Resolves shell namespace names / CLSIDs passed by Folder\\shell\\open to real folders this
// app can navigate (This PC, Desktop, Documents, Downloads, user profile, known libraries).
// Anything else (Control Panel, AppsFolder, special CLSIDs) is handed back to real Explorer.
// Returns 1 when already handled by Explorer (caller exits).
int resolve_shell_start(std::wstring& path)
{
    if (path.size() >= 2 && path.front() == L'"' && path.back() == L'"')
        path = path.substr(1, path.size() - 2);
    const std::wstring lower = ascii_lower(path);
    if (lower.rfind(L"shell:", 0) != 0 && lower.rfind(L"::", 0) != 0 &&
        lower.find(L"{20d04fe0-3aea-1069-a2d8-08002b30309d}") == std::wstring::npos &&
        lower.find(L"{59031a47-3f72-44a7-89c5-5595fe6b30ee}") == std::wstring::npos &&
        lower.find(L"{b4bfcc3a-db2c-424c-b029-7fe99a87c641}") == std::wstring::npos &&
        lower.find(L"{a8cdff1c-4878-43be-b5fd-f8091c1c60d0}") == std::wstring::npos &&
        lower.find(L"{fdd39ad0-238f-46af-adb4-6c85480369c7}") == std::wstring::npos &&
        lower.find(L"{088e3905-0323-4b02-9826-5d99428e115f}") == std::wstring::npos &&
        lower.find(L"{24ad3ad4-a569-4530-98e1-ab02f9417aa8}") == std::wstring::npos &&
        lower.find(L"{3dfdf296-dbec-4fb4-85e7-64b5f3b4e49d}") == std::wstring::npos &&
        lower.find(L"{18989b1d-99b5-455b-841c-ab7c74e4ddfc}") == std::wstring::npos &&
        lower.find(L"{645ff040-5081-101b-9f08-00aa002f954e}") == std::wstring::npos)
        return 0;

    std::wstring resolved;
    if (lower == L"shell:mycomputerfolder" ||
        lower.find(L"{20d04fe0-3aea-1069-a2d8-08002b30309d}") != std::wstring::npos)
        resolved = core::kThisPcPath;
    else if (lower == L"shell:desktop" ||
             lower.find(L"{b4bfcc3a-db2c-424c-b029-7fe99a87c641}") != std::wstring::npos)
        resolved = known_folder_path(FOLDERID_Desktop);
    else if (lower == L"shell:downloads" ||
             lower.find(L"{088e3905-0323-4b02-9826-5d99428e115f}") != std::wstring::npos)
        resolved = known_folder_path(FOLDERID_Downloads);
    else if (lower == L"shell:documents" || lower == L"shell:mydocuments" ||
             lower.find(L"{a8cdff1c-4878-43be-b5fd-f8091c1c60d0}") != std::wstring::npos ||
             lower.find(L"{fdd39ad0-238f-46af-adb4-6c85480369c7}") != std::wstring::npos)
        resolved = known_folder_path(FOLDERID_Documents);
    else if (lower == L"shell:pictures" || lower == L"shell:mypictures" ||
             lower.find(L"{24ad3ad4-a569-4530-98e1-ab02f9417aa8}") != std::wstring::npos)
        resolved = known_folder_path(FOLDERID_Pictures);
    else if (lower == L"shell:music" || lower == L"shell:mymusic" ||
             lower.find(L"{3dfdf296-dbec-4fb4-85e7-64b5f3b4e49d}") != std::wstring::npos)
        resolved = known_folder_path(FOLDERID_Music);
    else if (lower == L"shell:videos" || lower == L"shell:myvideo" ||
             lower.find(L"{18989b1d-99b5-455b-841c-ab7c74e4ddfc}") != std::wstring::npos)
        resolved = known_folder_path(FOLDERID_Videos);
    else if (lower == L"shell:usersfilesfolder" || lower == L"shell:profile" ||
             lower.find(L"{59031a47-3f72-44a7-89c5-5595fe6b30ee}") != std::wstring::npos)
        resolved = known_folder_path(FOLDERID_Profile);

    if (resolved.empty()) {
        launch_real_explorer(path);
        return 1;
    }
    path = resolved;
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    bool dev_mode = exe_name_is_dev();
    bool version_flag = false;
    bool new_window = false;
    bool explorer_pin_identity = false;
    bool import_pins_flag = false;
    bool shell_menu_host = false;
    uintptr_t shell_menu_in = 0;
    uintptr_t shell_menu_out = 0;
    core::ExplorerCliFlags integration_flags;
    std::wstring start_path;
    std::wstring start_select_path;
    std::wstring navigate_path;
    int picker_mode = 0;
    std::wstring picker_out;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg = argv[i];
            if (core::parse_explorer_cli_flag(arg, integration_flags)) {
                continue;
            } else if (arg == L"--shell-menu-host") {
                // Hidden internal mode: context-menu helper process (spawned only by the
                // production platform layer; DEV/exe-name DEV refuses to act as host).
                shell_menu_host = true;
                if (i + 2 < argc) {
                    shell_menu_in = static_cast<uintptr_t>(wcstoull(argv[i + 1], nullptr, 10));
                    shell_menu_out = static_cast<uintptr_t>(wcstoull(argv[i + 2], nullptr, 10));
                    i += 2;
                }
            } else if (arg == L"--dev") {
                dev_mode = true;
            } else if (arg == L"--version") {
                version_flag = true;
            } else if (arg == L"--new-window") {
                new_window = true;
            } else if (arg == core::kExplorerPinFlag && !dev_mode) {
                // Launched from the hijacked built-in File Explorer taskbar pin: group under
                // that pin's taskbar identity. Ignored in DEV (isolated identity always).
                explorer_pin_identity = true;
            } else if (arg == L"--import-explorer-pins") {
                import_pins_flag = true;
            } else if (arg == L"--navigate" && i + 1 < argc) {
                navigate_path = argv[++i];
            } else if (arg.rfind(L"--navigate=", 0) == 0) {
                navigate_path = arg.substr(11);
            } else if (arg == L"--path" && i + 1 < argc) {
                start_path = argv[++i];
            } else if (arg.rfind(L"--path=", 0) == 0) {
                start_path = arg.substr(7);
            } else if ((arg == L"--pick-folder" || arg == L"--pick-files") && i + 1 < argc) {
                picker_mode = arg == L"--pick-folder" ? 1 : 2;
                picker_out = argv[++i];
            } else if (!arg.empty() && arg[0] == L'/') {
                // Explorer-style switches when invoked through App Paths (e.g. /select,<file>).
                std::wstring lower;
                lower.reserve(arg.size());
                for (wchar_t c : arg)
                    lower.push_back((c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + 32) : c);
                auto tail_after = [&](const wchar_t* marker) -> std::wstring {
                    const size_t pos = lower.find(marker);
                    if (pos == std::wstring::npos)
                        return std::wstring();
                    return arg.substr(pos + std::wcslen(marker));
                };
                std::wstring target;
                bool select = false;
                if (lower.find(L"/select,") != std::wstring::npos) {
                    select = true;
                    target = tail_after(L"/select,");
                } else if (lower.find(L"/root,") != std::wstring::npos) {
                    target = tail_after(L"/root,");
                } else if (lower.find(L"/e,") != std::wstring::npos) {
                    target = tail_after(L"/e,");
                }
                if (select && target.empty() && i + 1 < argc)
                    target = argv[++i];
                while (target.size() >= 2 && target.front() == L'"' && target.back() == L'"')
                    target = target.substr(1, target.size() - 2);
                if (select && !target.empty()) {
                    const DWORD attrs = GetFileAttributesW(target.c_str());
                    if (attrs != INVALID_FILE_ATTRIBUTES) {
                        start_select_path = target;
                        const size_t slash = target.find_last_of(L"\\/");
                        if (slash != std::wstring::npos) {
                            if (slash == 2 && target.size() > 3 && target[1] == L':')
                                target = target.substr(0, 3);  // C:\file.txt -> C:\ (keep backslash)
                            else if (slash > 2)
                                target = target.substr(0, slash);
                        }
                    }
                }
                if (!target.empty())
                    start_path = target;
            } else if (!arg.empty() && arg[0] != L'-' && start_path.empty()) {
                start_path = arg;
            }
        }
        LocalFree(argv);
    }
    if (shell_menu_host) {
        if (dev_mode || shell_menu_in == 0 || shell_menu_out == 0)
            return 1;
        return platform::run_shell_menu_host(reinterpret_cast<void*>(shell_menu_in),
                                             reinterpret_cast<void*>(shell_menu_out));
    }
    enable_per_monitor_dpi();
    if (!start_path.empty()) {
        if (resolve_shell_start(start_path) == 1)
            return 0;
    }
    const core::AppIdentity identity = core::app_identity(dev_mode);

    if (dev_mode) {
        // DEV stays unelevated and fails closed before any data/mutex/window setup.
        if (is_process_elevated()) {
            MessageBoxW(nullptr,
                        L"LightExplorer DEV must not run elevated. Launch it from a normal (non-admin) "
                        L"session; the installed build keeps its own identity.",
                        L"LightExplorer DEV", MB_ICONERROR | MB_OK);
            return 1;
        }
    }

    if (version_flag) {
        write_console_line(std::wstring(L"LightExplorer ") + LIGHTEXPLORER_VERSION_WIDE +
                           (dev_mode ? L" (DEV)" : L""));
        return 0;
    }

    if (!navigate_path.empty()) {
        // Background navigation for an existing window: no focus, no input.
        if (HWND existing = FindWindowW(identity.window_class, nullptr)) {
            if (navigate_path.size() < 32000) {
                COPYDATASTRUCT cds{};
                cds.dwData = 0x4C454E41UL;  // 'LENA'
                cds.cbData = static_cast<DWORD>((navigate_path.size() + 1) * sizeof(wchar_t));
                cds.lpData = const_cast<wchar_t*>(navigate_path.c_str());
                DWORD_PTR result = 0;
                if (SendMessageTimeoutW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds),
                                        SMTO_ABORTIFHUNG, 3000, &result) &&
                    result)
                    return 0;
                return 2;
            }
            return 2;
        }
        // No window yet: open normally at the requested folder.
        start_path = navigate_path;
    }

    if (integration_flags.on || integration_flags.off) {
        if (integration_flags.on && integration_flags.off) {
            notify_cli_result(L"Choose either --explorer-on or --explorer-off, not both.", true,
                              integration_flags.silent);
            return core::kExplorerCliError;
        }
        const HRESULT cli_com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        core::IntegrationResult result;
        {
            platform::Win32Platform integration_platform(dev_mode, {});
            result = core::run_explorer_integration(integration_platform, integration_flags.on,
                                                    !integration_flags.no_taskbar,
                                                    integration_flags.folder_verb);
        }
        if (SUCCEEDED(cli_com))
            CoUninitialize();
        notify_cli_result(result.message, result.error, integration_flags.silent);
        return result.exit_code;
    }

    if (import_pins_flag) {
        // Post-install per-user migration (and manual CLI): merge Windows Explorer Quick access
        // pinned folders into LightExplorer's pinned list without duplicates or overwriting the
        // user's existing pins. Writes only LightExplorer's own settings.ini.
        const HRESULT cli_com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        int added = 0;
        {
            platform::Win32Platform pin_platform(dev_mode, {});
            core::Settings s = pin_platform.load_settings();
            std::vector<std::wstring> existing = s.pinned;
            if (existing.empty()) {
                for (int i = 0; i < static_cast<int>(core::KnownFolder::Count); ++i)
                    existing.push_back(pin_platform.known_folder(static_cast<core::KnownFolder>(i)));
            }
            const std::vector<std::wstring> incoming = pin_platform.read_explorer_pinned_folders();
            const std::vector<std::wstring> merged = core::merge_pinned_folders(existing, incoming, 24);
            for (const auto& p : merged) {
                if (!std::any_of(existing.begin(), existing.end(),
                                 [&](const std::wstring& q) { return core::iequals(q, p); }))
                    ++added;
            }
            if (added > 0) {
                s.pinned = merged;
                pin_platform.save_settings(s);
            }
        }
        if (SUCCEEDED(cli_com))
            CoUninitialize();
        if (!integration_flags.silent) {
            write_console_line(L"Imported " + std::to_wstring(added) +
                               L" pinned folder(s) from Windows Explorer.");
        }
        return 0;
    }

    // Pickers bypass single-instance reuse/mutex: multiple apps may own modal pickers at once.
    const bool picker_launch = picker_mode != 0;
    if (picker_launch)
        new_window = true;

    // A legacy pinned taskbar shortcut cached without an explicit AUMID only groups with a
    // process using the system implicit identity (stable exe path), so skip our explicit ID in
    // that case; DEV always keeps its isolated DEV ID.
    const bool explicit_aumid =
        dev_mode || explorer_pin_identity || platform::use_explicit_taskbar_aumid();
    if (explicit_aumid)
        SetCurrentProcessExplicitAppUserModelID(
            explorer_pin_identity && !dev_mode ? core::kExplorerPinAumid : identity.aumid);

    HANDLE mutex = CreateMutexW(nullptr, FALSE, identity.mutex_name);
    bool already_running = mutex && GetLastError() == ERROR_ALREADY_EXISTS;
    if (dev_mode && !mutex) {
        MessageBoxW(nullptr,
                    L"LightExplorer DEV could not create its single-instance mutex. Aborting instead of "
                    L"falling back to the installed app's instance.",
                    L"LightExplorer DEV", MB_ICONERROR | MB_OK);
        return 1;
    }
    // Windows taskbar middle-click launches the pinned shortcut in a fresh process (it does not
    // send a click to the running window); the installer stamps the shortcuts with --new-window
    // so that launch always opens a new window. A normal taskbar click activates the existing
    // button without starting a process, and a bare second launch (no --new-window) still behaves
    // like a Windows taskbar button click: inactive/minimized -> restore and foreground;
    // already foreground -> minimize. --navigate is forwarded before the mutex check.
    // Forward /select,<file> directly to an existing window so rapid "Reveal in Explorer" calls
    // never spawn a storm of processes or stall waiting on startup/COM initialization.
    if (!start_select_path.empty() && !new_window && !dev_mode) {
        if (HWND existing = FindWindowW(identity.window_class, nullptr)) {
            if (start_path.size() + start_select_path.size() < 32000) {
                std::wstring payload;
                payload.reserve(start_path.size() + start_select_path.size() + 2);
                payload.append(start_path);
                payload.push_back(L'\0');
                payload.append(start_select_path);
                payload.push_back(L'\0');
                COPYDATASTRUCT cds{};
                cds.dwData = 0x4C45534CUL;  // 'LESL'
                cds.cbData = static_cast<DWORD>(payload.size() * sizeof(wchar_t));
                cds.lpData = const_cast<wchar_t*>(payload.data());
                DWORD_PTR result = 0;
                if (SendMessageTimeoutW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds),
                                        SMTO_ABORTIFHUNG, 500, &result) &&
                    result) {
                    ShowWindow(existing, IsIconic(existing) ? SW_RESTORE : SW_SHOW);
                    SetForegroundWindow(existing);
                    return 0;
                }
            }
        }
    }

    if (already_running && !new_window) {
        HWND existing = FindWindowW(identity.window_class, nullptr);
        bool hung = existing && IsHungAppWindow(existing);
        if (existing && !hung) {
            DWORD_PTR ping = 0;
            if (!SendMessageTimeoutW(existing, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 2500, &ping))
                hung = true;
        }
        if (hung) {
            // Standard self-healing: replace our own unresponsive instance instead of staying stuck.
            DWORD pid = 0;
            GetWindowThreadProcessId(existing, &pid);
            HANDLE proc = pid ? OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION,
                                            FALSE, pid) : nullptr;
            if (proc) {
                wchar_t other[MAX_PATH * 2]{};
                DWORD other_len = static_cast<DWORD>(std::size(other));
                wchar_t self[MAX_PATH * 2]{};
                const DWORD self_len = GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
                const bool same_exe = QueryFullProcessImageNameW(proc, 0, other, &other_len) &&
                                      self_len > 0 && _wcsicmp(other, self) == 0;
                if (same_exe) {
                    TerminateProcess(proc, 1);
                    WaitForSingleObject(proc, 1500);
                }
                CloseHandle(proc);
            }
            CloseHandle(mutex);
            mutex = CreateMutexW(nullptr, FALSE, identity.mutex_name);
            already_running = mutex && GetLastError() == ERROR_ALREADY_EXISTS;
            existing = already_running ? FindWindowW(identity.window_class, nullptr) : nullptr;
        }
        const core::LaunchDecision decision =
            core::decide_launch(already_running, new_window, !start_path.empty(), picker_launch);
        if (!decision.create_window) {
            if (existing) {
                if (decision.forward_path && start_path.size() < 32000) {
                    COPYDATASTRUCT cds{};
                    cds.dwData = 0x4C454E41UL;  // 'LENA'
                    cds.cbData = static_cast<DWORD>((start_path.size() + 1) * sizeof(wchar_t));
                    cds.lpData = const_cast<wchar_t*>(start_path.c_str());
                    DWORD_PTR result = 0;
                    SendMessageTimeoutW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds),
                                        SMTO_ABORTIFHUNG, 1500, &result);
                }
                if (decision.toggle_existing) {
                    if (IsIconic(existing)) {
                        ShowWindow(existing, SW_RESTORE);
                        SetForegroundWindow(existing);
                    } else if (GetForegroundWindow() == existing) {
                        PostMessageW(existing, WM_SYSCOMMAND, SC_MINIMIZE, 0);
                    } else {
                        ShowWindow(existing, SW_SHOW);
                        SetForegroundWindow(existing);
                    }
                } else {
                    ShowWindow(existing, IsIconic(existing) ? SW_RESTORE : SW_SHOW);
                    SetForegroundWindow(existing);
                }
            }
            CloseHandle(mutex);
            return 0;
        }
    }
    if (!dev_mode)
        RegisterApplicationRestart(nullptr, 0);

    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (!dev_mode && !picker_launch && !explorer_pin_identity) {
        wchar_t self[MAX_PATH * 2]{};
        if (GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self))) > 0)
            register_jump_list_tasks_async(self, explicit_aumid ? identity.aumid : L"");
    }
    if (!text_init()) {
        if (SUCCEEDED(com))
            CoUninitialize();
        if (mutex)
            CloseHandle(mutex);
        return 1;
    }

    int exit_code = 0;
    {
        MainWindow window(instance, dev_mode, start_path, picker_mode, picker_out, already_running,
                          already_running || new_window || !start_path.empty(), new_window,
                          start_select_path);
        if (window.create())
            exit_code = window.run();
        else
            exit_code = 1;
    }

    text_shutdown();
    if (SUCCEEDED(com))
        CoUninitialize();
    if (mutex)
        CloseHandle(mutex);
    return exit_code;
}
