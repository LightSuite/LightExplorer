#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace platform {

// Reads the current user's Taskband "Favorites" cache blob from HKCU.
std::vector<uint8_t> read_taskband_favorites_blob();
// True when our pinned taskbar shortcut exists in the user's pinned TaskBar folder.
bool pinned_taskbar_shortcut_exists();
// True when the process/installer should use the explicit AppUserModelID
// (Light.LightExplorer); false when a legacy cached pin requires the system implicit identity.
bool use_explicit_taskbar_aumid();

// Outcome of taking over / restoring the taskbar Explorer icon.
struct TaskbarPinResult {
    bool ok = false;              // taskbar Explorer icon now launches LightExplorer (or restored)
    bool hijacked_explorer = false;  // rewrote the existing File Explorer.lnk pin in place
    bool repaired_explorer = false;  // recreated a missing File Explorer.lnk referenced by the cache
    bool own_pin = false;         // LightExplorer.lnk pin exists / was refreshed
    bool manual_needed = false;   // Windows blocked programmatic pinning: user must pin manually
    std::wstring message;         // user-facing status / fallback instructions
};

// Makes the taskbar's File Explorer icon launch LightExplorer. On Windows 11 the supported way
// is to rewrite the existing pinned File Explorer.lnk in place (keeping its Taskband identity)
// and run the app with the Explorer pin AppUserModelID; programmatic new pins are blocked, so
// fall back to creating LightExplorer.lnk + clear manual instructions and never corrupt the
// user's other pins or Taskband cache. The original File Explorer.lnk is backed up once.
TaskbarPinResult apply_explorer_taskbar_pin(const std::wstring& app_exe,
                                            const std::wstring& shortcut_hint = {});

// Restores the pre-install taskbar state (original File Explorer.lnk from backup, or a stock
// Explorer shortcut when the original was lost) and optionally unpins LightExplorer.lnk.
void restore_explorer_taskbar_pin(const std::wstring& app_exe, bool uninstall);

}  // namespace platform
