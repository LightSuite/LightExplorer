#include "hook/hook_integration.h"

#include <cwchar>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include "app_version.h"
#include "core/hook_recovery.h"
#include "core/model.h"
#include "core/picker_protocol.h"

namespace hook {

namespace {

std::wstring join(const std::wstring& a, const std::wstring& b)
{
    if (a.empty())
        return b;
    if (a.back() == L'\\')
        return a + b;
    return a + L"\\" + b;
}

bool file_exists(const std::wstring& path)
{
    return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring exe_dir()
{
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0)
        return L"";
    std::wstring path(buf, n);
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"" : path.substr(0, slash);
}

bool ensure_dir(const std::wstring& path)
{
    if (path.empty())
        return false;
    if (file_exists(path))
        return true;
    SHCreateDirectoryExW(nullptr, path.c_str(), nullptr);
    return file_exists(path);
}

std::wstring health_state_path(bool dev)
{
    return core::hook_paths(dev).state_file;
}

void write_health_disabled(bool dev, const std::wstring& reason)
{
    core::HookPaths paths = core::hook_paths(dev);
    ensure_dir(paths.state_dir);
    core::HookHealth health;
    health.enabled = false;
    health.disabled_at_ms = GetTickCount64();
    health.disabled_reason = reason;
    core::write_picker_text_file(paths.state_file, core::hook_health_serialize(health));
}

}  // namespace

std::wstring read_string(bool dev, const wchar_t* name)
{
    const core::HookPaths paths = core::hook_paths(dev);
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, paths.registry_key.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS)
        return L"";
    DWORD type = 0;
    DWORD bytes = 0;
    std::wstring out;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) == ERROR_SUCCESS && type == REG_SZ &&
        bytes >= sizeof(wchar_t) && bytes <= 64 * 1024) {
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

unsigned long read_dword(bool dev, const wchar_t* name)
{
    const core::HookPaths paths = core::hook_paths(dev);
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, paths.registry_key.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS)
        return 0;
    DWORD type = 0, value = 0, bytes = sizeof(value);
    const LONG rc = RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &bytes);
    RegCloseKey(key);
    return (rc == ERROR_SUCCESS && type == REG_DWORD) ? value : 0;
}

bool write_string(bool dev, const wchar_t* name, const std::wstring& value)
{
    const core::HookPaths paths = core::hook_paths(dev);
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, paths.registry_key.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                        &key, nullptr) != ERROR_SUCCESS)
        return false;
    const DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    const LONG rc = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), bytes);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

bool write_dword(bool dev, const wchar_t* name, unsigned long value)
{
    const core::HookPaths paths = core::hook_paths(dev);
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, paths.registry_key.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                        &key, nullptr) != ERROR_SUCCESS)
        return false;
    const DWORD dw = static_cast<DWORD>(value);
    const LONG rc = RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&dw), sizeof(dw));
    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

void remove_run_value(bool dev)
{
    const core::HookPaths paths = core::hook_paths(dev);
    if (paths.run_key.empty())
        return;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, paths.run_key.c_str(), 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, paths.run_value.c_str());
        RegCloseKey(key);
    }
}

bool find_hook_dll(const std::wstring& app_dir, std::wstring& out_path)
{
    // Prefer the versioned install-time copy so updates never fight a DLL already mapped into
    // running third-party processes.
    const std::wstring versioned = join(app_dir, std::wstring(L"LightExplorerHook-") +
                                                    LIGHTEXPLORER_VERSION_WIDE + L".dll");
    if (file_exists(versioned)) {
        out_path = versioned;
        return true;
    }
    const std::wstring plain = join(app_dir, L"LightExplorerHook.dll");
    if (file_exists(plain)) {
        out_path = plain;
        return true;
    }
    out_path.clear();
    return false;
}

bool find_hook_host(const std::wstring& app_dir, bool dev, std::wstring& out_path)
{
    if (dev) {
        const std::wstring dev_host = join(app_dir, L"LightExplorerHookHost-DEV.exe");
        if (file_exists(dev_host)) {
            out_path = dev_host;
            return true;
        }
    }
    const std::wstring host = join(app_dir, L"LightExplorerHookHost.exe");
    if (file_exists(host)) {
        out_path = host;
        return true;
    }
    out_path.clear();
    return false;
}

bool is_enabled(bool dev)
{
    return read_dword(dev, L"Enabled") != 0 && !read_string(dev, L"DllPath").empty();
}

bool is_host_running(bool dev, unsigned long* pid_out)
{
    const unsigned long pid = read_dword(dev, L"HostPid");
    if (pid_out)
        *pid_out = pid;
    if (pid == 0)
        return false;
    HANDLE proc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc)
        return false;
    const DWORD wait = WaitForSingleObject(proc, 0);
    CloseHandle(proc);
    return wait == WAIT_TIMEOUT;
}

void stop_host(bool dev)
{
    const core::HookPaths paths = core::hook_paths(dev);
    // Signal the host's stop event first so it can unhook cleanly.
    if (HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, paths.stop_event.c_str())) {
        SetEvent(ev);
        CloseHandle(ev);
    }
    unsigned long pid = 0;
    if (!is_host_running(dev, &pid))
        return;
    HANDLE proc = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc)
        return;
    if (WaitForSingleObject(proc, 2500) == WAIT_TIMEOUT) {
        TerminateProcess(proc, 0);
        WaitForSingleObject(proc, 1000);
    }
    CloseHandle(proc);
    write_dword(dev, L"HostPid", 0);
}

void write_disabled_flag(bool dev, const std::wstring& reason)
{
    const core::HookPaths paths = core::hook_paths(dev);
    ensure_dir(paths.state_dir);
    core::write_picker_text_file(paths.disabled_file, L"\uFEFF" + (reason.empty() ? L"disabled" : reason) + L"\r\n");
}

void clear_disabled_flag(bool dev)
{
    const core::HookPaths paths = core::hook_paths(dev);
    DeleteFileW(paths.disabled_file.c_str());
}

void reset_health_state(bool dev)
{
    const core::HookPaths paths = core::hook_paths(dev);
    ensure_dir(paths.state_dir);
    DeleteFileW(paths.events_file.c_str());
    core::write_picker_text_file(paths.state_file, core::hook_health_serialize(core::HookHealth{}));
}

IntegrationResult enable_integration(bool dev, const std::wstring& app_dir, bool launch_host,
                                     const std::wstring& dev_allow)
{
    IntegrationResult r;
    const std::wstring dir = app_dir.empty() ? exe_dir() : app_dir;
    const std::wstring exe = join(dir, dev ? L"LightExplorer-DEV.exe" : L"LightExplorer.exe");
    std::wstring dll, host;
    if (!file_exists(exe)) {
        r.exit_code = 2;
        r.error = true;
        r.message = L"LightExplorer executable not found next to the hook files: " + exe;
        return r;
    }
    if (!find_hook_dll(dir, dll)) {
        r.exit_code = 2;
        r.error = true;
        r.message = L"LightExplorerHook DLL is missing in " + dir;
        return r;
    }
    if (!find_hook_host(dir, dev, host)) {
        r.exit_code = 2;
        r.error = true;
        r.message = L"LightExplorerHookHost.exe is missing in " + dir;
        return r;
    }
    const core::HookPaths paths = core::hook_paths(dev);
    if (!ensure_dir(paths.state_dir)) {
        r.exit_code = 2;
        r.error = true;
        r.message = L"Could not create hook state folder: " + paths.state_dir;
        return r;
    }
    clear_disabled_flag(dev);
    reset_health_state(dev);
    bool writes_ok = true;
    writes_ok = write_string(dev, L"ExePath", exe) && writes_ok;
    writes_ok = write_string(dev, L"ExeArgs", dev ? L"--dev" : L"") && writes_ok;
    writes_ok = write_string(dev, L"DllPath", dll) && writes_ok;
    writes_ok = write_string(dev, L"HostPath", host) && writes_ok;
    writes_ok = write_string(dev, L"DataDir", paths.state_dir) && writes_ok;
    writes_ok = write_dword(dev, L"Enabled", 1) && writes_ok;
    writes_ok = write_dword(dev, L"DevTest", dev ? 1 : 0) && writes_ok;
    writes_ok = write_dword(dev, L"HostPid", 0) && writes_ok;
    if (dev)
        writes_ok = write_string(dev, L"DevAllow", dev_allow) && writes_ok;
    else
        remove_run_value(true);
    if (!writes_ok) {
        r.exit_code = 2;
        r.error = true;
        r.message = L"Could not write the file-dialog hook configuration.";
        return r;
    }

    if (dev) {
        r.exit_code = 0;
        r.message = L"File-dialog hook configured in the DEV sandbox (no global autostart, no host "
                    L"launched). Run LightExplorerHookHost.exe --dev for a controlled test.";
        return r;
    }
    // Production: per-user autostart + launch the hook host now.
    HKEY run = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, paths.run_key.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &run,
                        nullptr) != ERROR_SUCCESS) {
        r.exit_code = 2;
        r.error = true;
        r.message = L"Could not register the file-dialog hook autostart.";
        return r;
    }
    const std::wstring cmd = L"\"" + host + L"\" --hook-host";
    const LONG run_rc = RegSetValueExW(run, paths.run_value.c_str(), 0, REG_SZ,
                                       reinterpret_cast<const BYTE*>(cmd.c_str()),
                                       static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(run);
    if (run_rc != ERROR_SUCCESS) {
        r.exit_code = 2;
        r.error = true;
        r.message = L"Could not register the file-dialog hook autostart.";
        return r;
    }
    if (launch_host) {
        std::wstring cmd = L"\"" + host + L"\" --hook-host";
        std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
        mutable_cmd.push_back(L'\0');
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(host.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        } else {
            r.exit_code = 2;
            r.error = true;
            r.message = L"Hook was registered but LightExplorerHookHost.exe could not be started.";
            return r;
        }
    }
    r.exit_code = 0;
    r.message = L"File-dialog hook enabled (VSCode/Notepad and other allowed apps use the "
                L"LightExplorer picker; recovery fail-open is active).";
    return r;
}

IntegrationResult disable_integration(bool dev, bool remove_registry)
{
    IntegrationResult r;
    // Fail-closed for the hook: flag first so already-injected processes immediately fall back
    // to the native Windows dialog while the host unregisters.
    write_disabled_flag(dev, L"disabled_by_user");
    stop_host(dev);
    remove_run_value(dev);
    if (!remove_registry) {
        write_dword(dev, L"Enabled", 0);
        write_dword(dev, L"HostPid", 0);
    } else {
        const core::HookPaths paths = core::hook_paths(dev);
        RegDeleteTreeW(HKEY_CURRENT_USER, paths.registry_key.c_str());
    }
    write_health_disabled(dev, L"disabled_by_user");
    r.exit_code = 0;
    r.message = dev ? L"DEV file-dialog hook sandbox disabled." : L"File-dialog hook disabled; native Windows dialogs restored.";
    return r;
}

IntegrationResult status_integration(bool dev)
{
    IntegrationResult r;
    const core::HookPaths paths = core::hook_paths(dev);
    const bool enabled = is_enabled(dev);
    unsigned long pid = 0;
    const bool running = is_host_running(dev, &pid);
    const bool blocked = file_exists(paths.disabled_file);
    const std::wstring exe = read_string(dev, L"ExePath");
    const std::wstring dll = read_string(dev, L"DllPath");
    r.exit_code = 0;
    r.message = std::wstring(L"hook: enabled=") + (enabled ? L"1" : L"0") +
                L" host_running=" + (running ? L"1" : L"0") +
                L" pid=" + std::to_wstring(running ? pid : 0) +
                L" disabled_flag=" + (blocked ? L"1" : L"0") +
                (exe.empty() ? L"" : L" exe=" + exe) +
                (dll.empty() ? L"" : L" dll=" + dll);
    return r;
}

}  // namespace hook
