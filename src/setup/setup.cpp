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
#include <cwchar>
#include <string>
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
#include <initguid.h>
#include <knownfolders.h>

#include "app_version.h"
#include "core/explorer_integration.h"
#include "core/model.h"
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
};

struct InstallChoices {
    bool desktop = true;
    bool startmenu = true;
    bool default_manager = true;
    bool taskbar = true;
    bool launch = true;
};

struct DetectedState {
    bool installed_before = false;
    bool default_manager_owned = false;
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
    kCtlOptDesktop = 10,
    kCtlOptStartMenu = 11,
    kCtlOptDefaultManager = 12,
    kCtlOptTaskbar = 13,
    kCtlOptLaunch = 14,
};

void console_line(const std::wstring& text)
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

// Remove stale files left by the removed v0.1.15 file-dialog hook experiment (hook DLLs/host)
// from the install directory so upgrades never leave loadable hook binaries behind.
void clean_legacy_hook_files(const std::wstring& dir)
{
    if (dir.empty())
        return;
    static const wchar_t* const kPatterns[] = { L"LightExplorerHook*.dll", L"LightExplorerHook*.exe" };
    for (const wchar_t* pattern : kPatterns) {
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW(join(dir, pattern).c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                DeleteFileW(join(dir, fd.cFileName).c_str());
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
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
    if (!CreateProcessW(exe.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        workdir.empty() ? nullptr : workdir.c_str(), &si, &pi))
        return false;
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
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

bool run_installed_explorer_flag(const std::wstring& exe, const wchar_t* flag)
{
    if (!file_exists(exe))
        return false;
    std::wstring cmd = L"\"" + exe + L"\" " + flag + L" --silent";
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
    // Owned when our backup exists OR the live HKCU integration currently points at
    // LightExplorer (upgrades from builds before the backup key existed must preserve it).
    const std::wstring dir_cmd =
        reg_get_sz(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell\\open\\command", nullptr);
    const std::wstring dir_shell = reg_get_sz(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell", nullptr);
    const std::wstring drive_cmd =
        reg_get_sz(HKEY_CURRENT_USER, L"Software\\Classes\\Drive\\shell\\open\\command", nullptr);
    d.default_manager_owned =
        reg_key_exists(HKEY_CURRENT_USER, kIntegrationBackupKey) ||
        dir_cmd.find(L"LightExplorer") != std::wstring::npos ||
        drive_cmd.find(L"LightExplorer") != std::wstring::npos || dir_shell == kDefaultClass;
    return d;
}

InstallChoices resolve_choices(const Options& o, const DetectedState& d)
{
    InstallChoices c;
    c.desktop = o.opt_desktop >= 0 ? o.opt_desktop == 1 : (!o.no_shortcuts);
    c.startmenu = o.opt_startmenu >= 0 ? o.opt_startmenu == 1 : (!o.no_shortcuts);
    c.launch = o.opt_launch >= 0 ? o.opt_launch == 1 : true;
    const bool auto_default_manager = d.installed_before ? d.default_manager_owned : true;
    c.default_manager = o.opt_default_manager >= 0 ? o.opt_default_manager == 1 : auto_default_manager;
    c.taskbar = o.opt_taskbar >= 0 ? o.opt_taskbar == 1 : true;
    return c;
}

// Best-effort Windows taskbar pin/unpin via the shell verbs. Windows 11 can refuse these
// programmatically; callers report a manual fallback instead of failing installation.
bool invoke_taskbar_verb(const std::wstring& path, const wchar_t* verb)
{
    if (path.empty() || !file_exists(path))
        return false;
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = verb;
    sei.lpFile = path.c_str();
    sei.nShow = SW_HIDE;
    return ShellExecuteExW(&sei) != FALSE;
}

std::wstring pinned_taskbar_dir()
{
    const std::wstring appdata = env_path(L"APPDATA");
    if (appdata.empty())
        return std::wstring();
    return join(appdata, L"Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar");
}

// Replaces Explorer's pinned taskbar shortcut with LightExplorer's. Windows 11's taskbarpin
// shell verb is a silent no-op (and taskbarunpin support varies), so the shell verbs are only
// tried first for a live taskbar update; the pinned .lnk files themselves are the source of
// truth and are written/removed directly as a deterministic fallback. Returns true only when
// LightExplorer's pinned shortcut exists and Explorer's is gone.
bool replace_explorer_taskbar_shortcut(const std::wstring& app_exe, const std::wstring& shortcut_hint,
                                       bool explicit_aumid)
{
    const std::wstring dir = pinned_taskbar_dir();
    if (dir.empty())
        return false;
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    const std::wstring windir = env_path(L"WINDIR");
    const std::wstring explorer_exe = windir.empty() ? L"C:\\Windows\\explorer.exe" : join(windir, L"explorer.exe");
    const std::wstring explorer_pin = join(dir, L"File Explorer.lnk");
    invoke_taskbar_verb(explorer_exe, L"taskbarunpin");
    if (file_exists(explorer_pin))
        invoke_taskbar_verb(explorer_pin, L"taskbarunpin");
    if (file_exists(explorer_pin))
        DeleteFileW(explorer_pin.c_str());

    // Try the shell verb first (works on classic taskbars / gives a live update), then
    // guarantee the pinned shortcut with the exact target, --new-window args and AUMID mode.
    if (!shortcut_hint.empty())
        invoke_taskbar_verb(shortcut_hint, L"taskbarpin");
    else
        invoke_taskbar_verb(app_exe, L"taskbarpin");
    const std::wstring pin = join(dir, L"LightExplorer.lnk");
    for (int i = 0; i < 8 && !file_exists(pin); ++i)
        Sleep(50);
    const bool written = create_shortcut(pin, app_exe, L"--new-window", L"LightExplorer", explicit_aumid);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSH, nullptr, nullptr);
    return written && file_exists(pin) && !file_exists(explorer_pin);
}

void restore_explorer_taskbar_shortcut(const std::wstring& app_exe)
{
    invoke_taskbar_verb(app_exe, L"taskbarunpin");
    const std::wstring dir = pinned_taskbar_dir();
    const std::wstring windir = env_path(L"WINDIR");
    const std::wstring explorer_exe = windir.empty() ? L"C:\\Windows\\explorer.exe" : join(windir, L"explorer.exe");
    if (!dir.empty()) {
        const std::wstring pin = join(dir, L"LightExplorer.lnk");
        if (file_exists(pin)) {
            invoke_taskbar_verb(pin, L"taskbarunpin");
            if (file_exists(pin))
                DeleteFileW(pin.c_str());
        }
    }
    invoke_taskbar_verb(explorer_exe, L"taskbarpin");
    if (!dir.empty()) {
        const std::wstring explorer_pin = join(dir, L"File Explorer.lnk");
        if (!file_exists(explorer_pin) && file_exists(explorer_exe)) {
            SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
            create_shortcut(explorer_pin, explorer_exe, L"", L"File Explorer", true,
                            L"Microsoft.Windows.Explorer");
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSH, nullptr, nullptr);
}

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

int do_install_core(const Options& o_in, const InstallChoices& c, std::wstring& status, bool& error)
{
    error = false;
    Options o = o_in;
    if (o.dir.empty())
        o.dir = default_install_dir();
    auto fail = [&](const wchar_t* code, const std::wstring& message, int rc) {
        status = message;
        error = true;
        console_line(std::wstring(L"SETUP_FAIL ") + code);
        return rc;
    };
    if (o.wait_pid != 0) {
        // Update flow: wait for the running instance to exit and release the exe lock.
        HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, o.wait_pid);
        if (proc) {
            WaitForSingleObject(proc, 20000);
            CloseHandle(proc);
        }
    }
    if (SHCreateDirectoryExW(nullptr, o.dir.c_str(), nullptr) != ERROR_SUCCESS && !dir_exists(o.dir))
        return fail(L"create_dir", L"Could not create the installation folder:\n" + o.dir, 2);

    const std::wstring exe = join(o.dir, L"LightExplorer.exe");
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
    clean_legacy_hook_files(o.dir);

    std::wstring warnings;
    auto add_warning = [&](const std::wstring& text) {
        if (!warnings.empty())
            warnings += L"\n";
        warnings += text;
    };

    bool default_manager_ok = false;
    if (file_exists(exe)) {
        if (c.default_manager) {
            default_manager_ok = run_installed_explorer_flag(exe, L"--explorer-on");
            if (!default_manager_ok) {
                add_warning(L"Could not set LightExplorer as the default file manager; Windows Explorer remains the default.");
                console_line(L"SETUP_WARN explorer_on");
            }
        } else if (!run_installed_explorer_flag(exe, L"--explorer-off")) {
            add_warning(L"Could not reset a previous LightExplorer default file manager setting.");
            console_line(L"SETUP_WARN explorer_off");
        }
    }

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
        taskbar_done = replace_explorer_taskbar_shortcut(exe, shortcut_hint, explicit_aumid);
        if (!taskbar_done) {
            add_warning(L"Could not replace the Explorer taskbar shortcut automatically. Right-click "
                        L"LightExplorer in Start and choose Pin to taskbar, then unpin File Explorer manually.");
            console_line(L"SETUP_WARN taskbar_replace");
        }
    }

    // Post-install migration: import the user's Windows Explorer Quick access pinned folders
    // into LightExplorer (per-user, merge without duplicates or overwriting existing pins).
    bool pins_imported = false;
    if (file_exists(exe)) {
        pins_imported = run_installed_explorer_flag(exe, L"--import-explorer-pins");
        if (!pins_imported)
            console_line(L"SETUP_WARN import_pins");
    }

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

    console_line(L"SETUP_OK installed=" + exe);

    std::wstring summary = std::wstring(L"LightExplorer ") + LIGHTEXPLORER_VERSION_WIDE + L" installed to " + o.dir + L".";
    summary += L"\nDefault file manager: ";
    summary += c.default_manager ? (default_manager_ok ? L"LightExplorer" : L"unchanged (Windows Explorer remains)")
                                 : L"Windows Explorer";
    summary += L"\nTaskbar shortcut: ";
    summary += c.taskbar ? (taskbar_done ? L"LightExplorer pinned, Explorer unpinned"
                                          : L"manual pin/unpin needed (see note)")
                         : L"unchanged";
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

int do_uninstall_core(const Options& o, std::wstring& status, bool& error)
{
    error = false;
    const std::wstring dir = resolve_uninstall_dir(o);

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
    // restore from the integration backup if the exe is already missing/locked).
    const std::wstring installed_exe = join(dir, L"LightExplorer.exe");
    restore_explorer_taskbar_shortcut(installed_exe);
    run_installed_explorer_flag(installed_exe, L"--explorer-off");
    clean_stale_integration_keys();

    // Remove our verb keys; restore Explorer's default if LightExplorer was set as default.
    RegDeleteTreeW(HKEY_CURRENT_USER, kVerbDir);
    RegDeleteTreeW(HKEY_CURRENT_USER, kVerbBg);
    RegDeleteTreeW(HKEY_CURRENT_USER, kVerbDrive);
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell\\LightExplorer.Open");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\Drive\\shell\\LightExplorer.Open");
    const std::wstring dir_default = reg_get_sz(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell", nullptr);
    if (dir_default == kDefaultClass)
        reg_set_sz(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell", nullptr, L"none");
    const std::wstring drive_default = reg_get_sz(HKEY_CURRENT_USER, L"Software\\Classes\\Drive\\shell", nullptr);
    if (drive_default == kDefaultClass)
        reg_set_sz(HKEY_CURRENT_USER, L"Software\\Classes\\Drive\\shell", nullptr, L"none");
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(L"Software\\Classes\\") + kDefaultClass).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, kSetupKey);

    clean_legacy_hook_files(dir);
    BOOL ok = TRUE;
    if (GetFileAttributesW(installed_exe.c_str()) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(installed_exe.c_str()))
        ok = FALSE;
    DeleteFileW(join(dir, L"LightExplorer.ico").c_str());
    RemoveDirectoryW(dir.c_str());
    if (!ok) {
        status = L"Close LightExplorer and run the uninstaller again to finish removing the app.";
        error = true;
        console_line(L"SETUP_FAIL app_running");
        return 4;
    }
    console_line(L"SETUP_OK uninstalled=1");
    status = L"LightExplorer was removed. Your settings were kept.";
    error = false;
    return 0;
}

// ------------------------------------------------------------------ UI ----

struct SetupState {
    enum class Mode { Install, Uninstall };
    enum class Stage { Idle, Busy, Done };
    Mode mode = Mode::Install;
    Stage stage = Stage::Idle;
    Options opt;
    bool opt_desktop = true;
    bool opt_start_menu = true;
    bool opt_default_manager = true;
    bool opt_taskbar = true;
    bool opt_launch = true;
    bool installed_before = false;
    bool install_ok = false;
    int exit_code = 0;
    bool launch_after_close = false;
    std::wstring install_dir;
    std::wstring status;
    bool status_error = false;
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
        rc_prompt{}, rc_status{};
    RECT rc_opt_desktop{}, rc_opt_startmenu{}, rc_opt_default_manager{}, rc_opt_taskbar{}, rc_opt_launch{};
    RECT rc_primary{}, rc_secondary{};
    int s(int v) const { return MulDiv(v, dpi, 96); }
};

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
    st.rc_opt_desktop = RECT{};
    st.rc_opt_startmenu = RECT{};
    st.rc_opt_default_manager = RECT{};
    st.rc_opt_taskbar = RECT{};
    st.rc_opt_launch = RECT{};
    st.rc_primary = RECT{};
    st.rc_secondary = RECT{};

    const int button_top = h - pad - st.s(32);
    if (st.stage == SetupState::Stage::Done) {
        st.rc_heading = RECT{ left, pad + st.s(68), right, pad + st.s(68) + st.s(28) };
        st.rc_status = RECT{ left, st.rc_heading.bottom + st.s(12), right, button_top - st.s(12) };
        const std::wstring plabel = primary_label(st);
        const int bw = button_width(st, plabel);
        st.rc_primary = RECT{ right - bw, button_top, right, h - pad };
        return;
    }

    const int primary_w = std::max(button_width(st, primary_label(st)), button_width(st, L"Cancel"));
    st.rc_primary = RECT{ right - primary_w, button_top, right, h - pad };
    st.rc_secondary = RECT{ st.rc_primary.left - st.s(8) - primary_w, button_top,
                            st.rc_primary.left - st.s(8), h - pad };

    int y = pad + st.s(68);
    if (st.mode == SetupState::Mode::Uninstall) {
        st.rc_prompt = RECT{ left, y, right, y + st.s(100) };
        st.rc_status = RECT{ left, y + st.s(108), right, button_top - st.s(12) };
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
    st.rc_opt_taskbar = RECT{ left, y, right, y + st.s(32) };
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
        const bool enabled = st.stage == SetupState::Stage::Done ? id == kCtlPrimary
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
        paint_button(st.rc_primary, primary_label(st), kCtlPrimary, true, false);
        c.end(0, 0);
        return;
    }

    if (uninstall) {
        draw_wrapped(c, st.fonts.app_body,
                     L"Remove LightExplorer from this computer?\n\nThis removes the installed files, "
                     L"shortcuts (including the ON/OFF shortcuts) and any default file manager changes. "
                     L"Your settings in %LOCALAPPDATA%\\LightExplorer are kept.",
                     st.rc_prompt, st.theme.text_secondary, st.s(20), 5);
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
    paint_option(st.rc_opt_default_manager, L"Make LightExplorer the default file manager",
                 kCtlOptDefaultManager, st.opt_default_manager);
    paint_option(st.rc_opt_taskbar, L"Replace Explorer taskbar shortcut (unpin Explorer, pin LightExplorer)",
                 kCtlOptTaskbar, st.opt_taskbar);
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
    if (st.stage == SetupState::Stage::Done)
        return point_in(st.rc_primary, pt) ? kCtlPrimary : kCtlNone;
    if (st.stage != SetupState::Stage::Idle)
        return kCtlNone;
    if (st.mode == SetupState::Mode::Install) {
        if (point_in(st.rc_opt_desktop, pt)) return kCtlOptDesktop;
        if (point_in(st.rc_opt_startmenu, pt)) return kCtlOptStartMenu;
        if (point_in(st.rc_opt_default_manager, pt)) return kCtlOptDefaultManager;
        if (point_in(st.rc_opt_taskbar, pt)) return kCtlOptTaskbar;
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
        return id == kCtlPrimary;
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
    } else if (st.stage == SetupState::Stage::Idle) {
        if (st.mode == SetupState::Mode::Install) {
            ids.push_back(kCtlOptDesktop);
            ids.push_back(kCtlOptStartMenu);
            ids.push_back(kCtlOptDefaultManager);
            ids.push_back(kCtlOptTaskbar);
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

void do_install_ui(SetupState& st)
{
    st.stage = SetupState::Stage::Busy;
    st.status = L"Installing...";
    st.status_error = false;
    st.pressed_control = kCtlNone;
    st.hover_control = kCtlNone;
    st.focus_control = kCtlNone;
    InvalidateRect(st.hwnd, nullptr, FALSE);
    UpdateWindow(st.hwnd);
    InstallChoices c;
    c.desktop = st.opt_desktop;
    c.startmenu = st.opt_start_menu;
    c.default_manager = st.opt_default_manager;
    c.taskbar = st.opt_taskbar;
    c.launch = st.opt_launch;
    std::wstring status;
    bool error = false;
    const int rc = do_install_core(st.opt, c, status, error);
    st.install_ok = rc == 0;
    st.stage = SetupState::Stage::Done;
    st.status = status;
    st.status_error = error;
    st.exit_code = rc;
    InvalidateRect(st.hwnd, nullptr, FALSE);
}

void do_uninstall_ui(SetupState& st)
{
    st.stage = SetupState::Stage::Busy;
    st.status = L"Uninstalling...";
    st.status_error = false;
    st.pressed_control = kCtlNone;
    st.hover_control = kCtlNone;
    st.focus_control = kCtlNone;
    InvalidateRect(st.hwnd, nullptr, FALSE);
    UpdateWindow(st.hwnd);
    std::wstring status;
    bool error = false;
    const int rc = do_uninstall_core(st.opt, status, error);
    st.stage = SetupState::Stage::Done;
    st.status = status;
    st.status_error = error;
    st.exit_code = rc;
    InvalidateRect(st.hwnd, nullptr, FALSE);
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
    case kCtlOptTaskbar:
        st.opt_taskbar = !st.opt_taskbar;
        InvalidateRect(st.hwnd, nullptr, FALSE);
        break;
    case kCtlOptLaunch:
        st.opt_launch = !st.opt_launch;
        InvalidateRect(st.hwnd, nullptr, FALSE);
        break;
    case kCtlPrimary:
        if (st.mode == SetupState::Mode::Uninstall)
            do_uninstall_ui(st);
        else
            do_install_ui(st);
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
                if (focus == kCtlPrimary || wparam == VK_RETURN)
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
        if (st->stage == SetupState::Stage::Idle)
            st->exit_code = 1;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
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
        const InstallChoices choices = resolve_choices(options, detected);
        st->opt_desktop = choices.desktop;
        st->opt_start_menu = choices.startmenu;
        st->opt_default_manager = choices.default_manager;
        st->opt_taskbar = choices.taskbar;
        st->opt_launch = choices.launch;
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

    const int cw = st->s(560), ch = st->s(472);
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
    if (launch)
        launch_installed_app(launch_exe);
    return rc;
}
