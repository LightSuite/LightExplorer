// LightExplorer per-user setup / uninstaller. Installs into
// %LOCALAPPDATA%\Programs\LightExplorer (no admin required), creates shortcuts, registers
// an optional "Open in LightExplorer" folder context menu in HKCU and an uninstall entry.
// Never changes Windows Explorer's default file manager.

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
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include "app_version.h"
#include "core/explorer_integration.h"
#include "hook/hook_integration.h"

namespace {

struct Options {
    bool uninstall = false;
    bool silent = false;
    bool no_shortcuts = false;
    bool no_launch = false;
    bool no_shell = false;
    bool relaunch = false;
    unsigned long wait_pid = 0;
    std::wstring dir;
};

const wchar_t* kAppName = L"LightExplorer";
const wchar_t* kUninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\LightExplorer";
const wchar_t* kVerbDir = L"Software\\Classes\\Directory\\shell\\LightExplorer";
const wchar_t* kVerbBg = L"Software\\Classes\\Directory\\Background\\shell\\LightExplorer";
const wchar_t* kVerbDrive = L"Software\\Classes\\Drive\\shell\\LightExplorer";
const wchar_t* kDefaultClass = L"LightExplorer.Open";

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

void remove_or_schedule_delete(const std::wstring& path)
{
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
        return;
    if (!DeleteFileW(path.c_str()))
        MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}

bool create_shortcut(const std::wstring& lnk_path, const std::wstring& target, const wchar_t* args = L"",
                     const wchar_t* description = L"LightExplorer")
{
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                reinterpret_cast<void**>(&link))) ||
        !link)
        return false;
    link->SetPath(target.c_str());
    if (args && *args)
        link->SetArguments(args);
    wchar_t dir[MAX_PATH * 4]{};
    wcsncpy(dir, target.c_str(), std::size(dir) - 1);
    wchar_t* slash = wcsrchr(dir, L'\\');
    if (slash) {
        *slash = 0;
        link->SetWorkingDirectory(dir);
    }
    link->SetDescription(description ? description : L"LightExplorer");
    IPersistFile* file = nullptr;
    HRESULT hr = link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file));
    if (SUCCEEDED(hr) && file)
        hr = file->Save(lnk_path.c_str(), TRUE);
    if (file)
        file->Release();
    link->Release();
    return SUCCEEDED(hr);
}

void register_verb(HKEY root, const wchar_t* key, const std::wstring& exe, const wchar_t* arg)
{
    const std::wstring quoted = L"\"" + exe + L"\"";
    reg_set_sz(root, key, nullptr, L"Open in LightExplorer");
    reg_set_sz(root, key, L"Icon", (quoted + L",0").c_str());
    const std::wstring cmd = std::wstring(key) + L"\\command";
    reg_set_sz(root, cmd.c_str(), nullptr, (quoted + L" " + arg).c_str());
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
            else if (arg == L"--silent" || arg == L"--yes") o.silent = true;
            else if (arg == L"--no-shortcuts") o.no_shortcuts = true;
            else if (arg == L"--no-launch") o.no_launch = true;
            else if (arg == L"--no-shell") o.no_shell = true;
            else if (arg == L"--relaunch") o.relaunch = true;
            else if (arg == L"--wait-pid" && i + 1 < argc) o.wait_pid = wcstoul(argv[++i], nullptr, 10);
            else if (arg == L"--dir" && i + 1 < argc) o.dir = argv[++i];
        }
        LocalFree(argv);
    }
    return o;
}

int do_install(Options& o)
{
    const std::wstring local = env_path(L"LOCALAPPDATA");
    if (o.dir.empty())
        o.dir = join(join(local, L"Programs"), kAppName);
    const std::wstring appdata = env_path(L"APPDATA");
    const std::wstring profile = env_path(L"USERPROFILE");
    const std::wstring exe = join(o.dir, L"LightExplorer.exe");
    if (!o.silent) {
        const std::wstring prompt = L"Install LightExplorer " LIGHTEXPLORER_VERSION_WIDE L" to:\n\n" + o.dir +
                                    L"\n\nThis is a per-user installation (no administrator rights).";
        if (MessageBoxW(nullptr, prompt.c_str(), L"LightExplorer Setup", MB_ICONQUESTION | MB_YESNO) != IDYES)
            return 1;
    }
    if (o.wait_pid != 0) {
        // Update flow: wait for the running instance to exit and release the exe lock.
        HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, o.wait_pid);
        if (proc) {
            WaitForSingleObject(proc, 20000);
            CloseHandle(proc);
        }
    }
    if (SHCreateDirectoryExW(nullptr, o.dir.c_str(), nullptr) != ERROR_SUCCESS &&
        GetFileAttributesW(o.dir.c_str()) == INVALID_FILE_ATTRIBUTES) {
        if (!o.silent)
            MessageBoxW(nullptr, L"Could not create the installation folder.", L"LightExplorer Setup", MB_ICONERROR);
        return 2;
    }
    // Update/install recovery: the running hook host is stopped and the hook is unregistered
    // before any file is replaced; it is re-enabled (with a fresh crash-loop state) afterwards
    // only if it was enabled before. A failure leaves native Windows dialogs intact.
    const bool hook_was_enabled = hook::is_enabled(false);
    if (hook_was_enabled || hook::is_host_running(false, nullptr))
        hook::disable_integration(false, false);
    const std::wstring versioned_dll =
        join(o.dir, std::wstring(L"LightExplorerHook-") + LIGHTEXPLORER_VERSION_WIDE + L".dll");
    bool written = write_embedded_exe(exe);
    if (!written && o.wait_pid != 0) {
        for (int attempt = 0; attempt < 25 && !written; ++attempt) {
            Sleep(200);
            written = write_embedded_exe(exe);
        }
    }
    if (!written) {
        if (!o.silent)
            MessageBoxW(nullptr,
                        L"Could not write LightExplorer.exe. Close any running LightExplorer and try again.",
                        L"LightExplorer Setup", MB_ICONERROR);
        console_line(L"SETUP_FAIL write_exe");
        return 3;
    }
    const std::wstring setup_dir = [&]() {
        const std::wstring me = self_path();
        const size_t slash = me.find_last_of(L"\\/");
        return slash == std::wstring::npos ? std::wstring() : me.substr(0, slash);
    }();
    const std::wstring host_path = join(o.dir, L"LightExplorerHookHost.exe");
    const bool host_written = write_embedded_resource(502, host_path, join(setup_dir, L"build\\LightExplorerHookHost.exe")) ||
                              write_embedded_resource(502, host_path, join(setup_dir, L"LightExplorerHookHost.exe"));
    const bool dll_written = write_embedded_resource(503, versioned_dll, join(setup_dir, L"build\\LightExplorerHook.dll")) ||
                             write_embedded_resource(503, versioned_dll, join(setup_dir, L"LightExplorerHook.dll"));
    if (!host_written || !dll_written) {
        console_line(L"SETUP_WARN hook_files_missing");
    } else if (hook_was_enabled) {
        const hook::IntegrationResult re =
            hook::enable_integration(false, o.dir, true);
        if (re.exit_code != 0)
            console_line(L"SETUP_WARN hook_reenable");
    }
    if (!o.no_shortcuts) {
        if (!appdata.empty()) {
            const std::wstring programs = join(appdata, L"Microsoft\\Windows\\Start Menu\\Programs");
            SHCreateDirectoryExW(nullptr, programs.c_str(), nullptr);
            size_t spec_count = 0;
            const core::ExplorerShortcutSpec* specs = core::explorer_start_menu_shortcuts(spec_count);
            for (size_t i = 0; i < spec_count; ++i)
                create_shortcut(join(programs, specs[i].file_name), exe, specs[i].args, specs[i].description);
        }
        if (!profile.empty()) {
            const std::wstring desktop = join(profile, L"Desktop");
            if (GetFileAttributesW(desktop.c_str()) != INVALID_FILE_ATTRIBUTES)
                create_shortcut(join(desktop, core::explorer_desktop_shortcut_name()), exe);
        }
    }
    if (!o.no_shell) {
        register_verb(HKEY_CURRENT_USER, kVerbDir, exe, L"\"%1\"");
        register_verb(HKEY_CURRENT_USER, kVerbBg, exe, L"\"%V\"");
        register_verb(HKEY_CURRENT_USER, kVerbDrive, exe, L"\"%1\"");
    }
    // Add/Remove Programs entry.
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey);
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"DisplayName", L"LightExplorer");
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion", LIGHTEXPLORER_VERSION_WIDE);
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"Publisher", L"LightExplorer");
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation", o.dir.c_str());
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"DisplayIcon", (L"\"" + exe + L"\",0").c_str());
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"UninstallString", (L"\"" + self_path() + L"\" --uninstall").c_str());
    reg_set_sz(HKEY_CURRENT_USER, kUninstallKey, L"QuietUninstallString", (L"\"" + self_path() + L"\" --uninstall --silent").c_str());
    reg_set_dw(HKEY_CURRENT_USER, kUninstallKey, L"NoModify", 1);
    reg_set_dw(HKEY_CURRENT_USER, kUninstallKey, L"NoRepair", 1);
    reg_set_dw(HKEY_CURRENT_USER, kUninstallKey, L"EstimatedSize", 4096);

    console_line(L"SETUP_OK installed=" + exe);
    if ((!o.no_launch && !o.silent) || o.relaunch) {
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.lpFile = exe.c_str();
        sei.lpVerb = L"open";
        sei.nShow = SW_SHOWNORMAL;
        ShellExecuteExW(&sei);
    }
    if (!o.silent)
        MessageBoxW(nullptr,
                    L"LightExplorer is installed.\n\nTip: use the More (...) menu to add 'Open in LightExplorer' "
                    L"to the folder context menu or make it the default file manager (reversible).",
                    L"LightExplorer Setup", MB_ICONINFORMATION | MB_OK);
    return 0;
}

bool run_installed_explorer_off(const std::wstring& exe)
{
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES)
        return false;
    std::wstring cmd = L"\"" + exe + L"\" --explorer-off --silent";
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

void clean_stale_integration_keys()
{
    // Fallback if the uninstaller cannot run LightExplorer.exe --explorer-off (missing/locked):
    // remove only our own overrides so no folder verb is left pointing at a deleted exe.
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

int do_uninstall(Options& o)
{
    std::wstring dir = o.dir;
    if (dir.empty())
        dir = reg_get_sz(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation");
    if (dir.empty())
        dir = join(join(env_path(L"LOCALAPPDATA"), L"Programs"), kAppName);
    if (!o.silent) {
        const std::wstring prompt = L"Remove LightExplorer and its shortcuts from:\n\n" + dir + L"?\n\n"
                                    L"Your settings in %LOCALAPPDATA%\\LightExplorer are kept.";
        if (MessageBoxW(nullptr, prompt.c_str(), L"LightExplorer Setup", MB_ICONQUESTION | MB_YESNO) != IDYES)
            return 1;
    }
    const std::wstring appdata = env_path(L"APPDATA");
    const std::wstring profile = env_path(L"USERPROFILE");
    if (!appdata.empty()) {
        const std::wstring programs = join(appdata, L"Microsoft\\Windows\\Start Menu\\Programs");
        size_t spec_count = 0;
        const core::ExplorerShortcutSpec* specs = core::explorer_start_menu_shortcuts(spec_count);
        for (size_t i = 0; i < spec_count; ++i)
            DeleteFileW(join(programs, specs[i].file_name).c_str());
    }
    if (!profile.empty())
        DeleteFileW(join(profile, L"Desktop\\" + std::wstring(core::explorer_desktop_shortcut_name())).c_str());

    // Restore the default-file-manager integration before the exe is removed (and clean any
    // stale override if the exe is already missing/locked).
    const std::wstring installed_exe = join(dir, L"LightExplorer.exe");
    run_installed_explorer_off(installed_exe);
    clean_stale_integration_keys();
    // Global file-dialog hook: stop host, remove Run autostart + registry config, fail-open
    // disabled flag, and unregister before removing files (loaded DLL copies scheduled for
    // reboot deletion if still mapped into running apps).
    hook::disable_integration(false, true);
    const std::wstring hook_versioned =
        join(dir, std::wstring(L"LightExplorerHook-") + LIGHTEXPLORER_VERSION_WIDE + L".dll");
    remove_or_schedule_delete(join(dir, L"LightExplorerHookHost.exe"));
    remove_or_schedule_delete(join(dir, L"LightExplorerHook.dll"));
    remove_or_schedule_delete(hook_versioned);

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

    BOOL ok = TRUE;
    const std::wstring exe = join(dir, L"LightExplorer.exe");
    if (GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(exe.c_str()))
        ok = FALSE;
    // If the hook host/DLL are still locked by running apps, deletion was scheduled for reboot;
    // removal of the app keeps going instead of reporting app_running.
    DeleteFileW(join(dir, L"LightExplorer.ico").c_str());
    RemoveDirectoryW(dir.c_str());
    if (!ok) {
        if (!o.silent)
            MessageBoxW(nullptr, L"Close LightExplorer and run the uninstaller again to finish removing the app.",
                        L"LightExplorer Setup", MB_ICONWARNING | MB_OK);
        console_line(L"SETUP_FAIL app_running");
        return 4;
    }
    console_line(L"SETUP_OK uninstalled=1");
    if (!o.silent)
        MessageBoxW(nullptr, L"LightExplorer was removed. Your settings were kept.", L"LightExplorer Setup",
                    MB_ICONINFORMATION | MB_OK);
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    const Options options = parse_args();
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    Options mutable_options = options;
    const int rc = options.uninstall ? do_uninstall(mutable_options) : do_install(mutable_options);
    if (SUCCEEDED(com))
        CoUninitialize();
    return rc;
}
