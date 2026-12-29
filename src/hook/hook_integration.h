#pragma once

#include <string>

// Win32 registration + lifecycle for the global file-dialog hook (HKCU-only, per-user).
// DEV uses an isolated HKCU sandbox key and never writes Run autostart.
namespace hook {

struct IntegrationResult {
    int exit_code = 0;
    std::wstring message;
    bool error = false;
};

// Values stored under HKCU\<core::hook_paths(dev).registry_key>: ExePath, ExeArgs, DllPath,
// HostPath, DataDir, Enabled, DevTest, DevAllow, HostPid.
std::wstring read_string(bool dev, const wchar_t* name);
unsigned long read_dword(bool dev, const wchar_t* name);
bool write_string(bool dev, const wchar_t* name, const std::wstring& value);
bool write_dword(bool dev, const wchar_t* name, unsigned long value);
void remove_run_value(bool dev);

bool find_hook_dll(const std::wstring& app_dir, std::wstring& out_path);
bool find_hook_host(const std::wstring& app_dir, bool dev, std::wstring& out_path);

bool is_enabled(bool dev);
bool is_host_running(bool dev, unsigned long* pid_out = nullptr);
void stop_host(bool dev);
void write_disabled_flag(bool dev, const std::wstring& reason);
void clear_disabled_flag(bool dev);
void reset_health_state(bool dev);

IntegrationResult enable_integration(bool dev, const std::wstring& app_dir, bool launch_host,
                                     const std::wstring& dev_allow = L"");
IntegrationResult disable_integration(bool dev, bool remove_registry);
IntegrationResult status_integration(bool dev);

}  // namespace hook
