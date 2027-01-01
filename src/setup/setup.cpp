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
#include <tlhelp32.h>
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
    kCtlOptDesktop = 10,
    kCtlOptStartMenu = 11,
    kCtlOptLaunch = 12,
    kCtlOptDefaultManager = 13,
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

std::wstring pinned_taskbar_dir()
{
    const std::wstring appdata = env_path(L"APPDATA");
    if (appdata.empty())
        return std::wstring();
    return join(appdata, L"Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar");
}

// Delete a file now; if it is still mapped by a running app/Explorer, schedule removal at
// reboot so uninstall/update never leaves our hook binaries behind permanently.
bool delete_file_or_schedule(const std::wstring& path)
{
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
        return true;
    if (DeleteFileW(path.c_str()))
        return true;
    return MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT) != FALSE;
}

// Stop LightExplorer (and optionally the hook host) processes belonging to this install dir
// so upgrades/uninstall never fail on a locked exe. DEV builds (LightExplorer-DEV.exe) and
// unrelated apps are never touched.
void stop_install_processes(const std::wstring& dir, bool include_hook_host)
{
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
            const bool is_host = include_hook_host &&
                                 _wcsnicmp(pe.szExeFile, L"LightExplorerHookHost", 21) == 0;
            if (!is_app && !is_host)
                continue;
            if (is_app && !dir_prefix.empty()) {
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
    for (DWORD pid : pids) {
        HANDLE p = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
        if (!p)
            continue;
        TerminateProcess(p, 1);
        WaitForSingleObject(p, 2000);
        CloseHandle(p);
    }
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
    if (find == INVALID_HANDLE_VALUE)
        return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            files.push_back(join(dir, fd.cFileName));
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    if (files.empty())
        return;
    std::wstring cmd = L"cmd.exe /c if not exist \"" + installed_exe + L"\" (";
    for (const auto& f : files)
        cmd += L"del /f /q \"" + f + L"\" 2>nul & ";
    cmd += L"rmdir \"" + dir + L"\" 2>nul)";
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                        0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
        const DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
        RegSetValueExW(key, L"LightExplorerUninstallCleanup", 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(cmd.c_str()), bytes);
        RegCloseKey(key);
    }
}

// Remove obsolete *unversioned* hook binaries from older builds during install. Active
// content-hashed files (LightExplorerHook-<hash>.dll / Host-<hash>.exe / FileHook-<hash>.dll)
// must NOT be scheduled for reboot here: they are the files currently in use/being installed.
void clean_legacy_hook_files(const std::wstring& dir)
{
    if (dir.empty())
        return;
    static const wchar_t* const kPatterns[] = { L"LightExplorerHook.dll", L"LightExplorerHookHost.exe",
                                                L"LightExplorerFileHook.dll",
                                                L"LightExplorerHook_v*.dll",
                                                L"LightExplorerFileHook_v*.dll" };
    for (const wchar_t* pattern : kPatterns) {
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW(join(dir, pattern).c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                delete_file_or_schedule(join(dir, fd.cFileName));
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
}

// Uninstall: remove every hook binary (locked ones scheduled for deletion at reboot).
void clean_all_hook_files(const std::wstring& dir)
{
    if (dir.empty())
        return;
    static const wchar_t* const kPatterns[] = { L"LightExplorerHook*.dll", L"LightExplorerHook*.exe",
                                                L"LightExplorerFileHook*.dll" };
    for (const wchar_t* pattern : kPatterns) {
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW(join(dir, pattern).c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                delete_file_or_schedule(join(dir, fd.cFileName));
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
}

// Keep only the newest hook binary in each family; remove older content-hashed leftovers
// (now unlocked after the explorer/host restart) or schedule them if still mapped.
void clean_older_hook_files(const std::wstring& dir)
{
    if (dir.empty())
        return;
    static const wchar_t* const kPatterns[] = { L"LightExplorerHook*.dll",
                                                L"LightExplorerHookHost*.exe",
                                                L"LightExplorerFileHook*.dll" };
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
            if (i != keep)
                delete_file_or_schedule(entries[i].path);
        }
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
    // Reinstall/update over a running LightExplorer: close only our installed app so the
    // embedded exe can be replaced (never touches DEV or unrelated processes).
    stop_install_processes(o.dir, false);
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
    // Extract the embedded hook binaries (standalone setup works on a fresh PC where no
    // sibling hook files exist) under content-hashed names; fall back to sibling copies for
    // builds that do not embed them.
    {
        bool embedded_ok = true;
        const int r_fdlg = write_embedded_hook(502, L"LightExplorerFileHook", L".dll", o.dir);
        const int r_hook = write_embedded_hook(503, L"LightExplorerHook", L".dll", o.dir);
        const int r_host = write_embedded_hook(504, L"LightExplorerHookHost", L".exe", o.dir);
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

    bool default_manager_ok = false;
    if (file_exists(exe)) {
        auto run_flags = [&](const wchar_t* flag, const std::wstring& args) {
            return run_installed_explorer_flag(exe, flag, args.c_str());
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

    clean_older_hook_files(o.dir);
    // A fresh install cancels any pending uninstall leftover cleanup from a previous removal.
    reg_delete_value(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                     L"LightExplorerUninstallCleanup");
    console_line(L"SETUP_OK installed=" + exe);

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
    // restore from the integration backup if the exe is already missing/locked). Close our
    // installed app + hook host first so nothing stays locked and no hooks keep running.
    const std::wstring installed_exe = join(dir, L"LightExplorer.exe");
    platform::restore_explorer_taskbar_pin(installed_exe, true);
    stop_install_processes(dir, true);
    run_installed_explorer_flag(installed_exe, L"--explorer-off");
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
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    clean_all_hook_files(dir);
    delete_file_or_schedule(installed_exe);
    delete_file_or_schedule(join(dir, L"LightExplorer.ico"));
    if (!RemoveDirectoryW(dir.c_str()) && dir_exists(dir))
        schedule_uninstall_leftover_cleanup(dir, installed_exe);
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
    RECT rc_opt_desktop{}, rc_opt_startmenu{}, rc_opt_launch{}, rc_opt_default_manager{};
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
    st.rc_opt_launch = RECT{};
    st.rc_opt_default_manager = RECT{};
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
    if (st.stage == SetupState::Stage::Done)
        return point_in(st.rc_primary, pt) ? kCtlPrimary : kCtlNone;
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
    InstallChoices c = st.base_choices;
    c.desktop = st.opt_desktop;
    c.startmenu = st.opt_start_menu;
    c.launch = st.opt_launch;
    c.apply_default_manager = st.opt_default_manager;
    c.default_manager = st.opt_default_manager;
    if (st.opt_default_manager && !c.folder_verb)
        c.folder_verb = true;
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
