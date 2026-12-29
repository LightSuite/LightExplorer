#pragma once

#include <cstdint>
#include <vector>

namespace core {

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

}  // namespace core
