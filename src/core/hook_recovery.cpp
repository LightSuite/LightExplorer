#include "core/hook_recovery.h"

#include <cwchar>
#include <cwctype>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "core/model.h"

namespace core {

void hook_health_record_success(HookHealth& h, uint64_t now_ms)
{
    if (!h.enabled)
        return;
    h.consecutive_successes++;
    h.last_success_ms = now_ms;
    h.total_successes++;
    h.consecutive_failures = 0;
    if (h.consecutive_successes >= kHookSuccessesToClear) {
        h.failures_in_window = 0;
        h.window_start_ms = 0;
    }
}

void hook_health_record_failure(HookHealth& h, uint64_t now_ms, const std::wstring& reason)
{
    if (!h.enabled)
        return;
    if (h.failures_in_window == 0 || now_ms - h.window_start_ms > kHookFailureWindowMs) {
        h.failures_in_window = 0;
        h.consecutive_failures = 0;
        h.window_start_ms = now_ms;
    }
    h.consecutive_failures++;
    h.failures_in_window++;
    h.consecutive_successes = 0;
    h.last_failure_ms = now_ms;
    h.total_failures++;
    if (!reason.empty())
        h.disabled_reason = reason;  // last failure reason; used if disable triggers
}

bool hook_health_should_disable(const HookHealth& h, uint64_t now_ms)
{
    if (!h.enabled)
        return false;
    if (h.failures_in_window >= kHookCrashLoopThreshold)
        return true;
    return h.consecutive_failures >= kHookCrashLoopThreshold &&
           (h.last_failure_ms == 0 || now_ms - h.last_failure_ms <= kHookFailureWindowMs);
}

bool hook_health_disable(HookHealth& h, uint64_t now_ms, const std::wstring& reason)
{
    if (!h.enabled)
        return false;
    h.enabled = false;
    h.disabled_at_ms = now_ms;
    if (!reason.empty())
        h.disabled_reason = reason;
    return true;
}

void hook_health_reset(HookHealth& h)
{
    h = HookHealth{};
}

bool hook_health_apply_event(HookHealth& h, const std::wstring& line, uint64_t now_ms)
{
    const HookEvent ev = hook_event_parse(line);
    if (!ev.valid || !h.enabled)
        return false;
    if (ev.success) {
        const int before_f = h.failures_in_window;
        const int before_s = h.consecutive_successes;
        hook_health_record_success(h, now_ms);
        return before_f != h.failures_in_window || before_s != h.consecutive_successes;
    }
    const int before = h.failures_in_window;
    hook_health_record_failure(h, now_ms, ev.reason);
    return before != h.failures_in_window || h.consecutive_failures == kHookCrashLoopThreshold;
}

bool hook_health_picker_exited_early(const HookHealth& h)
{
    return h.enabled && h.consecutive_failures > 0;
}

std::wstring hook_health_serialize(const HookHealth& h)
{
    std::wstring out;
    out.push_back(static_cast<wchar_t>(0xFEFF));
    out += L"version=1\r\n";
    out += std::wstring(L"enabled=") + (h.enabled ? L"1" : L"0") + L"\r\n";
    out += L"consecutive_failures=" + std::to_wstring(h.consecutive_failures) + L"\r\n";
    out += L"failures_in_window=" + std::to_wstring(h.failures_in_window) + L"\r\n";
    out += L"consecutive_successes=" + std::to_wstring(h.consecutive_successes) + L"\r\n";
    out += L"window_start_ms=" + std::to_wstring(h.window_start_ms) + L"\r\n";
    out += L"last_failure_ms=" + std::to_wstring(h.last_failure_ms) + L"\r\n";
    out += L"last_success_ms=" + std::to_wstring(h.last_success_ms) + L"\r\n";
    out += L"total_failures=" + std::to_wstring(h.total_failures) + L"\r\n";
    out += L"total_successes=" + std::to_wstring(h.total_successes) + L"\r\n";
    out += L"disabled_at_ms=" + std::to_wstring(h.disabled_at_ms) + L"\r\n";
    out += L"disabled_reason=" + h.disabled_reason + L"\r\n";
    return out;
}

HookHealth hook_health_parse(const std::wstring& text)
{
    HookHealth h;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring::npos)
            end = text.size();
        std::wstring line = text.substr(start, end - start);
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        if (!line.empty() && line[0] == static_cast<wchar_t>(0xFEFF))
            line.erase(line.begin());
        const size_t eq = line.find(L'=');
        if (eq != std::wstring::npos) {
            const std::wstring key = line.substr(0, eq);
            const std::wstring value = line.substr(eq + 1);
            auto num = [&]() { return static_cast<uint64_t>(_wtoi64(value.c_str())); };
            if (key == L"enabled") h.enabled = value == L"1";
            else if (key == L"consecutive_failures") h.consecutive_failures = static_cast<int>(num());
            else if (key == L"failures_in_window") h.failures_in_window = static_cast<int>(num());
            else if (key == L"consecutive_successes") h.consecutive_successes = static_cast<int>(num());
            else if (key == L"window_start_ms") h.window_start_ms = num();
            else if (key == L"last_failure_ms") h.last_failure_ms = num();
            else if (key == L"last_success_ms") h.last_success_ms = num();
            else if (key == L"total_failures") h.total_failures = num();
            else if (key == L"total_successes") h.total_successes = num();
            else if (key == L"disabled_at_ms") h.disabled_at_ms = num();
            else if (key == L"disabled_reason") h.disabled_reason = value;
        }
        if (end == text.size())
            break;
        start = end + 1;
    }
    return h;
}

std::wstring hook_event_line(bool success, uint64_t tick_ms, const std::wstring& reason)
{
    if (success)
        return L"OK " + std::to_wstring(tick_ms);
    std::wstring line = L"FAIL " + std::to_wstring(tick_ms);
    if (!reason.empty())
        line += L" " + reason;
    return line;
}

HookEvent hook_event_parse(const std::wstring& raw)
{
    HookEvent ev;
    std::wstring line = trim(raw);
    if (line.empty())
        return ev;
    if (line.rfind(L"OK", 0) == 0 && (line.size() == 2 || line[2] == L' ')) {
        ev.valid = true;
        ev.success = true;
        ev.tick_ms = line.size() > 3 ? static_cast<uint64_t>(_wtoi64(line.c_str() + 3)) : 0;
        return ev;
    }
    if (line.rfind(L"FAIL", 0) == 0 && (line.size() == 4 || line[4] == L' ')) {
        ev.valid = true;
        ev.success = false;
        size_t pos = 5;
        size_t next = line.find(L' ', pos);
        const std::wstring tick = (next == std::wstring::npos) ? line.substr(pos) : line.substr(pos, next - pos);
        ev.tick_ms = static_cast<uint64_t>(_wtoi64(tick.c_str()));
        if (next != std::wstring::npos)
            ev.reason = trim(line.substr(next + 1));
        return ev;
    }
    return ev;
}

bool hook_name_in_list(const std::wstring& name, const std::wstring& list)
{
    if (name.empty() || list.empty())
        return false;
    const std::wstring target = to_lower(trim(name));
    size_t start = 0;
    while (start <= list.size()) {
        size_t end = list.find_first_of(L",;", start);
        if (end == std::wstring::npos)
            end = list.size();
        const std::wstring item = to_lower(trim(list.substr(start, end - start)));
        if (!item.empty() && item == target)
            return true;
        if (end == list.size())
            break;
        start = end + 1;
    }
    return false;
}

HookPolicyDecision hook_target_decision(const HookPolicyInput& in)
{
    HookPolicyDecision d;
    const std::wstring name = to_lower(trim(in.image_name));
    const std::wstring path = to_lower(in.image_path);
    if (name.empty()) {
        d.reason = L"no_image_name";
        return d;
    }
    if (in.elevated) {
        d.reason = L"elevated";
        return d;
    }
    // DEV host: a global hook is installed only for the explicit allowlist file targets, so no
    // other running application on the machine is modified during development/testing.
    if (in.dev_test_mode) {
        if (hook_name_in_list(name, in.dev_allow_list)) {
            d.inject = true;
            d.reason = L"dev_allowlist";
        } else {
            d.reason = L"dev_allowlist";
        }
        return d;
    }
    // Our own family and the Windows shell itself never get the hook.
    static const wchar_t* const kDenyNames[] = {
        L"lightexplorer.exe", L"lightexplorer-dev.exe", L"lightexplorersetup.exe",
        L"lightexplorerhookhost.exe", L"lightexplorerhookhost-dev.exe",
        L"lightexplorerrender.exe", L"lightexplorer-tests.exe", L"lightexplorerbench.exe",
        L"lightexplorertesttarget.exe",
        L"explorer.exe", L"csrss.exe", L"wininit.exe", L"winlogon.exe", L"services.exe",
        L"lsass.exe", L"smss.exe", L"dwm.exe", L"fontdrvhost.exe", L"sihost.exe", L"ctfmon.exe",
        L"searchhost.exe", L"startmenuexperiencehost.exe", L"shellexperiencehost.exe",
        L"applicationframehost.exe", L"runtimebroker.exe", L"svchost.exe", L"consent.exe",
        L"lockapp.exe", L"logonui.exe", L"securityhealthservice.exe", L"securityhealthsystray.exe",
        L"msmpeng.exe", L"registry", L"taskhostw.exe", L"wmiprvse.exe", L"spoolsv.exe",
        L"audiodg.exe", L"smartscreen.exe", L"backgroundtaskhost.exe", L"systemsettings.exe",
    };
    for (const wchar_t* deny : kDenyNames) {
        if (name == deny) {
            d.reason = L"denylist";
            return d;
        }
    }
    // System directories are excluded except the classic Notepad/Paint/Write peers so a
    // Windows 11 Notepad launch (packaged WindowsApps or system32 stub) still gets the picker.
    static const wchar_t* const kSystemAllow[] = {
        L"notepad.exe", L"mspaint.exe", L"write.exe",
    };
    bool system_allowed = false;
    for (const wchar_t* allow : kSystemAllow) {
        if (name == allow) {
            system_allowed = true;
            break;
        }
    }
    if (!path.empty() && !system_allowed) {
        static const wchar_t* const kDenyPathParts[] = {
            L"\\windows\\system32\\", L"\\windows\\syswow64\\", L"\\windows\\winsxs\\",
            L"\\windows\\servicing\\", L"\\windows\\systemapps\\",
        };
        for (const wchar_t* part : kDenyPathParts) {
            if (path.find(part) != std::wstring::npos) {
                d.reason = L"system_directory";
                return d;
            }
        }
    }
    if (in.dev_test_mode) {
        if (!hook_name_in_list(name, in.dev_allow_list)) {
            d.reason = L"dev_allowlist";
            return d;
        }
    }
    d.inject = true;
    d.reason = L"allowed";
    return d;
}

std::wstring hook_default_local_app_data()
{
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf))
        return L"";
    return std::wstring(buf, n);
}

HookPaths hook_paths(bool dev, const std::wstring& local_app_data)
{
    HookPaths p;
    p.dev = dev;
    const std::wstring local = local_app_data.empty() ? hook_default_local_app_data() : local_app_data;
    const std::wstring leaf = dev ? L"LightExplorer-DEV" : L"LightExplorer";
    const std::wstring hook_leaf = dev ? L"LightExplorerHookHost-DEV" : L"LightExplorerHookHost";
    p.registry_key = std::wstring(L"Software\\") + leaf + L"\\Hook";
    p.run_key = dev ? L"" : L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    p.run_value = hook_leaf;
    p.state_dir = local + L"\\" + leaf + L"\\hook";
    p.state_file = p.state_dir + L"\\health.txt";
    p.events_file = p.state_dir + L"\\events.log";
    p.disabled_file = p.state_dir + L"\\disabled.flag";
    p.dev_allow_file = p.state_dir + L"\\dev_allow.txt";
    p.stop_event = std::wstring(L"Local\\") + hook_leaf + L"Stop";
    return p;
}

}  // namespace core
