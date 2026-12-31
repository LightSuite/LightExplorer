#pragma once

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace platform {

// Native OLE drop target callbacks (client coordinates, logical-independent pixels):
// drag_over returns the effect to show for the cursor (1 copy, 2 move, 0 none).
struct OleDropCallbacks {
    std::function<DWORD(const std::vector<std::wstring>& paths, POINT client_pt,
                        DWORD allowed_effects, bool ctrl, bool shift)>
        drag_over;
    std::function<bool(const std::vector<std::wstring>& paths, POINT client_pt, DWORD effect)> drop;
    // Incoming right-drag drop (Explorer/Desktop right-button drag): show the in-window
    // Copy here / Move here / Create shortcut here / Cancel (or Pin/Move here for sidebar/bin)
    // menu instead of acting immediately. Effect stays DROPEFFECT_NONE; the chosen menu command
    // performs the operation later.
    std::function<void(const std::vector<std::wstring>& paths, POINT client_pt)> right_drop;
};

bool register_ole_drop_target(HWND hwnd, OleDropCallbacks callbacks);
void unregister_ole_drop_target(HWND hwnd);

}  // namespace platform
