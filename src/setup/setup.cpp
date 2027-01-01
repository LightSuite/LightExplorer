// LightExplorer per-user setup / uninstaller.
//
// Modes:
//   (no args)                     Themed installer UI (per-user, asInvoker)
//   --uninstall                   Themed uninstaller UI
//   --silent | --unattended       No UI (automation/tests); never launches the app unless
//                                 --relaunch is passed (in-app updater).
//   --no-launch                   Disable the "Launch LightExplorer after installing" option
//   --no-shortcuts                Disable Desktop + Start Menu shortcuts
//   --no-desktop | --no-startmenu Granular shortcut opt-outs
//   --no-shell                    Disable the default file manager option
//   --default-manager | --no-default-manager
//   --dir <path>                  Install directory override
//   --wait-pid <pid>              Wait for the running app to exit before replacing files
//   --relaunch                    Launch the installed app after a successful silent install
//
// Payload: LightExplorer.exe embedded as RCDATA 501. The installer is per-user (no
// administrator rights) and every integration is HKCU-only and reversible.

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <functional>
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
#include <windowsx.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propsys.h>
#include <tlhelp32.h>
#include <initguid.h>
#include <knownfolders.h>

#include "app_version.h"
#include "core/explorer_integration.h"
#include "core/model.h"
#include "core/setup_trace.h"
#include "platform/hook_host_control.h"
#include "platform/shell_restart.h"
#include "platform/taskbar_pin.h"
#include "ui/fonts.h"
#include "ui/gfx.h"
#include "ui/text.h"
#include "ui/theme.h"

namespace {

struct Options {
    bool uninstall = false;
    bool silent = false;
    bool no_shortcuts = false;
    bool no_launch = false;
    bool relaunch = false;
    bool legacy_no_shell = false;
    unsigned long wait_pid = 0;
    std::wstring dir;
    int opt_desktop = -1;
    int opt_startmenu = -1;
    int opt_launch = -1;
    int opt_default_manager = -1;
    int opt_taskbar = -1;
    int opt_folder_verb = -1;
};

struct InstallChoices {
    bool desktop = true;
    bool startmenu = true;
    bool apply_default_manager = false;  // only explicit CLI shell/default-manager flags
    bool default_manager = false;
    bool folder_verb = true;
    bool apply_taskbar = false;          // only explicit CLI --taskbar / --no-taskbar
    bool taskbar = false;
    bool launch = true;
};

struct DetectedState {
    bool installed_before = false;
    bool folder_verb_registered = true;
    bool context_entry_enabled = true;
    bool default_manager_active = false;
    bool hook_host_registered = false;
};

const wchar_t* kAppName = L"LightExplorer";
const wchar_t* kPublisher = L"Daniel Khadour";
const wchar_t* kUninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\LightExplorer";
const wchar_t* kSetupKey = L"Software\\LightExplorer\\Setup";
const wchar_t* kIntegrationBackupKey = L"Software\\LightExplorer\\IntegrationBackup";
const wchar_t* kVerbDir = L"Software\\Classes\\Directory\\shell\\LightExplorer";
const wchar_t* kVerbBg = L"Software\\Classes\\Directory\\Background\\shell\\LightExplorer";
const wchar_t* kVerbDrive = L"Software\\Classes\\Drive\\shell\\LightExplorer";
const wchar_t* kDefaultClass = L"LightExplorer.Open";

enum : int {
    kCtlNone = 0,
    kCtlPrimary = 1,
    kCtlSecondary = 2,
    kCtlCopyLogs = 3,
    kCtlOptDesktop = 10,
    kCtlOptStartMenu = 11,
    kCtlOptLaunch = 12,
    kCtlOptDefaultManager = 13,
};

// Progress stages shared by core work and the setup window.
enum ProgressStage : int {
    kStagePreparing = 0,
    kStageStopping = 1,
    kStageWritingFiles = 2,
    kStageIntegration = 3,
    kStageExplorer = 4,
    kStageShortcuts = 5,
    kStageRemovingData = 6,
    kStageFinalizing = 7,
    kStageDone = 8,
};

using SetupProgress = std::function<void(int percent, int stage)>;

constexpr UINT kMsgSetupProgress = WM_APP + 0x71;
constexpr UINT kMsgSetupDone = WM_APP + 0x72;
constexpr UINT_PTR kTimerBusyAnim = 0x5A1;
constexpr UINT_PTR kTimerAutoClose = 0x5A2;

void console_line(const std::wstring& text)
{
    setup_trace(L"setup", L"%ls", text.c_str());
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

std::wstring env_path(const wchar_t* name)
{
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    return (n > 0 && n < std::size(buf)) ? std::wstring(buf, n) : std::wstring();
}

std::wstring join(const std::wstring& a, const std::wstring& b)
{
    if (a.empty())
        return b;
    if (a.back() == L'\\')
        return a + b;
    return a + L"\\" + b;
}

std::wstring self_path()
{
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return std::wstring(buf, n);
}

std::wstring parent_dir(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

bool file_exists(const std::wstring& path)
{
    return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool dir_exists(const std::wstring& path)
{
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

unsigned long long file_size_of(const std::wstring& path)
{
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad))
        return 0;
    return (static_cast<unsigned long long>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
}

std::wstring known_folder(REFKNOWNFOLDERID id)
{
    PWSTR raw = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &raw)) && raw) {
        out = raw;
        CoTaskMemFree(raw);
    }
    return out;
}

std::wstring desktop_dir()
{
    std::wstring d = known_folder(FOLDERID_Desktop);
    if (d.empty()) {
        const std::wstring profile = env_path(L"USERPROFILE");
        if (!profile.empty())
            d = join(profile, L"Desktop");
    }
    return d;
}

std::wstring start_menu_programs_dir()
{
    std::wstring d = known_folder(FOLDERID_Programs);
    if (d.empty()) {
        const std::wstring appdata = env_path(L"APPDATA");
        if (!appdata.empty())
            d = join(appdata, L"Microsoft\\Windows\\Start Menu\\Programs");
    }
    return d;
}

std::wstring default_install_dir()
{
    const std::wstring local = env_path(L"LOCALAPPDATA");
    return join(join(local, L"Programs"), kAppName);
}

std::wstring pinned_taskbar_dir()
{
    const std::wstring appdata = env_path(L"APPDATA");
    if (appdata.empty())
        return std::wstring();
    return join(appdata, L"Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar");
}

std::wstring data_dir()
{
    const std::wstring local = env_path(L"LOCALAPPDATA");
    return local.empty() ? std::wstring() : join(local, kAppName);
}

std::wstring format_cmd_list_files(const std::vector<std::wstring>& files, const std::wstring& remove_dir)
{
    std::wstring cmd;
    for (const auto& f : files) {
        if (!cmd.empty())
            cmd += L" & ";
        cmd += L"del /f /q \"" + f + L"\" 2>nul";
    }
    if (!remove_dir.empty()) {
        if (!cmd.empty())
            cmd += L" & ";
        cmd += L"rmdir \"" + remove_dir + L"\" 2>nul";
    }
    return cmd;
}

bool set_runonce_value(const wchar_t* value_name, const std::wstring& command)
{
    HKEY key = nullptr;
    const LONG create = RegCreateKeyExW(HKEY_CURRENT_USER,
                                        L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                                        0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (create != ERROR_SUCCESS) {
        setup_trace(L"setup", L"RunOnce %ls RegCreateKeyEx failed err=%ld", value_name, create);
        return false;
    }
    const DWORD bytes = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
    const LONG rc = RegSetValueExW(key, value_name, 0, REG_SZ,
                                   reinterpret_cast<const BYTE*>(command.c_str()), bytes);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS) {
        setup_trace(L"setup", L"RunOnce %ls RegSetValueEx failed err=%ld", value_name, rc);
        return false;
    }
    return true;
}

std::wstring get_runonce_value(const wchar_t* value_name)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                      0, KEY_READ, &key) != ERROR_SUCCESS)
        return std::wstring();
    DWORD type = 0, bytes = 0;
    std::wstring out;
    if (RegQueryValueExW(key, value_name, nullptr, &type, nullptr, &bytes) == ERROR_SUCCESS &&
        type == REG_SZ && bytes >= sizeof(wchar_t) && bytes <= 32 * 1024) {
        out.resize(bytes / sizeof(wchar_t));
        if (RegQueryValueExW(key, value_name, nullptr, &type, reinterpret_cast<BYTE*>(out.data()),
                             &bytes) == ERROR_SUCCESS) {
            while (!out.empty() && out.back() == L'\0')
                out.pop_back();
        } else {
            out.clear();
        }
    }
    RegCloseKey(key);
    return out;
}

// Queue locked stale hook files for deletion at next sign-in (per-user HKCU RunOnce; no admin
// rights needed). New hook files use content-hashed names, so the queued paths stay stale.
void schedule_delete_files_runonce(const wchar_t* value_name, const std::vector<std::wstring>& files,
                                   const std::wstring& remove_dir = L"")
{
    if (files.empty() && remove_dir.empty())
        return;
    const std::wstring commands = format_cmd_list_files(files, remove_dir);
    if (commands.empty())
        return;
    const std::wstring existing = get_runonce_value(value_name);
    const std::wstring command = existing.empty() ? (L"cmd.exe /c " + commands)
                                                  : (existing + L" & " + commands);
    const bool ok = set_runonce_value(value_name, command);
    setup_trace(L"setup", L"RunOnce %ls queued=%d: %ls", value_name, ok ? 1 : 0, commands.c_str());
}

// Loaded DLLs/EXEs cannot be deleted, but same-volume rename/move is allowed. Move locked
// leftovers into a per-session temp quarantine folder so the install directory itself is
// removed immediately; RunOnce deletes the quarantine files at next sign-in.
std::wstring quarantine_dir()
{
    std::wstring temp = env_path(L"TEMP");
    if (temp.empty()) {
        wchar_t buf[MAX_PATH + 2]{};
        const DWORD n = GetTempPathW(MAX_PATH, buf);
        if (n > 0 && n <= MAX_PATH)
            temp.assign(buf, n);
        while (!temp.empty() && (temp.back() == L'\\' || temp.back() == L'/'))
            temp.pop_back();
    }
    if (temp.empty())
        return std::wstring();
    return join(temp, L"LightExplorer-stale-" + std::to_wstring(GetCurrentProcessId()));
}

bool delete_or_quarantine(const std::wstring& path, std::vector<std::wstring>& quarantined)
{
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
        return true;
    if (DeleteFileW(path.c_str()))
        return true;
    const std::wstring qdir = quarantine_dir();
    if (!qdir.empty()) {
        SHCreateDirectoryExW(nullptr, qdir.c_str(), nullptr);
        const std::wstring name = path.substr(path.find_last_of(L"\\/") + 1);
        const std::wstring dest = join(qdir, name);
        if (MoveFileExW(path.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            setup_trace(L"setup", L"quarantined locked file %ls -> %ls", path.c_str(), dest.c_str());
            quarantined.push_back(dest);
            return true;
        }
        setup_trace(L"setup", L"quarantine move failed %ls err=%lu", path.c_str(), GetLastError());
    }
    return false;
}

void schedule_quarantine_cleanup(const std::vector<std::wstring>& quarantined)
{
    if (quarantined.empty())
        return;
    schedule_delete_files_runonce(L"LightExplorerStaleCleanup", quarantined, quarantine_dir());
}

void close_app_windows(DWORD pid)
{
    struct Ctx {
        DWORD pid;
        int posted;
    } ctx{ pid, 0 };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        DWORD wpid = 0;
        GetWindowThreadProcessId(h, &wpid);
        if (wpid == c->pid && IsWindowVisible(h)) {
            PostMessageW(h, WM_CLOSE, 0, 0);
            ++c->posted;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    setup_trace(L"setup", L"close App pid=%lu windows=%d", pid, ctx.posted);
}

// Stop LightExplorer (and optionally the hook host) processes belonging to this install dir
// so upgrades/uninstall never fail on a locked exe. Prefer graceful WM_CLOSE / host quit (lets
// hooks unhook cleanly), then terminate only as a last resort. DEV builds and unrelated apps
// are never touched.
void stop_install_processes(const std::wstring& dir, bool include_hook_host)
{
    if (include_hook_host)
        hook_host_ctl::stop_hook_host_graceful(L"setup");
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return;
    std::vector<DWORD> pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    const std::wstring dir_prefix = dir.empty() ? std::wstring() : (dir + L"\\");
    if (Process32FirstW(snap, &pe)) {
        do {
            const bool is_app = _wcsicmp(pe.szExeFile, L"LightExplorer.exe") == 0;
            if (!is_app)
                continue;
            if (!dir_prefix.empty()) {
                HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                if (!p)
                    continue;
                wchar_t exe[32768]{};
                DWORD len = static_cast<DWORD>(std::size(exe));
                const bool ok = QueryFullProcessImageNameW(p, 0, exe, &len) != 0;
                CloseHandle(p);
                if (!ok || _wcsnicmp(exe, dir_prefix.c_str(), dir_prefix.size()) != 0)
                    continue;
            }
            pids.push_back(pe.th32ProcessID);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (pids.empty())
        return;
    for (DWORD pid : pids)
        close_app_windows(pid);
    // Give UI windows a short graceful-close window before forcing termination.
    const ULONGLONG t0 = GetTickCount64();
    for (DWORD pid : pids) {
        HANDLE p = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION,
                               FALSE, pid);
        if (!p)
            continue;
        if (WaitForSingleObject(p, 900) != WAIT_OBJECT_0) {
            DWORD code = STILL_ACTIVE;
            GetExitCodeProcess(p, &code);
            setup_trace(L"setup", L"App pid=%lu still running after graceful close: terminating", pid);
            TerminateProcess(p, 1);
            WaitForSingleObject(p, 1000);
        }
        CloseHandle(p);
    }
    setup_trace(L"setup", L"stop app processes count=%zu elapsed=%llums", pids.size(),
                GetTickCount64() - t0);
}

// Hook DLLs injected into other running processes stay mapped until those processes exit,
// so a per-user uninstaller cannot delete them immediately. Schedule a RunOnce cleanup that
// only removes leftovers when LightExplorer.exe is still absent at next logon (a reinstall
// before logon cancels the cleanup automatically).
void schedule_uninstall_leftover_cleanup(const std::wstring& dir, const std::wstring& installed_exe)
{
    if (dir.empty() || !dir_exists(dir))
        return;
    std::vector<std::wstring> files;
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(join(dir, L"LightExplorer*").c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                files.push_back(join(dir, fd.cFileName));
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    if (files.empty())
        return;
    const std::wstring commands = format_cmd_list_files(files, dir);
    const std::wstring cmd = L"cmd.exe /c if not exist \"" + installed_exe + L"\" (" + commands + L")";
    const bool queued = set_runonce_value(L"LightExplorerUninstallCleanup", cmd);
    setup_trace(L"setup", L"RunOnce LightExplorerUninstallCleanup queued=%d files=%zu cmd=%ls",
                queued ? 1 : 0, files.size(), cmd.c_str());
}

// Remove obsolete *unversioned* hook binaries from older builds during install.
void clean_legacy_hook_files(const std::wstring& dir)
{
    if (dir.empty())
        return;
    static const wchar_t* const kPatterns[] = { L"LightExplorerHook.dll", L"LightExplorerHookHost.exe",
                                                L"LightExplorerFileHook.dll",
                                                L"LightExplorerHook_v*.dll",
                                                L"LightExplorerFileHook_v*.dll" };
    std::vector<std::wstring> locked;
    std::vector<std::wstring> quarantined;
    for (const wchar_t* pattern : kPatterns) {
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW(join(dir, pattern).c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                const std::wstring path = join(dir, fd.cFileName);
                if (!delete_or_quarantine(path, quarantined))
                    locked.push_back(path);
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    schedule_delete_files_runonce(L"LightExplorerCleanupStaleHooks", locked);
    schedule_quarantine_cleanup(quarantined);
}

// Uninstall: remove every hook binary; locked legacy files are quarantined / queued.
void clean_all_hook_files(const std::wstring& dir, std::vector<std::wstring>& locked)
{
    if (dir.empty())
        return;
    static const wchar_t* const kPatterns[] = { L"LightExplorerHook*.dll", L"LightExplorerHook*.exe",
                                                L"LightExplorerFileHook*.dll" };
    std::vector<std::wstring> quarantined;
    for (const wchar_t* pattern : kPatterns) {
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW(join(dir, pattern).c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                const std::wstring path = join(dir, fd.cFileName);
                if (!delete_or_quarantine(path, quarantined))
                    locked.push_back(path);
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    schedule_quarantine_cleanup(quarantined);
}

// Keep only the newest hook binary in each family; remove older content-hashed leftovers
// (now unlocked after the explorer/host restart) or queue them for RunOnce if still mapped.
void clean_older_hook_files(const std::wstring& dir)
{
    if (dir.empty())
        return;
    static const wchar_t* const kPatterns[] = { L"LightExplorerHook*.dll",
                                                L"LightExplorerHookHost*.exe",
                                                L"LightExplorerFileHook*.dll" };
    std::vector<std::wstring> locked;
    std::vector<std::wstring> quarantined;
    for (const wchar_t* pattern : kPatterns) {
        struct Entry {
            std::wstring path;
            FILETIME mtime{};
        };
        std::vector<Entry> entries;
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW(join(dir, pattern).c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                continue;
            entries.push_back(Entry{ join(dir, fd.cFileName), fd.ftLastWriteTime });
        } while (FindNextFileW(find, &fd));
        FindClose(find);
        if (entries.size() <= 1)
            continue;
        size_t keep = 0;
        for (size_t i = 1; i < entries.size(); ++i) {
            if (CompareFileTime(&entries[i].mtime, &entries[keep].mtime) > 0)
                keep = i;
        }
        for (size_t i = 0; i < entries.size(); ++i) {
            if (i == keep)
                continue;
            if (delete_or_quarantine(entries[i].path, quarantined)) {
                setup_trace(L"setup", L"removed/quarantined stale hook file %ls", entries[i].path.c_str());
            } else {
                setup_trace(L"setup", L"locked stale hook file queued: %ls", entries[i].path.c_str());
                locked.push_back(entries[i].path);
            }
        }
    }
    schedule_delete_files_runonce(L"LightExplorerCleanupStaleHooks", locked);
    schedule_quarantine_cleanup(quarantined);
}

// Remove links left by older builds that used the unredirected %APPDATA%/%USERPROFILE% paths.
void delete_legacy_shortcuts()
{
    size_t spec_count = 0;
    const core::ExplorerShortcutSpec* specs = core::explorer_start_menu_shortcuts(spec_count);
    const std::wstring legacy_programs = join(env_path(L"APPDATA"), L"Microsoft\\Windows\\Start Menu\\Programs");
    if (!legacy_programs.empty()) {
        for (size_t i = 0; i < spec_count; ++i)
            DeleteFileW(join(legacy_programs, specs[i].file_name).c_str());
    }
    const std::wstring legacy_desktop = join(env_path(L"USERPROFILE"), L"Desktop");
    if (!legacy_desktop.empty())
        DeleteFileW(join(legacy_desktop, core::explorer_desktop_shortcut_name()).c_str());
}

bool reg_key_exists(HKEY root, const wchar_t* sub)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;
    RegCloseKey(key);
    return true;
}

bool reg_set_sz(HKEY root, const wchar_t* sub, const wchar_t* name, const wchar_t* value)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, sub, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const DWORD bytes = static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t));
    const LONG rc = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value), bytes);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

bool reg_set_dw(HKEY root, const wchar_t* sub, const wchar_t* name, DWORD value)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, sub, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const LONG rc = RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

bool reg_get_dw(HKEY root, const wchar_t* sub, const wchar_t* name, DWORD& out)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;
    DWORD type = 0;
    DWORD bytes = sizeof(out);
    const LONG rc = RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&out), &bytes);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS && type == REG_DWORD && bytes == sizeof(out);
}

std::wstring reg_get_sz(HKEY root, const wchar_t* sub, const wchar_t* name)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return std::wstring();
    DWORD type = 0;
    DWORD bytes = 0;
    std::wstring out;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) == ERROR_SUCCESS && type == REG_SZ &&
        bytes >= sizeof(wchar_t) && bytes <= 32 * 1024) {
        out.resize(bytes / sizeof(wchar_t));
        if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(out.data()), &bytes) == ERROR_SUCCESS) {
            while (!out.empty() && out.back() == L'\0')
                out.pop_back();
        } else {
            out.clear();
        }
    }
    RegCloseKey(key);
    return out;
}

bool reg_delete_value(HKEY root, const std::wstring& sub, const wchar_t* name)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, sub.c_str(), 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return true;
    const LONG rc = RegDeleteValueW(key, name);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
}

bool write_embedded_resource(int resource_id, const std::wstring& target_path, const std::wstring& fallback_source)
{
    HINSTANCE self = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(self, MAKEINTRESOURCEW(resource_id), RT_RCDATA);
    if (!res) {
        // Running as a standalone (non-embedded) build: copy the sibling build artifact.
        const std::wstring me = self_path();
        if (_wcsicmp(me.c_str(), fallback_source.c_str()) == 0)
            return true;
        const std::wstring source = fallback_source.empty() ? me : fallback_source;
        if (!CopyFileW(source.c_str(), target_path.c_str(), FALSE))
            return false;
        return true;
    }
    HGLOBAL loaded = LoadResource(self, res);
    const void* data = loaded ? LockResource(loaded) : nullptr;
    const DWORD size = SizeofResource(self, res);
    if (!data || size == 0)
        return false;
    HANDLE file = CreateFileW(target_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    const BYTE* bytes = static_cast<const BYTE*>(data);
    DWORD total = 0;
    bool ok = true;
    while (total < size) {
        DWORD written = 0;
        const DWORD chunk = (size - total) > 65536 ? 65536 : (size - total);
        if (!WriteFile(file, bytes + total, chunk, &written, nullptr) || written == 0) {
            ok = false;
            break;
        }
        total += written;
    }
    CloseHandle(file);
    if (!ok)
        DeleteFileW(target_path.c_str());
    return ok;
}

bool write_embedded_exe(const std::wstring& exe_path)
{
    return write_embedded_resource(501, exe_path, self_path());
}

// Extracts a hook binary embedded in setup.exe under a content-hashed filename so updates
// never collide with files still mapped by running apps/explorer. Returns -1 when the
// resource is absent (older/non-embedded setup build), 0 on write failure, 1 on success.
int write_embedded_hook(int resource_id, const wchar_t* base, const wchar_t* ext,
                        const std::wstring& dir)
{
    HINSTANCE self = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(self, MAKEINTRESOURCEW(resource_id), RT_RCDATA);
    if (!res)
        return -1;
    HGLOBAL loaded = LoadResource(self, res);
    const unsigned char* data = loaded ? static_cast<const unsigned char*>(LockResource(loaded)) : nullptr;
    const DWORD size = SizeofResource(self, res);
    if (!data || size == 0)
        return 0;
    uint32_t hash = 2166136261u;
    for (DWORD i = 0; i < size; ++i) {
        hash ^= data[i];
        hash *= 16777619u;
    }
    wchar_t hex[16]{};
    swprintf(hex, 16, L"%08x", hash);
    const std::wstring name = std::wstring(base) + L"-" + hex + ext;
    const std::wstring target = join(dir, name);
    if (file_exists(target))
        return 1;
    HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return 0;
    DWORD total = 0;
    bool ok = true;
    while (total < size) {
        DWORD written = 0;
        const DWORD chunk = (size - total) > 65536 ? 65536 : (size - total);
        if (!WriteFile(file, data + total, chunk, &written, nullptr) || written == 0) {
            ok = false;
            break;
        }
        total += written;
    }
    CloseHandle(file);
    if (!ok)
        DeleteFileW(target.c_str());
    return ok ? 1 : 0;
}

bool create_shortcut(const std::wstring& lnk_path, const std::wstring& target, const wchar_t* args = L"",
                     const wchar_t* description = L"LightExplorer", bool with_aumid = true,
                     const wchar_t* aumid = L"Light.LightExplorer")
{
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                reinterpret_cast<void**>(&link))) ||
        !link)
        return false;
    link->SetPath(target.c_str());
    if (args && *args)
        link->SetArguments(args);
    const std::wstring workdir = parent_dir(target);
    if (!workdir.empty())
        link->SetWorkingDirectory(workdir.c_str());
    link->SetDescription(description ? description : L"LightExplorer");
    link->SetShowCmd(SW_SHOWNORMAL);
    // Explicit AUMID mode (no legacy pin cached without one): match the process AppUserModelID
    // so the pinned/taskbar shortcut groups with the running window. Implicit mode writes no
    // AUMID so shortcut and process identities both follow the stable target exe path and a
    // legacy pin cached without an AUMID keeps grouping after updates.
    if (with_aumid) {
        static const IID kPropertyStoreIid = {
            0x886d8eeb, 0x8cf2, 0x4446, { 0x8d, 0x02, 0xcd, 0xba, 0x1d, 0xbd, 0xcf, 0x99 } };
        static const PROPERTYKEY kAppUserModelIdKey = {
            { 0x9F4C2855, 0x9F79, 0x4B23, { 0xA4, 0x8E, 0xE2, 0xE1, 0xD0, 0x4C, 0xA3, 0xB1 } }, 5 };
        IPropertyStore* store = nullptr;
        if (SUCCEEDED(link->QueryInterface(kPropertyStoreIid, reinterpret_cast<void**>(&store))) &&
            store) {
            PROPVARIANT pv{};
            pv.vt = VT_LPWSTR;
            pv.pwszVal = const_cast<wchar_t*>(aumid && *aumid ? aumid : L"Light.LightExplorer");
            if (SUCCEEDED(store->SetValue(kAppUserModelIdKey, pv)))
                store->Commit();
            store->Release();
        }
    }
    IPersistFile* file = nullptr;
    HRESULT hr = link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file));
    if (SUCCEEDED(hr) && file)
        hr = file->Save(lnk_path.c_str(), TRUE);
    if (file)
        file->Release();
    link->Release();
    return SUCCEEDED(hr);
}

bool launch_installed_app(const std::wstring& exe)
{
    if (!file_exists(exe))
        return false;
    const std::wstring workdir = parent_dir(exe);
    std::wstring cmd = L"\"" + exe + L"\"";
    std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED,
                        nullptr, workdir.empty() ? nullptr : workdir.c_str(), &si, &pi))
        return false;
    AllowSetForegroundWindow(pi.dwProcessId);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    setup_trace(L"setup", L"launched app pid=%lu path=%ls", pi.dwProcessId, exe.c_str());
    return true;
}

Options parse_args()
{
    Options o;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg = argv[i];
            if (arg == L"--uninstall") o.uninstall = true;
            else if (arg == L"--silent" || arg == L"--yes" || arg == L"--unattended") o.silent = true;
            else if (arg == L"--no-shortcuts") o.no_shortcuts = true;
            else if (arg == L"--no-desktop") o.opt_desktop = 0;
            else if (arg == L"--desktop") o.opt_desktop = 1;
            else if (arg == L"--no-startmenu") o.opt_startmenu = 0;
            else if (arg == L"--startmenu") o.opt_startmenu = 1;
            else if (arg == L"--no-launch") o.opt_launch = 0;
            else if (arg == L"--launch") o.opt_launch = 1;
            else if (arg == L"--no-default-manager" || arg == L"--explorer-off") o.opt_default_manager = 0;
            else if (arg == L"--default-manager" || arg == L"--explorer-on") o.opt_default_manager = 1;
            else if (arg == L"--no-taskbar") o.opt_taskbar = 0;
            else if (arg == L"--taskbar") o.opt_taskbar = 1;
            else if (arg == L"--no-folder-verb") o.opt_folder_verb = 0;
            else if (arg == L"--folder-verb") o.opt_folder_verb = 1;
            else if (arg == L"--no-shell") {
                o.legacy_no_shell = true;
                o.opt_default_manager = 0;
                o.opt_taskbar = 0;
            }
            else if (arg == L"--relaunch") o.relaunch = true;
            else if (arg == L"--wait-pid" && i + 1 < argc) o.wait_pid = wcstoul(argv[++i], nullptr, 10);
            else if (arg == L"--dir" && i + 1 < argc) o.dir = argv[++i];
        }
        LocalFree(argv);
    }
    return o;
}

bool run_installed_explorer_flag(const std::wstring& exe, const wchar_t* flag,
                                 const wchar_t* extra = nullptr)
{
    if (!file_exists(exe))
        return false;
    std::wstring cmd = L"\"" + exe + L"\" " + flag + L" --silent";
    if (extra && *extra)
        cmd += std::wstring(L" ") + extra;
    std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    const DWORD waited = WaitForSingleObject(pi.hProcess, 15000);
    DWORD code = 1;
    if (waited == WAIT_OBJECT_0)
        GetExitCodeProcess(pi.hProcess, &code);
    else
        TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return waited == WAIT_OBJECT_0 && code == 0;
}

DetectedState detect_state(const std::wstring& dir)
{
    DetectedState d;
    d.installed_before = file_exists(join(dir, L"LightExplorer.exe")) ||
                         !reg_get_sz(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation").empty();
    // Preserve the unified context-entry toggle across installs: prefer the mirrored setting,
    // then fall back to the presence of any verb key (current or legacy layouts).
    DWORD mirror = 0;
    const bool have_mirror =
        reg_get_dw(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"ShowInExplorerEntry", mirror);
    const bool any_verbs =
        reg_key_exists(HKEY_CURRENT_USER, kVerbDir) ||
        reg_key_exists(HKEY_CURRENT_USER, kVerbBg) ||
        reg_key_exists(HKEY_CURRENT_USER, kVerbDrive) ||
        reg_key_exists(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell\\LightExplorerOpenInWindows") ||
        reg_key_exists(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell\\LightExplorerViewIn") ||
        reg_key_exists(HKEY_CURRENT_USER, L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\shell\\LightExplorer");
    d.context_entry_enabled = have_mirror ? (mirror != 0) : any_verbs;
    d.folder_verb_registered = d.context_entry_enabled;
    DWORD hooks = 0;
    d.default_manager_active =
        reg_get_dw(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"HooksEnabled", hooks) && hooks == 1;
    d.hook_host_registered =
        !reg_get_sz(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                    L"LightExplorerHookHost").empty();
    return d;
}

InstallChoices resolve_choices(const Options& o, const DetectedState& d)
{
    InstallChoices c;
    c.desktop = o.opt_desktop >= 0 ? o.opt_desktop == 1 : (!o.no_shortcuts);
    c.startmenu = o.opt_startmenu >= 0 ? o.opt_startmenu == 1 : (!o.no_shortcuts);
    c.launch = o.opt_launch >= 0 ? o.opt_launch == 1 : true;
    // Default file manager and taskbar pin live in the app (More menu); the installer only
    // touches them when explicit legacy CLI flags ask for it.
    c.apply_default_manager = o.opt_default_manager >= 0;
    c.default_manager = o.opt_default_manager == 1;
    c.folder_verb = o.opt_folder_verb >= 0 ? o.opt_folder_verb == 1
                                           : (d.installed_before ? d.context_entry_enabled : true);
    c.apply_taskbar = o.opt_taskbar >= 0;
    c.taskbar = o.opt_taskbar == 1;
    return c;
}

// Taskbar Explorer pin takeover/restore lives in platform/taskbar_pin.cpp (shared with the app's
// Options toggle): Windows 11 blocks new programmatic pins, so clean profiles rewrite the
// existing File Explorer.lnk pin in place with a backup and the app groups under that pin's
// AppUserModelID (Microsoft.Windows.Explorer).

// Fallback restore of Windows' original folder/drive handlers if the installed exe cannot be
// run (missing or locked). Mirrors the backup layout written by Win32Platform.
void restore_integration_backup_fallback()
{
    if (!reg_key_exists(HKEY_CURRENT_USER, kIntegrationBackupKey))
        return;
    struct Target {
        const wchar_t* name;
        const wchar_t* key;
        const wchar_t* value;
    };
    static const Target kTargets[] = {
        { L"dir_shell", L"Software\\Classes\\Directory\\shell", nullptr },
        { L"dir_open_cmd", L"Software\\Classes\\Directory\\shell\\open\\command", nullptr },
        { L"dir_open_de", L"Software\\Classes\\Directory\\shell\\open\\command", L"DelegateExecute" },
        { L"drive_shell", L"Software\\Classes\\Drive\\shell", nullptr },
        { L"drive_open_cmd", L"Software\\Classes\\Drive\\shell\\open\\command", nullptr },
        { L"drive_open_de", L"Software\\Classes\\Drive\\shell\\open\\command", L"DelegateExecute" },
        { L"wine_cmd", L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\\shell\\opennewwindow\\command", nullptr },
        { L"wine_de", L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\\shell\\opennewwindow\\command", L"DelegateExecute" },
        { L"thispc_shell", L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\shell", nullptr },
        { L"thispc_open_cmd", L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\shell\\open\\command", nullptr },
        { L"thispc_open_de", L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\shell\\open\\command", L"DelegateExecute" },
        { L"user_shell", L"Software\\Classes\\CLSID\\{59031a47-3f72-44a7-89c5-5595fe6b30ee}\\shell", nullptr },
        { L"user_open_cmd", L"Software\\Classes\\CLSID\\{59031a47-3f72-44a7-89c5-5595fe6b30ee}\\shell\\open\\command", nullptr },
        { L"user_open_de", L"Software\\Classes\\CLSID\\{59031a47-3f72-44a7-89c5-5595fe6b30ee}\\shell\\open\\command", L"DelegateExecute" },
        { L"app_paths_exe", L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\explorer.exe", nullptr },
        { L"app_paths_dir", L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\explorer.exe", L"Path" },
    };
    for (const auto& t : kTargets) {
        const std::wstring enc = reg_get_sz(HKEY_CURRENT_USER, kIntegrationBackupKey, t.name);
        if (enc.rfind(L"P:", 0) == 0)
            reg_set_sz(HKEY_CURRENT_USER, t.key, t.value, enc.substr(2).c_str());
        else if (enc.rfind(L"A:", 0) == 0)
            reg_delete_value(HKEY_CURRENT_USER, t.key, t.value);
    }
    auto absent = [&](const wchar_t* name) {
        return reg_get_sz(HKEY_CURRENT_USER, kIntegrationBackupKey, name).rfind(L"A:", 0) == 0;
    };
    auto drop_empty_verb = [&](const wchar_t* key, const wchar_t* cmd_name, const wchar_t* de_name) {
        if (absent(cmd_name) && absent(de_name) && reg_key_exists(HKEY_CURRENT_USER, key))
            RegDeleteTreeW(HKEY_CURRENT_USER, key);
    };
    drop_empty_verb(L"Software\\Classes\\Directory\\shell\\open", L"dir_open_cmd", L"dir_open_de");
    drop_empty_verb(L"Software\\Classes\\Drive\\shell\\open", L"drive_open_cmd", L"drive_open_de");
    drop_empty_verb(L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\\shell\\opennewwindow",
                    L"wine_cmd", L"wine_de");
    drop_empty_verb(L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\shell\\open",
                    L"thispc_open_cmd", L"thispc_open_de");
    drop_empty_verb(L"Software\\Classes\\CLSID\\{59031a47-3f72-44a7-89c5-5595fe6b30ee}\\shell\\open",
                    L"user_open_cmd", L"user_open_de");
    if (absent(L"app_paths_exe") && absent(L"app_paths_dir") &&
        reg_key_exists(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\explorer.exe"))
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\explorer.exe");
}

void clean_stale_integration_keys()
{
    // Restore any saved Windows handlers first (if the installed exe could not run
    // --explorer-off), then remove only our own overrides so no folder verb is left pointing
    // at a deleted exe.
    restore_integration_backup_fallback();
    static const wchar_t* const kVerbs[] = {
        L"Software\\Classes\\Directory\\shell\\open",
        L"Software\\Classes\\Directory\\shell\\explore",
        L"Software\\Classes\\Directory\\shell\\opennewwindow",
        L"Software\\Classes\\Drive\\shell\\open",
        L"Software\\Classes\\Drive\\shell\\explore",
        L"Software\\Classes\\Drive\\shell\\opennewwindow",
        L"Software\\Classes\\Folder\\shell\\open",
        L"Software\\Classes\\Folder\\shell\\explore",
        L"Software\\Classes\\Folder\\shell\\opennewwindow",
        L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\\shell\\opennewwindow",
        L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\shell\\open",
        L"Software\\Classes\\CLSID\\{59031a47-3f72-44a7-89c5-5595fe6b30ee}\\shell\\open",
        L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\shell\\LightExplorer",
    };
    for (const wchar_t* verb : kVerbs) {
        const std::wstring cmd = reg_get_sz(HKEY_CURRENT_USER, (std::wstring(verb) + L"\\command").c_str(), nullptr);
        if (!cmd.empty() && cmd.find(L"LightExplorer") != std::wstring::npos)
            RegDeleteTreeW(HKEY_CURRENT_USER, verb);
    }
    const std::wstring app_paths = reg_get_sz(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\explorer.exe", nullptr);
    if (!app_paths.empty() && app_paths.find(L"LightExplorer") != std::wstring::npos)
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\explorer.exe");
    const wchar_t* const ours[] = {
        L"Software\\Classes\\Directory\\shell\\OpenInExplorer",
        L"Software\\Classes\\Drive\\shell\\OpenInExplorer",
        L"Software\\Classes\\Folder\\shell\\OpenInExplorer",
        L"Software\\Classes\\Directory\\shell\\LightExplorer.Open",
        L"Software\\Classes\\Drive\\shell\\LightExplorer.Open",
        L"Software\\Classes\\LightExplorer.Open",
        L"Software\\LightExplorer\\IntegrationBackup",
    };
    for (const wchar_t* key : ours)
        RegDeleteTreeW(HKEY_CURRENT_USER, key);
    // If the selected default verb was ours and no backup restored the original, drop the value
    // so Windows' own HKLM default applies again.
    if (reg_get_sz(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell", nullptr) == kDefaultClass)
        reg_delete_value(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell", nullptr);
    if (reg_get_sz(HKEY_CURRENT_USER, L"Software\\Classes\\Drive\\shell", nullptr) == kDefaultClass)
        reg_delete_value(HKEY_CURRENT_USER, L"Software\\Classes\\Drive\\shell", nullptr);
    static const wchar_t* const kLegacyRoots[] = {
        L"Software\\Classes\\Directory\\shell",
        L"Software\\Classes\\Directory\\Background\\shell",
        L"Software\\Classes\\Drive\\shell",
        L"Software\\Classes\\Folder\\shell",
        L"Software\\Classes\\Folder\\Background\\shell",
        L"Software\\Classes\\*\\shell",
        L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\shell",
        L"Software\\Classes\\CLSID\\{645FF040-5081-101B-9F08-00AA002F954E}\\shell",
    };
    static const wchar_t* const kLegacyNames[] = {
        L"LightExplorerOpenInWindows", L"LightExplorerViewIn",
        L"ShowInLightExplorer", L"ShowInWindowsExplorer",
        L"ViewInLightExplorer", L"ViewInWindowsExplorer",
    };
    for (const wchar_t* root : kLegacyRoots) {
        for (const wchar_t* name : kLegacyNames) {
            const std::wstring key = std::wstring(root) + L"\\" + name;
            RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
        }
    }
}

std::wstring resolve_uninstall_dir(const Options& o)
{
    if (!o.dir.empty())
        return o.dir;
    std::wstring dir = reg_get_sz(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation");
    if (dir.empty())
        dir = default_install_dir();
    return dir;
}

int do_install_core(const Options& o_in, const InstallChoices& c, std::wstring& status, bool& error,
                    const SetupProgress& progress = {})
{
    auto report = [&](int percent, int stage) {
        if (progress)
            progress(percent, stage);
    };
    const ULONGLONG core_t0 = GetTickCount64();
    error = false;
    report(3, kStagePreparing);
    Options o = o_in;
    if (o.dir.empty())
        o.dir = default_install_dir();
    setup_trace(L"setup",
                L"install begin dir=%ls desktop=%d startmenu=%d launch=%d default_apply=%d default=%d "
                L"folder_verb=%d taskbar_apply=%d taskbar=%d silent=%d wait_pid=%lu",
                o.dir.c_str(), c.desktop ? 1 : 0, c.startmenu ? 1 : 0, c.launch ? 1 : 0,
                c.apply_default_manager ? 1 : 0, c.default_manager ? 1 : 0, c.folder_verb ? 1 : 0,
                c.apply_taskbar ? 1 : 0, c.taskbar ? 1 : 0, o.silent ? 1 : 0, o.wait_pid);
    auto fail = [&](const wchar_t* code, const std::wstring& message, int rc) {
        status = message;
        error = true;
        console_line(std::wstring(L"SETUP_FAIL ") + code);
        setup_trace(L"setup", L"install FAIL code=%ls rc=%d msg=%ls elapsed=%llums", code, rc,
                    message.c_str(), GetTickCount64() - core_t0);
        return rc;
    };
    if (o.wait_pid != 0) {
        // Update flow: wait for the running instance to exit and release the exe lock.
        HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, o.wait_pid);
        if (proc) {
            const ULONGLONG w0 = GetTickCount64();
            WaitForSingleObject(proc, 20000);
            setup_trace(L"setup", L"wait_pid=%lu done elapsed=%llums", o.wait_pid,
                        GetTickCount64() - w0);
            CloseHandle(proc);
        }
    }
    // Reinstall/update over a running LightExplorer: close only our installed app so the
    // embedded exe can be replaced (never touches DEV or unrelated processes).
    report(8, kStageStopping);
    stop_install_processes(o.dir, false);
    report(15, kStageWritingFiles);
    if (SHCreateDirectoryExW(nullptr, o.dir.c_str(), nullptr) != ERROR_SUCCESS && !dir_exists(o.dir))
        return fail(L"create_dir", L"Could not create the installation folder:\n" + o.dir, 2);

    const std::wstring exe = join(o.dir, L"LightExplorer.exe");
    const ULONGLONG write_t0 = GetTickCount64();
    bool written = write_embedded_exe(exe);
    if (!written && o.wait_pid != 0) {
        for (int attempt = 0; attempt < 25 && !written; ++attempt) {
            Sleep(200);
            written = write_embedded_exe(exe);
        }
    }
    if (!written)
        return fail(L"write_exe",
                    L"Could not write LightExplorer.exe. Close any running LightExplorer and try again.", 3);
    setup_trace(L"setup", L"wrote app bytes=%llu elapsed=%llums", file_size_of(exe),
                GetTickCount64() - write_t0);
    clean_legacy_hook_files(o.dir);
    // Extract the embedded hook binaries (standalone setup works on a fresh PC where no
    // sibling hook files exist) under content-hashed names; fall back to sibling copies for
    // builds that do not embed them.
    report(24, kStageWritingFiles);
    {
        bool embedded_ok = true;
        const ULONGLONG h0 = GetTickCount64();
        const int r_fdlg = write_embedded_hook(502, L"LightExplorerFileHook", L".dll", o.dir);
        const int r_hook = write_embedded_hook(503, L"LightExplorerHook", L".dll", o.dir);
        const int r_host = write_embedded_hook(504, L"LightExplorerHookHost", L".exe", o.dir);
        setup_trace(L"setup", L"hook write results file=%d hook=%d host=%d elapsed=%llums", r_fdlg,
                    r_hook, r_host, GetTickCount64() - h0);
        if (r_fdlg == 0 || r_hook == 0 || r_host == 0)
            return fail(L"write_hook_dll", L"Could not write the LightExplorer hook files.", 3);
        if (r_fdlg < 0 || r_hook < 0 || r_host < 0) {
            embedded_ok = false;  // fall through to sibling copies
        }
        if (!embedded_ok) {
            wchar_t self_buf[32768]{};
            GetModuleFileNameW(nullptr, self_buf, static_cast<DWORD>(std::size(self_buf)));
            const std::wstring self_str(self_buf);
            const size_t sl = self_str.find_last_of(L"\\/");
            const std::wstring self_dir = sl == std::wstring::npos ? std::wstring() : self_str.substr(0, sl);
            bool found_versioned = false;
            static const wchar_t* const kHookPatterns[] = { L"LightExplorerFileHook-*.dll",
                                                            L"LightExplorerHook-*.dll",
                                                            L"LightExplorerHookHost-*.exe" };
            for (const wchar_t* pattern : kHookPatterns) {
                WIN32_FIND_DATAW fd{};
                HANDLE find = FindFirstFileW(join(self_dir, pattern).c_str(), &fd);
                if (find == INVALID_HANDLE_VALUE)
                    continue;
                found_versioned = true;
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                        continue;
                    const std::wstring src = join(self_dir, fd.cFileName);
                    const std::wstring dst = join(o.dir, fd.cFileName);
                    if (file_exists(dst))
                        continue;
                    if (!CopyFileW(src.c_str(), dst.c_str(), FALSE))
                        return fail(L"write_hook_dll",
                                    std::wstring(L"Could not write ") + fd.cFileName + L".", 3);
                } while (FindNextFileW(find, &fd));
                FindClose(find);
            }
            if (!found_versioned) {
                for (const wchar_t* dll : { L"LightExplorerFileHook.dll", L"LightExplorerHook.dll", L"LightExplorerHookHost.exe" }) {
                    const std::wstring src = self_dir.empty() ? std::wstring(dll) : join(self_dir, dll);
                    const std::wstring dst = join(o.dir, dll);
                    if (!file_exists(src))
                        continue;
                    DeleteFileW(dst.c_str());
                    if (!CopyFileW(src.c_str(), dst.c_str(), FALSE))
                        return fail(L"write_hook_dll",
                                    std::wstring(L"Could not write ") + dll + L". Close LightExplorer and try again.", 3);
                }
            }
        }
    }

    std::wstring warnings;
    auto add_warning = [&](const std::wstring& text) {
        if (!warnings.empty())
            warnings += L"\n";
        warnings += text;
    };

    report(32, kStageIntegration);
    bool default_manager_ok = false;
    if (file_exists(exe)) {
        auto run_flags = [&](const wchar_t* flag, const std::wstring& args) {
            const ULONGLONG f0 = GetTickCount64();
            setup_trace(L"setup", L"running installed flag=%ls args=%ls", flag, args.c_str());
            const bool ok = run_installed_explorer_flag(exe, flag, args.c_str());
            setup_trace(L"setup", L"installed flag=%ls result=%d elapsed=%llums", flag,
                        ok ? 1 : 0, GetTickCount64() - f0);
            return ok;
        };
        if (c.apply_default_manager) {
            // Taskbar handling is separate (only touched by explicit --taskbar/--no-taskbar), so
            // the explorer flags always skip it. Preserve a disabled folder verb across upgrades.
            if (c.default_manager) {
                std::wstring extra = L"--no-taskbar-pin";
                if (!c.folder_verb)
                    extra += L" --no-folder-verb";
                default_manager_ok = run_flags(L"--explorer-on", extra);
                if (!default_manager_ok) {
                    add_warning(L"Could not set LightExplorer as the default file manager; Windows Explorer remains the default.");
                    console_line(L"SETUP_WARN explorer_on");
                }
            } else {
                const bool ok = run_flags(L"--explorer-off", L"--no-taskbar-pin");
                if (!ok) {
                    add_warning(L"Could not reset a previous LightExplorer default file manager setting.");
                    console_line(L"SETUP_WARN explorer_off");
                }
            }
        } else {
            const DetectedState detected = detect_state(o.dir);
            if (detected.installed_before &&
                (detected.default_manager_active || detected.hook_host_registered ||
                 detected.context_entry_enabled)) {
                // Update/upgrade: refresh integration with the new exe/hook files (canonical verb
                // labels, host path, hook host restart, one Explorer reload only if hook binaries
                // changed). Preserves the user's default-manager choice.
                std::wstring extra = L"--no-taskbar-pin";
                if (!c.folder_verb)
                    extra += L" --no-folder-verb";
                if (detected.default_manager_active) {
                    default_manager_ok = run_flags(L"--explorer-on", extra);
                    if (!default_manager_ok) {
                        add_warning(L"Could not refresh the LightExplorer Explorer integration.");
                        console_line(L"SETUP_WARN explorer_refresh");
                    }
                } else {
                    if (c.folder_verb)
                        extra += L" --folder-verb";
                    const bool ok = run_flags(L"--explorer-off", extra);
                    if (!ok) {
                        add_warning(L"Could not refresh the LightExplorer Explorer context entry.");
                        console_line(L"SETUP_WARN context_refresh");
                    }
                }
            }
        }
    }
    report(68, kStageShortcuts);
    setup_trace(L"setup", L"integration stage done default_manager_ok=%d elapsed=%llums",
                default_manager_ok ? 1 : 0, GetTickCount64() - core_t0);

    bool shortcuts_changed = false;
    const bool explicit_aumid = platform::use_explicit_taskbar_aumid();
    delete_legacy_shortcuts();
    if (c.desktop) {
        const std::wstring desktop = desktop_dir();
        if (desktop.empty() ||
            !create_shortcut(join(desktop, core::explorer_desktop_shortcut_name()), exe, L"", L"LightExplorer",
                             explicit_aumid)) {
            add_warning(L"Could not create the Desktop shortcut.");
            console_line(L"SETUP_WARN desktop_shortcut");
        } else {
            shortcuts_changed = true;
        }
    } else {
        const std::wstring desktop = desktop_dir();
        if (!desktop.empty()) {
            DeleteFileW(join(desktop, core::explorer_desktop_shortcut_name()).c_str());
            shortcuts_changed = true;
        }
    }
    if (c.startmenu) {
        const std::wstring programs = start_menu_programs_dir();
        if (programs.empty()) {
            add_warning(L"Could not locate the Start Menu folder.");
            console_line(L"SETUP_WARN startmenu_dir");
        } else {
            SHCreateDirectoryExW(nullptr, programs.c_str(), nullptr);
            size_t spec_count = 0;
            const core::ExplorerShortcutSpec* specs = core::explorer_start_menu_shortcuts(spec_count);
            bool all_ok = true;
            for (size_t i = 0; i < spec_count; ++i) {
                // Shared specs already carry --new-window on the primary shortcut, so taskbar
                // pinning from Start Menu / middle-click always opens a new window.
                if (!create_shortcut(join(programs, specs[i].file_name), exe, specs[i].args,
                                     specs[i].description, explicit_aumid))
                    all_ok = false;
            }
            if (!all_ok) {
                add_warning(L"Could not create all Start Menu shortcuts.");
                console_line(L"SETUP_WARN startmenu_shortcut");
            }
            shortcuts_changed = true;
        }
    } else {
        const std::wstring programs = start_menu_programs_dir();
        if (!programs.empty()) {
            size_t spec_count = 0;
            const core::ExplorerShortcutSpec* specs = core::explorer_start_menu_shortcuts(spec_count);
            for (size_t i = 0; i < spec_count; ++i)
                DeleteFileW(join(programs, specs[i].file_name).c_str());
            shortcuts_changed = true;
        }
    }
    if (shortcuts_changed)
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSH, nullptr, nullptr);

    // Refresh an existing pinned taskbar shortcut in place (no unpin/re-pin): keep its target
    // current, carry --new-window (Windows middle-click on the taskbar button launches this
    // shortcut in a fresh process, which must always open a new window), and either add the
    // AppUserModelID or strip a stale one, matching the same cached Taskband identity decision
    // the app uses at startup (legacy pin = implicit mode).
    {
        const std::wstring pinned = join(pinned_taskbar_dir(), L"LightExplorer.lnk");
        if (file_exists(pinned))
            create_shortcut(pinned, exe, L"--new-window", L"LightExplorer", explicit_aumid);
    }

    bool taskbar_done = false;
    std::wstring taskbar_message;
    if (c.apply_taskbar) {
        if (c.taskbar) {
            std::wstring shortcut_hint;
            const std::wstring programs = start_menu_programs_dir();
            if (!programs.empty()) {
                const std::wstring lnk = join(programs, L"LightExplorer.lnk");
                if (file_exists(lnk))
                    shortcut_hint = lnk;
            }
            if (shortcut_hint.empty()) {
                const std::wstring desktop = desktop_dir();
                if (!desktop.empty()) {
                    const std::wstring lnk = join(desktop, core::explorer_desktop_shortcut_name());
                    if (file_exists(lnk))
                        shortcut_hint = lnk;
                }
            }
            const platform::TaskbarPinResult pin =
                platform::apply_explorer_taskbar_pin(exe, shortcut_hint);
            taskbar_done = pin.ok;
            taskbar_message = pin.message;
            if (!taskbar_done) {
                add_warning(pin.message.empty()
                                ? L"Could not replace the Explorer taskbar shortcut automatically. "
                                  L"Right-click LightExplorer in Start and choose Pin to taskbar, then "
                                  L"unpin File Explorer manually."
                                : pin.message);
                console_line(L"SETUP_WARN taskbar_replace");
            }
        } else {
            platform::restore_explorer_taskbar_pin(exe, false);
            taskbar_done = true;
            taskbar_message = L"Windows Explorer taskbar shortcut restored";
        }
    }

    // Post-install migration: import the user's Windows Explorer Quick access pinned folders
    // into LightExplorer (per-user, merge without duplicates or overwriting existing pins).
    report(86, kStageFinalizing);
    const ULONGLONG pin_t0 = GetTickCount64();
    bool pins_imported = false;
    if (file_exists(exe)) {
        pins_imported = run_installed_explorer_flag(exe, L"--import-explorer-pins");
        if (!pins_imported)
            console_line(L"SETUP_WARN import_pins");
    }
    setup_trace(L"setup", L"pin import result=%d elapsed=%llums", pins_imported ? 1 : 0,
                GetTickCount64() - pin_t0);

    // Add/Remove Programs entry.
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey);
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"DisplayName", L"LightExplorer");
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion", LIGHTEXPLORER_VERSION_WIDE);
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"Publisher", kPublisher);
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation", o.dir.c_str());
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"DisplayIcon", (L"\"" + exe + L"\",0").c_str());
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"UninstallString", (L"\"" + self_path() + L"\" --uninstall").c_str());
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"QuietUninstallString",
               (L"\"" + self_path() + L"\" --uninstall --silent").c_str());
    reg_set_dw(HKEY_CURRENT_USER, kUninstallKey, L"NoModify", 1);
    reg_set_dw(HKEY_CURRENT_USER, kUninstallKey, L"NoRepair", 1);
    reg_set_dw(HKEY_CURRENT_USER, kUninstallKey, L"EstimatedSize", 4096);

    report(94, kStageFinalizing);
    clean_older_hook_files(o.dir);
    // A fresh install cancels any pending uninstall leftover cleanup from a previous removal.
    reg_delete_value(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                     L"LightExplorerUninstallCleanup");
    console_line(L"SETUP_OK installed=" + exe);
    setup_trace(L"setup", L"install done total=%llums warnings=%ls", GetTickCount64() - core_t0,
                warnings.c_str());
    report(100, kStageDone);

    std::wstring summary = std::wstring(L"LightExplorer ") + LIGHTEXPLORER_VERSION_WIDE + L" installed to " + o.dir + L".";
    summary += L"\nDefault file manager: ";
    if (!c.apply_default_manager)
        summary += L"unchanged (managed in LightExplorer)";
    else
        summary += c.default_manager ? (default_manager_ok ? L"LightExplorer"
                                                           : L"unchanged (Windows Explorer remains)")
                                     : L"Windows Explorer";
    summary += L"\nTaskbar shortcut: ";
    if (!c.apply_taskbar)
        summary += L"unchanged (managed in LightExplorer)";
    else
        summary += c.taskbar ? (taskbar_done ? (taskbar_message.empty()
                                                    ? L"Explorer taskbar icon opens LightExplorer"
                                                    : taskbar_message)
                                              : L"manual step needed (see note)")
                             : taskbar_message;
    std::wstring sc;
    if (c.desktop)
        sc += L"Desktop";
    if (c.startmenu) {
        if (!sc.empty())
            sc += L", ";
        sc += L"Start Menu (app, ON/OFF)";
    }
    if (sc.empty())
        sc = L"none";
    summary += L"\nShortcuts: " + sc;
    if (pins_imported)
        summary += L"\nQuick access: pinned folders merged from Explorer";
    if (!warnings.empty())
        summary += L"\n" + warnings;
    status = summary;
    error = false;
    return 0;
}

void delete_tree_recursive(const std::wstring& dir, int& removed_files, int& removed_dirs,
                           std::vector<std::wstring>& failed)
{
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(join(dir, L"*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE)
        return;
    std::vector<std::wstring> files;
    std::vector<std::wstring> subdirs;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;
        const std::wstring path = join(dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            subdirs.push_back(path);
        else
            files.push_back(path);
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    for (const auto& f : files) {
        SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(f.c_str())) {
            ++removed_files;
        } else {
            failed.push_back(f);
        }
    }
    for (const auto& d : subdirs) {
        delete_tree_recursive(d, removed_files, removed_dirs, failed);
        if (RemoveDirectoryW(d.c_str())) {
            ++removed_dirs;
        } else if (dir_exists(d)) {
            failed.push_back(d);
        }
    }
}

bool delete_tree_retry(const std::wstring& dir, const wchar_t* what)
{
    if (dir.empty() || !dir_exists(dir))
        return true;
    for (int attempt = 0; attempt < 4; ++attempt) {
        int removed_files = 0, removed_dirs = 0;
        std::vector<std::wstring> failed;
        delete_tree_recursive(dir, removed_files, removed_dirs, failed);
        if (RemoveDirectoryW(dir.c_str()))
            ++removed_dirs;
        else if (dir_exists(dir))
            failed.push_back(dir);
        setup_trace(L"setup", L"delete %ls attempt=%d files=%d dirs=%d failed=%zu", what,
                    attempt + 1, removed_files, removed_dirs, failed.size());
        if (!dir_exists(dir))
            return true;
        Sleep(200);
    }
    setup_trace(L"setup", L"delete %ls FAILED dir still exists: %ls", what, dir.c_str());
    return false;
}

int do_uninstall_core(const Options& o, std::wstring& status, bool& error,
                      const SetupProgress& progress = {})
{
    auto report = [&](int percent, int stage) {
        if (progress)
            progress(percent, stage);
    };
    const ULONGLONG core_t0 = GetTickCount64();
    report(3, kStagePreparing);
    error = false;
    const std::wstring dir = resolve_uninstall_dir(o);
    const std::wstring installed_exe = join(dir, L"LightExplorer.exe");
    bool hooks_active = !hook_host_ctl::hook_host_pids().empty();
    DWORD reg_val = 0;
    if ((reg_get_dw(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"HooksEnabled", reg_val) &&
         reg_val == 1) ||
        (reg_get_dw(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"DesktopMenuEnabled", reg_val) &&
         reg_val == 1) ||
        (reg_get_dw(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"ShowInExplorerEntry", reg_val) &&
         reg_val == 1) ||
        !reg_get_sz(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                    L"LightExplorerHookHost")
             .empty()) {
        hooks_active = true;
    }
    setup_trace(L"setup", L"uninstall begin dir=%ls hooks_active=%d silent=%d", dir.c_str(),
                hooks_active ? 1 : 0, o.silent ? 1 : 0);
    reg_delete_value(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                     L"LightExplorerUninstallCleanup");
    reg_delete_value(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                     L"LightExplorerCleanupStaleHooks");
    report(6, kStageStopping);

    // Remove shortcuts (main, ON/OFF toggles and Desktop) from the same known folders setup uses.
    delete_legacy_shortcuts();
    const std::wstring programs = start_menu_programs_dir();
    if (!programs.empty()) {
        size_t spec_count = 0;
        const core::ExplorerShortcutSpec* specs = core::explorer_start_menu_shortcuts(spec_count);
        for (size_t i = 0; i < spec_count; ++i)
            DeleteFileW(join(programs, specs[i].file_name).c_str());
    }
    const std::wstring desktop = desktop_dir();
    if (!desktop.empty())
        DeleteFileW(join(desktop, core::explorer_desktop_shortcut_name()).c_str());

    // Restore Windows Explorer as the default file manager before the exe is removed (and
    // restore from the integration backup if the exe is already missing/locked). Close our
    // installed app + hook host gracefully first so hooks unhook and settings flush.
    report(12, kStageStopping);
    platform::restore_explorer_taskbar_pin(installed_exe, true);
    stop_install_processes(dir, true);
    report(20, kStageIntegration);
    // Restore integration directly from the setup process (no hidden app/cmd child window).
    stop_install_processes(dir, true);
    clean_stale_integration_keys();
    // Belt-and-braces OFF even if the installed exe was missing/corrupt.
    reg_delete_value(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"HooksEnabled");
    reg_delete_value(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"DesktopMenuEnabled");
    reg_delete_value(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"ShowInExplorerEntry");
    reg_delete_value(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                     L"LightExplorerHookHost");

    // Remove our verb keys; restore Explorer's default if LightExplorer was set as default.
    RegDeleteTreeW(HKEY_CURRENT_USER, kVerbDir);
    RegDeleteTreeW(HKEY_CURRENT_USER, kVerbBg);
    RegDeleteTreeW(HKEY_CURRENT_USER, kVerbDrive);
    RegDeleteTreeW(HKEY_CURRENT_USER,
                   L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\shell\\LightExplorer");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell\\LightExplorer.Open");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\Drive\\shell\\LightExplorer.Open");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\CLSID\\{DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7}");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\CLSID\\{C0B4E2F3-BA21-4773-8DBA-335EC946EB8B}");
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(L"Software\\Classes\\") + kDefaultClass).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, kSetupKey);
    // Aggressive uninstall: remove every LightExplorer-owned setting (legacy Integration,
    // IntegrationBackup, Setup, toggle mirrors, taskbar backup). Never touch other apps.
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\LightExplorer");
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    // Non-destructive uninstall: stop the hook host gracefully, restore Explorer defaults and
    // delete all LightExplorer-owned data/registry/files. The targeted hook DLL pinned in the
    // running Explorer is moved to a temp quarantine (same-volume move works while loaded) and
    // removed at next sign-in, so the uninstaller does NOT restart Explorer or disrupt the
    // taskbar/search surface.
    report(36, kStageRemovingData);
    setup_trace(L"setup",
                L"uninstall: skip Explorer restart (hooks_active=%d); quarantine locked files",
                hooks_active ? 1 : 0);

    report(52, kStageRemovingData);
    const std::wstring data = data_dir();
    const bool data_gone = delete_tree_retry(data, L"settings");
    setup_trace(L"setup", L"settings cleanup dir=%ls gone=%d", data.c_str(), data_gone ? 1 : 0);

    report(68, kStageRemovingData);
    std::vector<std::wstring> locked;
    std::vector<std::wstring> quarantined;
    clean_all_hook_files(dir, locked);
    if (!delete_or_quarantine(installed_exe, quarantined) && file_exists(installed_exe))
        locked.push_back(installed_exe);
    if (!delete_or_quarantine(join(dir, L"LightExplorer.ico"), quarantined) &&
        file_exists(join(dir, L"LightExplorer.ico")))
        locked.push_back(join(dir, L"LightExplorer.ico"));
    // Remove any remaining LightExplorer* file left by older builds.
    {
        WIN32_FIND_DATAW find_data{};
        HANDLE find = FindFirstFileW(join(dir, L"LightExplorer*").c_str(), &find_data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                    continue;
                const std::wstring path = join(dir, find_data.cFileName);
                if (std::find(locked.begin(), locked.end(), path) != locked.end() ||
                    std::find(quarantined.begin(), quarantined.end(), path) != quarantined.end())
                    continue;
                SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (!delete_or_quarantine(path, quarantined) && file_exists(path))
                    locked.push_back(path);
            } while (FindNextFileW(find, &find_data));
            FindClose(find);
        }
    }
    schedule_quarantine_cleanup(quarantined);
    bool install_dir_gone = !dir_exists(dir);
    if (!install_dir_gone) {
        if (RemoveDirectoryW(dir.c_str()))
            install_dir_gone = true;
        else if (dir_exists(dir))
            schedule_uninstall_leftover_cleanup(dir, installed_exe);
    }
    report(94, kStageFinalizing);
    setup_trace(L"setup",
                L"uninstall done total=%llums data_gone=%d install_dir_gone=%d locked=%zu "
                L"runonce_queued=%d",
                GetTickCount64() - core_t0, data_gone ? 1 : 0, install_dir_gone ? 1 : 0,
                locked.size(), (!install_dir_gone && dir_exists(dir)) ? 1 : 0);
    console_line(L"SETUP_OK uninstalled=1");
    status = L"LightExplorer was removed. Settings and Explorer integration were deleted.";
    if (!install_dir_gone && dir_exists(dir))
        status += L"\nLocked files left by running apps will be removed automatically at next sign-in.";
    error = false;
    report(100, kStageDone);
    return 0;
}

// ------------------------------------------------------------------ UI ----

struct WorkerResult {
    std::wstring status;
    bool error = false;
    int rc = 0;
    ULONGLONG elapsed_ms = 0;
};

struct SetupState {
    enum class Mode { Install, Uninstall };
    enum class Stage { Idle, Busy, Done };
    Mode mode = Mode::Install;
    Stage stage = Stage::Idle;
    Options opt;
    InstallChoices base_choices;
    bool opt_desktop = true;
    bool opt_start_menu = true;
    bool opt_launch = true;
    bool opt_default_manager = true;
    bool installed_before = false;
    bool install_ok = false;
    int exit_code = 0;
    bool launch_after_close = false;
    std::wstring install_dir;
    std::wstring status;
    bool status_error = false;
    int progress_percent = 0;
    int progress_stage = kStagePreparing;
    ULONGLONG busy_start = 0;
    ULONGLONG done_elapsed_ms = 0;
    bool log_copied = false;
    std::thread worker;
    bool worker_running = false;
    bool auto_close_armed = false;
    HWND hwnd = nullptr;
    Theme theme;
    Fonts fonts;
    int dpi = 96;
    HICON icon = nullptr;
    bool icon_owned = false;
    int hover_control = kCtlNone;
    int pressed_control = kCtlNone;
    int focus_control = kCtlNone;
    RECT rc_title{}, rc_subtitle{}, rc_heading{}, rc_note{}, rc_section{}, rc_location{},
        rc_prompt{}, rc_status{}, rc_progress{}, rc_steps{};
    RECT rc_opt_desktop{}, rc_opt_startmenu{}, rc_opt_launch{}, rc_opt_default_manager{};
    RECT rc_primary{}, rc_secondary{};
    int s(int v) const { return MulDiv(v, dpi, 96); }
};

std::wstring progress_stage_label(bool uninstall, int stage)
{
    if (uninstall) {
        switch (stage) {
        case kStagePreparing: return L"Preparing uninstall...";
        case kStageStopping: return L"Closing LightExplorer and stopping the hook host...";
        case kStageIntegration: return L"Restoring Explorer defaults...";
        case kStageExplorer: return L"Restarting Windows Explorer...";
        case kStageRemovingData: return L"Removing settings and installed files...";
        case kStageFinalizing: return L"Finalizing cleanup...";
        case kStageDone: return L"Finished";
        default: return L"Working...";
        }
    }
    switch (stage) {
    case kStagePreparing: return L"Preparing installation...";
    case kStageStopping: return L"Closing running LightExplorer...";
    case kStageWritingFiles: return L"Writing LightExplorer and hook files...";
    case kStageIntegration: return L"Configuring Explorer integration...";
    case kStageShortcuts: return L"Creating Desktop and Start Menu shortcuts...";
    case kStageFinalizing: return L"Finalizing installation...";
    case kStageDone: return L"Finished";
    default: return L"Working...";
    }
}

struct SetupStepDef {
    int stage = 0;
    const wchar_t* label = L"";
};

const SetupStepDef* setup_steps(bool uninstall, int& count)
{
    static const SetupStepDef kInstall[] = {
        { kStagePreparing, L"Preparing installer" },
        { kStageStopping, L"Closing running LightExplorer" },
        { kStageWritingFiles, L"Writing application and hook files" },
        { kStageIntegration, L"Configuring Explorer integration" },
        { kStageShortcuts, L"Creating shortcuts" },
        { kStageFinalizing, L"Finalizing installation" },
    };
    static const SetupStepDef kUninstall[] = {
        { kStagePreparing, L"Preparing uninstaller" },
        { kStageStopping, L"Closing LightExplorer and hook host" },
        { kStageIntegration, L"Restoring Windows Explorer defaults" },
        { kStageRemovingData, L"Removing settings, shortcuts and files" },
        { kStageFinalizing, L"Finalizing cleanup" },
    };
    if (uninstall) {
        count = static_cast<int>(std::size(kUninstall));
        return kUninstall;
    }
    count = static_cast<int>(std::size(kInstall));
    return kInstall;
}

int current_step_index(bool uninstall, int stage)
{
    int count = 0;
    const SetupStepDef* steps = setup_steps(uninstall, count);
    int cur = count - 1;
    for (int i = 0; i < count; ++i) {
        if (stage >= steps[i].stage)
            cur = i;
    }
    if (stage >= kStageDone)
        cur = count;
    return cur;
}

std::wstring setup_log_path()
{
    std::wstring path = env_path(L"LIGHTEXPLORER_SETUP_LOG");
    if (path.empty())
        path = setup_trace_detail::default_log_path();
    return path;
}

std::wstring read_setup_log_text()
{
    HANDLE h = CreateFileW(setup_log_path().c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return std::wstring();
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0) {
        CloseHandle(h);
        return std::wstring();
    }
    const size_t cap = 512 * 1024;
    const size_t bytes_to_read =
        size.QuadPart > static_cast<LONGLONG>(cap) ? cap : static_cast<size_t>(size.QuadPart);
    std::string bytes(bytes_to_read, '\0');
    DWORD read = 0;
    const bool ok = ReadFile(h, &bytes[0], static_cast<DWORD>(bytes_to_read), &read, nullptr) != FALSE;
    CloseHandle(h);
    if (!ok || read == 0)
        return std::wstring();
    bytes.resize(read);
    const int chars = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()),
                                          nullptr, 0);
    if (chars <= 0)
        return std::wstring();
    std::wstring out(static_cast<size_t>(chars), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), &out[0], chars);
    return out;
}

bool copy_text_to_clipboard(const std::wstring& text)
{
    if (text.empty())
        return false;
    if (!OpenClipboard(nullptr))
        return false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) {
        CloseClipboard();
        return false;
    }
    void* dst = GlobalLock(mem);
    if (!dst) {
        GlobalFree(mem);
        CloseClipboard();
        return false;
    }
    memcpy(dst, text.c_str(), bytes);
    GlobalUnlock(mem);
    if (!SetClipboardData(CF_UNICODETEXT, mem)) {
        GlobalFree(mem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

bool copy_setup_log_to_clipboard()
{
    return copy_text_to_clipboard(read_setup_log_text());
}

void force_foreground_window(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd))
        return;
    if (IsIconic(hwnd))
        ShowWindow(hwnd, SW_RESTORE);
    else
        ShowWindow(hwnd, SW_SHOWNORMAL);
    const HWND fg = GetForegroundWindow();
    const DWORD fg_thread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    const DWORD self_thread = GetCurrentThreadId();
    const bool attached = fg_thread != 0 && fg_thread != self_thread &&
                          AttachThreadInput(self_thread, fg_thread, TRUE) != FALSE;
    BringWindowToTop(hwnd);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd);
    SetActiveWindow(hwnd);
    SetFocus(hwnd);
    if (attached)
        AttachThreadInput(self_thread, fg_thread, FALSE);
}

void wrap_lines(Canvas& c, const UiFont& font, const std::wstring& text, int max_width,
                std::vector<std::wstring>& lines)
{
    lines.clear();
    if (max_width < 8)
        max_width = 8;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = text.find(L'\n', start);
        const std::wstring paragraph =
            text.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
        if (paragraph.empty()) {
            lines.push_back(L"");
        } else {
            size_t pos = 0;
            while (pos < paragraph.size()) {
                size_t lo = pos + 1, hi = paragraph.size();
                size_t best = pos + 1;
                while (lo <= hi) {
                    const size_t mid = lo + (hi - lo) / 2;
                    const SIZE sz = c.text_size(font, paragraph.substr(pos, mid - pos));
                    if (sz.cx <= max_width) {
                        best = mid;
                        lo = mid + 1;
                    } else {
                        if (mid == 0)
                            break;
                        hi = mid - 1;
                    }
                }
                if (best < paragraph.size() && best > pos) {
                    const size_t brk = paragraph.rfind(L' ', best);
                    if (brk != std::wstring::npos && brk > pos)
                        best = brk;
                    else if (best == pos)
                        best = pos + 1;
                }
                std::wstring line = paragraph.substr(pos, best - pos);
                while (!line.empty() && line.back() == L' ')
                    line.pop_back();
                lines.push_back(line);
                pos = best;
                while (pos < paragraph.size() && paragraph[pos] == L' ')
                    ++pos;
            }
        }
        if (end == std::wstring::npos)
            break;
        start = end + 1;
        if (start == text.size())
            lines.push_back(L"");
    }
}

void draw_wrapped(Canvas& c, const UiFont& font, const std::wstring& text, RECT rect,
                  COLORREF color, int line_height, int max_lines)
{
    if (rect.right <= rect.left || rect.bottom <= rect.top || max_lines <= 0)
        return;
    std::vector<std::wstring> lines;
    wrap_lines(c, font, text, rect.right - rect.left, lines);
    int y = rect.top;
    int count = 0;
    for (const std::wstring& line : lines) {
        if (count >= max_lines || y + line_height > rect.bottom + line_height / 2)
            break;
        const RECT lr{ rect.left, y, rect.right, y + line_height };
        c.text(font, line, lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, color);
        y += line_height;
        ++count;
    }
}

bool point_in(const RECT& r, POINT pt)
{
    return pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom;
}

int button_width(SetupState& st, const std::wstring& label)
{
    return std::max(st.s(96), static_cast<int>(text_measure(st.fonts.app_body_strong, label).cx) + st.s(24));
}

std::wstring primary_label(const SetupState& st)
{
    if (st.mode == SetupState::Mode::Uninstall)
        return st.stage == SetupState::Stage::Done ? L"Close" : L"Uninstall";
    if (st.stage == SetupState::Stage::Done)
        return st.status_error ? L"Close" : L"Finish";
    return st.installed_before ? L"Update" : L"Install";
}

void layout_setup(SetupState& st, int w, int h)
{
    const int pad = st.s(24);
    const int left = pad;
    const int right = w - pad;
    st.rc_title = RECT{ pad + st.s(58), pad - st.s(2), right, pad + st.s(26) };
    st.rc_subtitle = RECT{ pad + st.s(58), pad + st.s(24), right, pad + st.s(40) };
    st.rc_heading = RECT{};
    st.rc_note = RECT{};
    st.rc_section = RECT{};
    st.rc_location = RECT{};
    st.rc_prompt = RECT{};
    st.rc_status = RECT{};
    st.rc_progress = RECT{};
    st.rc_steps = RECT{};
    st.rc_opt_desktop = RECT{};
    st.rc_opt_startmenu = RECT{};
    st.rc_opt_launch = RECT{};
    st.rc_opt_default_manager = RECT{};
    st.rc_primary = RECT{};
    st.rc_secondary = RECT{};

    const int button_top = h - pad - st.s(32);
    if (st.stage == SetupState::Stage::Busy) {
        st.rc_heading = RECT{ left, pad + st.s(60), right, pad + st.s(60) + st.s(28) };
        st.rc_status = RECT{ left, st.rc_heading.bottom + st.s(8), right,
                             st.rc_heading.bottom + st.s(8) + st.s(44) };
        int step_count = 0;
        setup_steps(st.mode == SetupState::Mode::Uninstall, step_count);
        const int row_h = st.s(24);
        st.rc_steps = RECT{ left, st.rc_status.bottom + st.s(8), right,
                            st.rc_status.bottom + st.s(8) + row_h * step_count };
        st.rc_progress = RECT{ left, st.rc_steps.bottom + st.s(12), right,
                               st.rc_steps.bottom + st.s(12) + st.s(10) };
        return;
    }
    if (st.stage == SetupState::Stage::Done) {
        st.rc_heading = RECT{ left, pad + st.s(68), right, pad + st.s(68) + st.s(28) };
        st.rc_status = RECT{ left, st.rc_heading.bottom + st.s(12), right, button_top - st.s(12) };
        const std::wstring plabel = primary_label(st);
        const int bw = button_width(st, plabel);
        st.rc_primary = RECT{ right - bw, button_top, right, h - pad };
        if (st.status_error) {
            const int sw = std::max(button_width(st, L"Copy logs"), button_width(st, plabel));
            st.rc_primary = RECT{ right - sw, button_top, right, h - pad };
            st.rc_secondary = RECT{ st.rc_primary.left - st.s(8) - sw, button_top,
                                    st.rc_primary.left - st.s(8), h - pad };
        }
        return;
    }

    const int primary_w = std::max(button_width(st, primary_label(st)), button_width(st, L"Cancel"));
    st.rc_primary = RECT{ right - primary_w, button_top, right, h - pad };
    st.rc_secondary = RECT{ st.rc_primary.left - st.s(8) - primary_w, button_top,
                            st.rc_primary.left - st.s(8), h - pad };

    int y = pad + st.s(68);
    if (st.mode == SetupState::Mode::Uninstall) {
        st.rc_prompt = RECT{ left, y, right, y + st.s(124) };
        st.rc_status = RECT{ left, y + st.s(132), right, button_top - st.s(12) };
        return;
    }
    st.rc_note = RECT{ left, y, right, y + st.s(16) };
    y += st.s(24);
    st.rc_section = RECT{ left, y, right, y + st.s(16) };
    y += st.s(20);
    st.rc_location = RECT{ left, y, right, y + st.s(32) };
    y += st.s(44);
    st.rc_opt_desktop = RECT{ left, y, right, y + st.s(32) };
    y += st.s(32);
    st.rc_opt_startmenu = RECT{ left, y, right, y + st.s(32) };
    y += st.s(32);
    st.rc_opt_default_manager = RECT{ left, y, right, y + st.s(32) };
    y += st.s(32);
    st.rc_opt_launch = RECT{ left, y, right, y + st.s(32) };
    y += st.s(32);
    st.rc_status = RECT{ left, y + st.s(4), right, button_top - st.s(12) };
}

void paint_setup(SetupState& st, HDC dc, int w, int h)
{
    Canvas c;
    if (!c.begin(dc, w, h, st.theme.content, st.dpi))
        return;
    const bool uninstall = st.mode == SetupState::Mode::Uninstall;
    layout_setup(st, w, h);

    if (st.icon) {
        const int pad = st.s(24);
        DrawIconEx(c.dc(), pad, pad, st.icon, st.s(44), st.s(44), 0, nullptr, DI_NORMAL);
        c.sync_gdi();
    }
    c.text(st.fonts.app_subtitle, uninstall ? L"Uninstall LightExplorer" : L"LightExplorer Setup",
           st.rc_title, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, st.theme.text);
    const std::wstring subtitle = uninstall
        ? (L"LightExplorer " LIGHTEXPLORER_VERSION_WIDE)
        : (L"Version " LIGHTEXPLORER_VERSION_WIDE L" \u00B7 Created by " + std::wstring(kPublisher));
    c.text(st.fonts.app_caption, subtitle, st.rc_subtitle,
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, st.theme.text_secondary);

    const COLORREF error_color = st.theme.dark ? blend_color(st.theme.caption_close_hover, st.theme.text, 0.35)
                                               : st.theme.caption_close_hover;

    auto paint_button = [&](RECT r, const std::wstring& label, int id, bool primary, bool danger) {
        const bool enabled =
            st.stage == SetupState::Stage::Done
                ? (id == kCtlPrimary || (st.status_error && id == kCtlCopyLogs))
                : st.stage == SetupState::Stage::Idle;
        const bool hover = enabled && st.hover_control == id;
        const bool down = enabled && st.pressed_control == id && hover;
        const bool focused = enabled && st.focus_control == id;
        COLORREF fill = st.theme.control;
        COLORREF edge = st.theme.control_border;
        COLORREF fg = st.theme.text;
        if (!enabled) {
            fill = st.theme.control;
            edge = st.theme.control_border;
            fg = st.theme.text_disabled;
        } else if (primary) {
            const COLORREF base = st.theme.accent;
            fill = down ? blend_color(base, st.theme.on_accent, 0.26)
                        : hover ? blend_color(base, st.theme.on_accent, 0.14) : base;
            edge = fill;
            fg = st.theme.on_accent;
        } else if (danger) {
            const COLORREF base = st.theme.caption_close_hover;
            fill = down ? blend_color(base, st.theme.text, 0.24)
                        : hover ? blend_color(base, st.theme.text, 0.12) : base;
            edge = fill;
            fg = st.theme.caption_close_glyph;
        } else {
            fill = down ? st.theme.pressed : hover ? st.theme.hover : st.theme.control;
            edge = st.theme.control_border;
            fg = st.theme.text;
        }
        if (focused) {
            const int ring = st.s(3);
            c.ring(r.left - ring, r.top - ring, r.right + ring, r.bottom + ring, st.s(7), std::max(2, st.s(2)),
                   st.theme.accent, st.theme.content);
        }
        c.boxed(r.left, r.top, r.right, r.bottom, st.s(4), fill, edge);
        c.text(st.fonts.app_body_strong, label, r,
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, fg);
    };

    auto paint_option = [&](RECT r, const std::wstring& label, int id, bool checked) {
        const bool idle = st.stage == SetupState::Stage::Idle;
        if (idle && st.hover_control == id)
            c.round_fill(r.left + st.s(4), r.top, r.right - st.s(4), r.bottom, st.s(2), st.theme.hover);
        const int size = st.s(20);
        const int bx = r.left;
        const int by = r.top + (r.bottom - r.top - size) / 2;
        if (idle && st.focus_control == id) {
            const int ring = st.s(3);
            c.ring(bx - ring, by - ring, bx + size + ring, by + size + ring, st.s(6), std::max(2, st.s(2)),
                   st.theme.accent, st.theme.content);
        }
        if (checked) {
            c.round_fill(bx, by, bx + size, by + size, st.s(4), st.theme.accent);
            c.text(st.fonts.glyph_small, L"\uE73E", RECT{ bx, by, bx + size, by + size },
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, st.theme.on_accent);
        } else {
            c.boxed(bx, by, bx + size, by + size, st.s(4), st.theme.field_fill, st.theme.field_border);
        }
        c.text(st.fonts.app_body, label,
               RECT{ bx + size + st.s(12), r.top, r.right - st.s(8), r.bottom },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, st.theme.text);
    };

    if (st.stage == SetupState::Stage::Busy) {
        const std::wstring heading = uninstall ? L"Uninstalling LightExplorer" : L"Installing LightExplorer";
        c.text(st.fonts.app_subtitle, heading, st.rc_heading,
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, st.theme.text);
        const int line_h = st.s(20);
        const ULONGLONG elapsed_ms =
            st.busy_start ? (GetTickCount64() - st.busy_start) : 0;
        const std::wstring stage_text =
            progress_stage_label(uninstall, st.progress_stage) + L"  " +
            std::to_wstring(std::clamp(st.progress_percent, 0, 100)) + L"%";
        c.text(st.fonts.app_body, stage_text,
               RECT{ st.rc_status.left, st.rc_status.top, st.rc_status.right,
                     st.rc_status.top + line_h },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, st.theme.text);
        wchar_t elapsed_text[96]{};
        _snwprintf(elapsed_text, std::size(elapsed_text) - 1, L"Elapsed: %.1f s", elapsed_ms / 1000.0);
        c.text(st.fonts.app_caption, elapsed_text,
               RECT{ st.rc_status.left, st.rc_status.top + line_h, st.rc_status.right,
                     st.rc_status.top + line_h * 2 },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, st.theme.text_secondary);
        // Step-by-step checklist: completed steps marked with a check, current step active,
        // upcoming steps dimmed.
        {
            int step_count = 0;
            const SetupStepDef* steps = setup_steps(uninstall, step_count);
            const int cur = current_step_index(uninstall, st.progress_stage);
            const int row_h = st.s(24);
            const int radius = std::max(3, st.s(7));
            for (int i = 0; i < step_count; ++i) {
                const int top = st.rc_steps.top + i * row_h;
                const int cy = top + row_h / 2;
                const int cx = st.rc_steps.left + radius + st.s(2);
                const bool done = i < cur;
                const bool active = i == cur;
                if (done) {
                    c.fill_circle(cx, cy, radius, st.theme.accent);
                    c.text(st.fonts.glyph_small, L"\uE73E",
                           RECT{ cx - radius, cy - radius, cx + radius, cy + radius },
                           DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX,
                           st.theme.on_accent);
                } else if (active) {
                    c.circle_ring(cx, cy, radius, std::max(1, st.s(2)), st.theme.accent);
                    c.fill_circle(cx, cy, std::max(2, radius - st.s(3)), st.theme.accent);
                } else {
                    c.circle_ring(cx, cy, radius, std::max(1, st.s(1)), st.theme.text_tertiary);
                }
                const COLORREF label_color = active ? st.theme.text
                                             : done ? st.theme.text_secondary
                                                    : st.theme.text_disabled;
                const UiFont& font = active ? st.fonts.app_body_strong : st.fonts.app_body;
                c.text(font, steps[i].label,
                       RECT{ st.rc_steps.left + radius * 2 + st.s(12), top, st.rc_steps.right,
                             top + row_h },
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                       label_color);
            }
        }
        const RECT bar = st.rc_progress;
        const int radius = std::max(2, static_cast<int>((bar.bottom - bar.top) / 2));
        c.round_fill(bar.left, bar.top, bar.right, bar.bottom, radius, st.theme.control_border);
        const int total_w = std::max(1, static_cast<int>(bar.right - bar.left));
        const int pct = std::clamp(st.progress_percent, 0, 100);
        const int fill_w = static_cast<int>((static_cast<long long>(total_w) * pct) / 100);
        if (fill_w > 0) {
            const int r = std::min<int>(bar.right, bar.left + std::max(fill_w, radius * 2));
            c.round_fill(bar.left, bar.top, r, bar.bottom, radius, st.theme.accent);
        }
        c.end(0, 0);
        return;
    }

    if (st.stage == SetupState::Stage::Done) {
        const std::wstring heading = st.status_error
            ? (uninstall ? L"Uninstall failed." : L"Installation failed.")
            : (uninstall ? L"LightExplorer was uninstalled." : L"LightExplorer is installed.");
        c.text(st.fonts.app_subtitle, heading, st.rc_heading,
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, st.theme.text);
        const int line_h = st.s(20);
        const int max_lines = std::max(1, static_cast<int>(st.rc_status.bottom - st.rc_status.top) / std::max(1, line_h));
        draw_wrapped(c, st.fonts.app_body, st.status, st.rc_status,
                     st.status_error ? error_color : st.theme.text_secondary, line_h, max_lines);
        if (st.status_error)
            paint_button(st.rc_secondary, L"Copy logs", kCtlCopyLogs, false, false);
        paint_button(st.rc_primary, primary_label(st), kCtlPrimary, true, false);
        c.end(0, 0);
        return;
    }

    if (uninstall) {
        draw_wrapped(c, st.fonts.app_body,
                     L"Remove LightExplorer from this computer?\n\nThis removes the installed files, "
                     L"shortcuts (including the ON/OFF shortcuts), Explorer integration and your "
                     L"LightExplorer settings in %LOCALAPPDATA%\\LightExplorer.",
                     st.rc_prompt, st.theme.text_secondary, st.s(20), 6);
        if (!st.status.empty()) {
            const int line_h = st.s(20);
            const int max_lines = std::max(1, static_cast<int>(st.rc_status.bottom - st.rc_status.top) / std::max(1, line_h));
            draw_wrapped(c, st.fonts.app_body, st.status, st.rc_status,
                         st.status_error ? error_color : st.theme.accent, line_h, max_lines);
        }
        paint_button(st.rc_secondary, L"Cancel", kCtlSecondary, false, false);
        paint_button(st.rc_primary, L"Uninstall", kCtlPrimary, false, true);
        c.end(0, 0);
        return;
    }

    // Install / update page.
    if (st.installed_before) {
        c.text(st.fonts.app_caption, L"An existing installation will be updated in place.",
               st.rc_note, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, st.theme.accent);
    } else {
        c.text(st.fonts.app_caption, L"Installs for your user account (no administrator rights).",
               st.rc_note, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
               st.theme.text_secondary);
    }
    c.text(st.fonts.app_caption, L"INSTALL LOCATION", st.rc_section,
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, st.theme.text_secondary);
    c.boxed(st.rc_location.left, st.rc_location.top, st.rc_location.right, st.rc_location.bottom,
            st.s(4), st.theme.card, st.theme.card_border);
    c.text(st.fonts.app_caption, st.install_dir,
           RECT{ st.rc_location.left + st.s(10), st.rc_location.top, st.rc_location.right - st.s(10),
                 st.rc_location.bottom },
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_PATH_ELLIPSIS | DT_NOPREFIX,
           st.theme.text);

    paint_option(st.rc_opt_desktop, L"Create a Desktop shortcut", kCtlOptDesktop, st.opt_desktop);
    paint_option(st.rc_opt_startmenu, L"Create Start Menu shortcuts (LightExplorer, ON/OFF)",
                 kCtlOptStartMenu, st.opt_start_menu);
    paint_option(st.rc_opt_default_manager,
                 L"Set LightExplorer as default file manager (recommended)", kCtlOptDefaultManager,
                 st.opt_default_manager);
    paint_option(st.rc_opt_launch, L"Launch LightExplorer after installing", kCtlOptLaunch, st.opt_launch);

    if (!st.status.empty()) {
        const int line_h = st.s(20);
        const int max_lines = std::max(1, static_cast<int>(st.rc_status.bottom - st.rc_status.top) / std::max(1, line_h));
        draw_wrapped(c, st.fonts.app_body, st.status, st.rc_status,
                     st.status_error ? error_color : st.theme.accent, line_h, max_lines);
    }
    paint_button(st.rc_secondary, L"Cancel", kCtlSecondary, false, false);
    paint_button(st.rc_primary, primary_label(st), kCtlPrimary, true, false);
    c.end(0, 0);
}

int hit_control(const SetupState& st, POINT pt)
{
    if (st.stage == SetupState::Stage::Done) {
        if (point_in(st.rc_primary, pt))
            return kCtlPrimary;
        if (st.status_error && point_in(st.rc_secondary, pt))
            return kCtlCopyLogs;
        return kCtlNone;
    }
    if (st.stage != SetupState::Stage::Idle)
        return kCtlNone;
    if (st.mode == SetupState::Mode::Install) {
        if (point_in(st.rc_opt_desktop, pt)) return kCtlOptDesktop;
        if (point_in(st.rc_opt_startmenu, pt)) return kCtlOptStartMenu;
        if (point_in(st.rc_opt_default_manager, pt)) return kCtlOptDefaultManager;
        if (point_in(st.rc_opt_launch, pt)) return kCtlOptLaunch;
    }
    if (point_in(st.rc_primary, pt))
        return kCtlPrimary;
    if (point_in(st.rc_secondary, pt))
        return kCtlSecondary;
    return kCtlNone;
}

bool control_enabled(const SetupState& st, int id)
{
    if (id == kCtlNone)
        return false;
    if (st.stage == SetupState::Stage::Done)
        return id == kCtlPrimary || (st.status_error && id == kCtlCopyLogs);
    return st.stage == SetupState::Stage::Idle;
}

void activate_control(SetupState& st, int id);

void refresh_layout(SetupState& st)
{
    RECT rc{};
    GetClientRect(st.hwnd, &rc);
    layout_setup(st, rc.right, rc.bottom);
}

void cycle_focus(SetupState& st, bool forward)
{
    std::vector<int> ids;
    if (st.stage == SetupState::Stage::Done) {
        ids.push_back(kCtlPrimary);
        if (st.status_error)
            ids.push_back(kCtlCopyLogs);
    } else if (st.stage == SetupState::Stage::Idle) {
        if (st.mode == SetupState::Mode::Install) {
            ids.push_back(kCtlOptDesktop);
            ids.push_back(kCtlOptStartMenu);
            ids.push_back(kCtlOptDefaultManager);
            ids.push_back(kCtlOptLaunch);
        }
        ids.push_back(kCtlPrimary);
        ids.push_back(kCtlSecondary);
    }
    if (ids.empty()) {
        st.focus_control = kCtlNone;
        InvalidateRect(st.hwnd, nullptr, FALSE);
        return;
    }
    size_t idx = ids.size();
    for (size_t i = 0; i < ids.size(); ++i) {
        if (ids[i] == st.focus_control) {
            idx = i;
            break;
        }
    }
    if (idx == ids.size())
        idx = forward ? 0 : ids.size() - 1;
    else
        idx = forward ? (idx + 1) % ids.size() : (idx + ids.size() - 1) % ids.size();
    st.focus_control = ids[idx];
    InvalidateRect(st.hwnd, nullptr, FALSE);
}

void start_setup_work(SetupState& st)
{
    if (st.worker_running || st.stage != SetupState::Stage::Idle)
        return;
    const bool uninstall = st.mode == SetupState::Mode::Uninstall;
    st.stage = SetupState::Stage::Busy;
    st.status_error = false;
    st.status.clear();
    st.progress_percent = 0;
    st.progress_stage = kStagePreparing;
    st.busy_start = GetTickCount64();
    st.done_elapsed_ms = 0;
    st.log_copied = false;
    st.auto_close_armed = false;
    st.pressed_control = kCtlNone;
    st.hover_control = kCtlNone;
    st.focus_control = kCtlNone;
    SetTimer(st.hwnd, kTimerBusyAnim, 100, nullptr);
    InvalidateRect(st.hwnd, nullptr, FALSE);
    UpdateWindow(st.hwnd);
    force_foreground_window(st.hwnd);

    Options opt = st.opt;
    InstallChoices c = st.base_choices;
    if (!uninstall) {
        c.desktop = st.opt_desktop;
        c.startmenu = st.opt_start_menu;
        c.launch = st.opt_launch;
        c.apply_default_manager = st.opt_default_manager;
        c.default_manager = st.opt_default_manager;
        if (st.opt_default_manager && !c.folder_verb)
            c.folder_verb = true;
    }
    HWND hwnd = st.hwnd;
    setup_trace(L"setup", L"UI worker start mode=%ls", uninstall ? L"uninstall" : L"install");
    st.worker_running = true;
    st.worker = std::thread([hwnd, opt, c, uninstall]() {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        SetupProgress progress = [hwnd](int percent, int stage) {
            PostMessageW(hwnd, kMsgSetupProgress, static_cast<WPARAM>(std::clamp(percent, 0, 100)),
                         static_cast<LPARAM>(stage));
        };
        auto* res = new WorkerResult();
        const ULONGLONG t0 = GetTickCount64();
        if (uninstall)
            res->rc = do_uninstall_core(opt, res->status, res->error, progress);
        else
            res->rc = do_install_core(opt, c, res->status, res->error, progress);
        res->elapsed_ms = GetTickCount64() - t0;
        if (SUCCEEDED(com))
            CoUninitialize();
        if (!PostMessageW(hwnd, kMsgSetupDone, 0, reinterpret_cast<LPARAM>(res)))
            delete res;
    });
}



void activate_control(SetupState& st, int id)
{
    if (!control_enabled(st, id))
        return;
    if (st.stage == SetupState::Stage::Done) {
        if (id == kCtlPrimary) {
            if (st.mode == SetupState::Mode::Install && st.install_ok &&
                (st.opt_launch || st.opt.relaunch))
                st.launch_after_close = true;
            PostMessageW(st.hwnd, WM_CLOSE, 0, 0);
        } else if (id == kCtlCopyLogs && st.status_error) {
            const bool copied = copy_setup_log_to_clipboard();
            st.log_copied = copied;
            const std::wstring msg =
                copied ? L"\nLog copied to clipboard." : L"\nCould not access the clipboard.";
            if (st.status.find(msg) == std::wstring::npos)
                st.status += msg;
            InvalidateRect(st.hwnd, nullptr, FALSE);
        }
        return;
    }
    if (st.stage != SetupState::Stage::Idle)
        return;
    switch (id) {
    case kCtlOptDesktop:
        st.opt_desktop = !st.opt_desktop;
        InvalidateRect(st.hwnd, nullptr, FALSE);
        break;
    case kCtlOptStartMenu:
        st.opt_start_menu = !st.opt_start_menu;
        InvalidateRect(st.hwnd, nullptr, FALSE);
        break;
    case kCtlOptDefaultManager:
        st.opt_default_manager = !st.opt_default_manager;
        InvalidateRect(st.hwnd, nullptr, FALSE);
        break;
    case kCtlOptLaunch:
        st.opt_launch = !st.opt_launch;
        InvalidateRect(st.hwnd, nullptr, FALSE);
        break;
    case kCtlPrimary:
        start_setup_work(st);
        break;
    case kCtlSecondary:
        if (st.stage == SetupState::Stage::Idle)
            st.exit_code = 1;
        PostMessageW(st.hwnd, WM_CLOSE, 0, 0);
        break;
    default:
        break;
    }
}

LRESULT CALLBACK setup_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    SetupState* st = reinterpret_cast<SetupState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        st = static_cast<SetupState*>(cs->lpCreateParams);
        st->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (!st)
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        paint_setup(*st, dc, rc.right, rc.bottom);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case kMsgSetupProgress: {
        if (st->stage != SetupState::Stage::Busy)
            return 0;
        st->progress_percent = std::clamp(static_cast<int>(wparam), 0, 100);
        st->progress_stage = static_cast<int>(lparam);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case kMsgSetupDone: {
        WorkerResult* res = reinterpret_cast<WorkerResult*>(lparam);
        if (!res)
            return 0;
        if (st->worker.joinable())
            st->worker.join();
        st->worker_running = false;
        KillTimer(hwnd, kTimerBusyAnim);
        st->stage = SetupState::Stage::Done;
        st->install_ok = res->rc == 0;
        st->status = res->status;
        st->status_error = res->error;
        st->exit_code = res->rc;
        st->done_elapsed_ms = res->elapsed_ms;
        const bool failed = st->status_error || res->rc != 0;
        if (st->status.empty())
            st->status = failed ? L"The operation failed." : L"Completed.";
        wchar_t tail[160]{};
        if (failed) {
            const bool uninstall = st->mode == SetupState::Mode::Uninstall;
            std::wstring failed_step = progress_stage_label(uninstall, st->progress_stage);
            while (!failed_step.empty() && (failed_step.back() == L'.' || failed_step.back() == L' '))
                failed_step.pop_back();
            st->status += L"\nFailed step: " + failed_step;
            _snwprintf(tail, std::size(tail) - 1, L"\nElapsed: %.2f s", res->elapsed_ms / 1000.0);
            st->status += tail;
            const std::wstring log_path = setup_log_path();
            const bool copied = copy_setup_log_to_clipboard();
            st->log_copied = copied;
            st->status += copied ? L"\nLog copied to clipboard automatically."
                                 : L"\nCould not copy the log automatically; use Copy logs.";
            st->status += L"\nLog: " + log_path;
            setup_trace(L"setup", L"UI failure log_copied=%d log=%ls", copied ? 1 : 0,
                        log_path.c_str());
        } else {
            _snwprintf(tail, std::size(tail) - 1,
                       L"\n\nCompleted in %.2f s. Closing automatically...", res->elapsed_ms / 1000.0);
            st->auto_close_armed = true;
            SetTimer(hwnd, kTimerAutoClose, 1500, nullptr);
            st->status += tail;
        }
        st->focus_control = st->status_error ? kCtlCopyLogs : kCtlPrimary;
        setup_trace(L"setup", L"UI worker done ok=%d elapsed=%llums", failed ? 0 : 1,
                    res->elapsed_ms);
        delete res;
        force_foreground_window(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_TIMER: {
        if (wparam == kTimerBusyAnim && st->stage == SetupState::Stage::Busy) {
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (wparam == kTimerAutoClose && st->stage == SetupState::Stage::Done) {
            KillTimer(hwnd, kTimerAutoClose);
            if (st->auto_close_armed && !st->status_error && st->exit_code == 0 &&
                st->mode == SetupState::Mode::Install && st->install_ok &&
                (st->opt_launch || st->opt.relaunch))
                st->launch_after_close = true;
            if (st->auto_close_armed && !st->status_error && st->exit_code == 0)
                DestroyWindow(hwnd);
            return 0;
        }
        break;
    }
    case WM_MOUSEMOVE: {
        const POINT pt{ GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
        refresh_layout(*st);
        const int hit = hit_control(*st, pt);
        if (hit != st->hover_control) {
            st->hover_control = hit;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT tme{};
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE;
        tme.hwndTrack = hwnd;
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (st->hover_control != kCtlNone) {
            st->hover_control = kCtlNone;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        const POINT pt{ GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
        refresh_layout(*st);
        const int hit = hit_control(*st, pt);
        if (hit == kCtlNone || !control_enabled(*st, hit))
            return 0;
        SetFocus(hwnd);
        st->focus_control = hit;
        if (hit >= kCtlOptDesktop) {
            activate_control(*st, hit);
            return 0;
        }
        st->pressed_control = hit;
        SetCapture(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        const POINT pt{ GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
        const int pressed = st->pressed_control;
        st->pressed_control = kCtlNone;
        if (GetCapture() == hwnd)
            ReleaseCapture();
        if (pressed != kCtlNone && pressed < kCtlOptDesktop) {
            refresh_layout(*st);
            if (hit_control(*st, pt) == pressed)
                activate_control(*st, pressed);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (st->pressed_control != kCtlNone) {
            st->pressed_control = kCtlNone;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_KEYDOWN: {
        if (wparam == VK_TAB) {
            cycle_focus(*st, (GetKeyState(VK_SHIFT) & 0x8000) == 0);
            return 0;
        }
        if (wparam == VK_ESCAPE) {
            if (st->stage == SetupState::Stage::Idle)
                st->exit_code = 1;
            if (st->stage != SetupState::Stage::Busy)
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        if (wparam == VK_RETURN || wparam == VK_SPACE) {
            const int focus = st->focus_control;
            if (st->stage == SetupState::Stage::Done) {
                if (st->status_error && focus == kCtlCopyLogs)
                    activate_control(*st, kCtlCopyLogs);
                else if (focus == kCtlPrimary || wparam == VK_RETURN)
                    activate_control(*st, kCtlPrimary);
                return 0;
            }
            if (st->stage != SetupState::Stage::Idle)
                return 0;
            if (wparam == VK_SPACE && focus >= kCtlOptDesktop) {
                activate_control(*st, focus);
                return 0;
            }
            if (focus == kCtlSecondary)
                activate_control(*st, kCtlSecondary);
            else if (focus == kCtlPrimary || focus == kCtlNone || focus >= kCtlOptDesktop)
                activate_control(*st, kCtlPrimary);
            return 0;
        }
        break;
    }
    case WM_DPICHANGED: {
        const int new_dpi = HIWORD(wparam);
        if (new_dpi >= 96 && new_dpi != st->dpi) {
            st->dpi = new_dpi;
            st->fonts = make_fonts(st->dpi);
            if (st->icon && st->icon_owned) {
                DestroyIcon(st->icon);
                st->icon = nullptr;
                st->icon_owned = false;
            }
            HICON icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101),
                                                       IMAGE_ICON, st->s(44), st->s(44), LR_DEFAULTCOLOR));
            if (icon) {
                st->icon = icon;
                st->icon_owned = true;
            } else {
                st->icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101));
            }
        }
        const RECT* suggested = reinterpret_cast<const RECT*>(lparam);
        if (suggested)
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_CLOSE:
        if (st->stage == SetupState::Stage::Busy)
            return 0;
        if (st->stage == SetupState::Stage::Idle) {
            st->exit_code = 1;
        } else if (st->stage == SetupState::Stage::Done && !st->status_error &&
                   st->exit_code == 0 && st->mode == SetupState::Mode::Install &&
                   st->install_ok && (st->opt_launch || st->opt.relaunch)) {
            st->launch_after_close = true;
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (st->worker.joinable())
            st->worker.join();
        KillTimer(hwnd, kTimerBusyAnim);
        KillTimer(hwnd, kTimerAutoClose);
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

void enable_dpi_awareness()
{
    using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32)
        return;
    auto fn = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
        reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")));
    if (fn && fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        return;
    using SetProcessDPIAwareFn = BOOL(WINAPI*)();
    auto aware = reinterpret_cast<SetProcessDPIAwareFn>(
        reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDPIAware")));
    if (aware)
        aware();
}

int system_dpi()
{
    using GetDpiForSystemFn = UINT(WINAPI*)();
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        auto fn = reinterpret_cast<GetDpiForSystemFn>(
            reinterpret_cast<void*>(GetProcAddress(user32, "GetDpiForSystem")));
        if (fn) {
            const UINT dpi = fn();
            if (dpi >= 96)
                return static_cast<int>(dpi);
        }
    }
    HDC screen = GetDC(nullptr);
    const int dpi = screen ? GetDeviceCaps(screen, LOGPIXELSX) : 96;
    if (screen)
        ReleaseDC(nullptr, screen);
    return dpi >= 96 ? dpi : 96;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    const std::wstring trace_path = setup_trace_begin_session();
    setup_trace(L"setup", L"start exe=%ls cmd=%ls log=%ls", self_path().c_str(),
                GetCommandLineW(), trace_path.c_str());
    enable_dpi_awareness();
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    auto finish_com = [&]() {
        if (SUCCEEDED(com))
            CoUninitialize();
    };

    Options options = parse_args();
    if (!options.uninstall && options.dir.empty())
        options.dir = default_install_dir();

    if (options.silent) {
        int rc = 0;
        if (options.uninstall) {
            std::wstring status;
            bool error = false;
            rc = do_uninstall_core(options, status, error);
        } else {
            const DetectedState detected = detect_state(options.dir);
            const InstallChoices choices = resolve_choices(options, detected);
            std::wstring status;
            bool error = false;
            rc = do_install_core(options, choices, status, error);
            if (rc == 0 && options.relaunch)
                launch_installed_app(join(options.dir, L"LightExplorer.exe"));
        }
        setup_trace(L"setup", L"silent done rc=%d", rc);
        finish_com();
        return rc;
    }

    if (!text_init()) {
        finish_com();
        return 1;
    }

    auto* st = new SetupState();
    st->opt = options;
    st->mode = options.uninstall ? SetupState::Mode::Uninstall : SetupState::Mode::Install;
    st->theme = load_theme(0);
    st->dpi = system_dpi();
    st->fonts = make_fonts(st->dpi);
    {
        const int icon_px = std::max(16, st->s(44));
        HICON icon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                                   icon_px, icon_px, LR_DEFAULTCOLOR));
        if (icon) {
            st->icon = icon;
            st->icon_owned = true;
        } else {
            st->icon = LoadIconW(instance, MAKEINTRESOURCEW(101));
        }
    }
    st->install_dir = options.uninstall ? resolve_uninstall_dir(options) : options.dir;
    if (st->mode == SetupState::Mode::Install) {
        const DetectedState detected = detect_state(st->install_dir);
        st->installed_before = detected.installed_before;
        st->base_choices = resolve_choices(options, detected);
        st->opt_desktop = st->base_choices.desktop;
        st->opt_start_menu = st->base_choices.startmenu;
        st->opt_launch = st->base_choices.launch;
        if (st->installed_before) {
            HKEY k = nullptr;
            DWORD hooks = 0, type = 0, bytes = sizeof(hooks);
            if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\LightExplorer", 0, KEY_READ, &k) == ERROR_SUCCESS) {
                if (RegQueryValueExW(k, L"HooksEnabled", nullptr, &type, reinterpret_cast<BYTE*>(&hooks),
                                     &bytes) == ERROR_SUCCESS && type == REG_DWORD)
                    st->opt_default_manager = hooks == 1;
                RegCloseKey(k);
            }
        } else {
            st->opt_default_manager = true;
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = setup_proc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"LightExplorer.Setup";
    RegisterClassExW(&wc);

    const int cw = st->s(560), ch = st->s(444);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE;
    RECT wr{ 0, 0, cw, ch };
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    const int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    const int x = work.left + ((work.right - work.left) - ww) / 2;
    const int y = work.top + ((work.bottom - work.top) - wh) / 2;
    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName,
        st->mode == SetupState::Mode::Uninstall ? L"Uninstall LightExplorer" : L"LightExplorer Setup",
        style, x, y, ww, wh, nullptr, nullptr, instance, st);
    if (!hwnd) {
        if (st->icon && st->icon_owned)
            DestroyIcon(st->icon);
        delete st;
        text_shutdown();
        finish_com();
        return 1;
    }
    apply_window_theme(hwnd, st->theme);
    force_foreground_window(hwnd);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    const bool launch = st->launch_after_close && st->install_ok;
    const std::wstring launch_exe = join(st->install_dir, L"LightExplorer.exe");
    const int rc = st->exit_code;
    if (st->icon && st->icon_owned)
        DestroyIcon(st->icon);
    delete st;
    text_shutdown();
    finish_com();
    setup_trace(L"setup", L"exit rc=%d launch=%d", rc, launch ? 1 : 0);
    if (launch)
        launch_installed_app(launch_exe);
    return rc;
}
