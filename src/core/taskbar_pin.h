#pragma once

#include <cstdint>
#include <vector>

namespace core {

// Identity of the built-in File Explorer taskbar pin and the shortcut argument that marks a
// LightExplorer process launched by the hijacked Explorer pin.
constexpr wchar_t kExplorerPinAumid[] = L"Microsoft.Windows.Explorer";
constexpr wchar_t kExplorerPinFlag[] = L"--explorer-pin";

// Windows caches each pinned taskbar item (including its AppUserModelID) in the Taskband
// "Favorites" blob. Pins created before LightExplorer declared an explicit AppUserModelID were
// cached without one; rewriting the pinned .lnk in place never refreshes that cache and Windows
// 11 refuses programmatic re-pinning (the taskbarpin verb is a no-op), so an explicit process
// AUMID stays ungrouped from a legacy pin (duplicate/stale icon, no click-to-minimize).
//
// When the existing pinned shortcut's cached entry has no explicit AUMID, the app must run with
// the system-assigned implicit identity (derived from its stable installed exe path) so it
// groups with that pin. Otherwise (correct explicit pin or no active pin) explicit AUMID mode
// stays in effect. The installer uses the same decision for shortcut properties.
bool taskbar_pin_uses_explicit_aumid(const std::vector<uint8_t>& favorites_blob,
                                     bool pinned_shortcut_exists);

// Case-insensitive UTF-16 search inside the Taskband "Favorites" binary cache.
bool taskbar_favorites_contains(const std::vector<uint8_t>& favorites_blob, const wchar_t* name);
bool taskbar_favorites_has_explorer_pin(const std::vector<uint8_t>& favorites_blob);
bool taskbar_favorites_has_own_pin(const std::vector<uint8_t>& favorites_blob);

// How the installer/app takes over the taskbar Explorer pin. Windows 11 refuses programmatic
// pinning, so the reliable clean-profile path rewrites the existing File Explorer.lnk pin in
// place (keeping its Taskband identity) instead of creating a new pin.
enum class TaskbarPinMode {
    None = 0,
    HijackExplorer,  // File Explorer.lnk exists: back it up and rewrite it to launch LightExplorer
    RepairExplorer,  // cache still has File Explorer.lnk but the file is missing (old installs)
    RefreshOwn,      // existing LightExplorer.lnk pin: refresh target/args/AUMID mode
    CreateOwn,       // no pin at all: create LightExplorer.lnk and try the shell pin verb
};

struct TaskbarPinSnapshot {
    bool explorer_pin_file = false;
    bool explorer_backup = false;
    bool explorer_in_favorites = false;
    bool own_pin_file = false;
    bool own_owned = false;
};

TaskbarPinMode plan_taskbar_pin(const TaskbarPinSnapshot& snapshot);

// Restore plan used when disabling the default manager / uninstalling: restore the original
// File Explorer.lnk from backup, recreate a stock Explorer shortcut when the original was
// synthesized, and unpin/remove our own pin when we own it (or always on uninstall).
struct TaskbarRestoreSnapshot {
    bool backup_file = false;
    bool synthesized_explorer = false;
    bool own_owned = false;
    bool own_pin_file = false;
    bool uninstall = false;
};

struct TaskbarRestorePlan {
    bool restore_explorer_from_backup = false;
    bool recreate_explorer_pin = false;
    bool remove_own_pin = false;
    bool delete_backup = false;
};

TaskbarRestorePlan plan_taskbar_restore(const TaskbarRestoreSnapshot& snapshot);

}  // namespace core
