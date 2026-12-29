#pragma once

#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

// Recovery / health policy for the global file-dialog hook (pure logic; no Win32 UI).
// The hook itself always fails open: any picker error/timeout/missing exe calls the original
// Windows dialog. Failures are appended to an events file; the hook host watchdog folds them
// into HookHealth and, on a crash loop or missing installation, creates the disabled flag,
// removes the autostart entry and unregisters the hook so native Windows Explorer remains.
namespace core {

constexpr int kHookCrashLoopThreshold = 3;                 // failures inside the window
constexpr uint64_t kHookFailureWindowMs = 10 * 60 * 1000;  // 10 minutes
constexpr uint64_t kHookDisabledCooldownMs = 24 * 60 * 60 * 1000;
constexpr int kHookSuccessesToClear = 2;  // consecutive real picker confirmations clear failures

struct HookHealth {
    bool enabled = true;
    int consecutive_failures = 0;
    int failures_in_window = 0;
    int consecutive_successes = 0;
    uint64_t window_start_ms = 0;
    uint64_t last_failure_ms = 0;
    uint64_t last_success_ms = 0;
    uint64_t total_failures = 0;
    uint64_t total_successes = 0;
    uint64_t disabled_at_ms = 0;
    std::wstring disabled_reason;
};

struct HookEvent {
    bool valid = false;
    bool success = false;
    uint64_t tick_ms = 0;  // event timestamp (GetTickCount64 domain of the emitting process)
    std::wstring reason;
};

void hook_health_record_success(HookHealth& health, uint64_t now_ms);
void hook_health_record_failure(HookHealth& health, uint64_t now_ms, const std::wstring& reason);
bool hook_health_should_disable(const HookHealth& health, uint64_t now_ms);
bool hook_health_disable(HookHealth& health, uint64_t now_ms, const std::wstring& reason);
void hook_health_reset(HookHealth& health);
// Applies one event line using the watchdog's own clock (monotonic):
// `OK` or `FAIL <monotonic_ms> <reason>`. Returns true when the health state changed.
bool hook_health_apply_event(HookHealth& health, const std::wstring& line, uint64_t now_ms);
// True when a picker process exited without a valid result before the host saw it.
bool hook_health_picker_exited_early(const HookHealth& health);

std::wstring hook_health_serialize(const HookHealth& health);
HookHealth hook_health_parse(const std::wstring& text);
std::wstring hook_event_line(bool success, uint64_t tick_ms, const std::wstring& reason = {});
HookEvent hook_event_parse(const std::wstring& line);

// ---- target process policy ----
struct HookPolicyInput {
    std::wstring image_name;   // exe file name, e.g. "Code.exe"
    std::wstring image_path;   // full path when known
    bool elevated = false;
    bool app_container = false;      // packaged AppContainer/UWP process (never hooked)
    bool dev_test_mode = false;      // DEV host: only explicitly allowlisted targets
    std::wstring dev_allow_list;     // comma/semicolon separated exe names
};

struct HookPolicyDecision {
    bool inject = false;
    std::wstring reason;
};

HookPolicyDecision hook_target_decision(const HookPolicyInput& input);
bool hook_name_in_list(const std::wstring& name, const std::wstring& list);

// ---- paths / registry layout ----
struct HookPaths {
    bool dev = false;
    std::wstring registry_key;  // HKCU subkey with ExePath/DllPath/HostPath/DataDir
    std::wstring run_key;       // HKCU Run subkey (empty in DEV: never writes global autostart)
    std::wstring run_value;
    std::wstring state_dir;
    std::wstring state_file;
    std::wstring events_file;
    std::wstring disabled_file;
    std::wstring dev_allow_file;
    std::wstring stop_event;
};

HookPaths hook_paths(bool dev, const std::wstring& local_app_data = L"");
std::wstring hook_default_local_app_data();

}  // namespace core
