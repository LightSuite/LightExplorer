#pragma once

#include <cstdint>
#include <vector>

namespace platform {

// Reads the current user's Taskband "Favorites" cache blob from HKCU.
std::vector<uint8_t> read_taskband_favorites_blob();
// True when our pinned taskbar shortcut exists in the user's pinned TaskBar folder.
bool pinned_taskbar_shortcut_exists();
// True when the process/installer should use the explicit AppUserModelID
// (Light.LightExplorer); false when a legacy cached pin requires the system implicit identity.
bool use_explicit_taskbar_aumid();

}  // namespace platform
