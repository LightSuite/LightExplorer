#pragma once

#include <cstdint>

namespace core {

// Shared popup-menu timing (in-app menus and the desktop context menu host).
// Hovering a submenu row opens/switches after a short dwell; leaving the parent row
// (or entering another row) keeps the open submenu alive for a grace window so the
// pointer can travel diagonally into it or return to its origin row.
inline constexpr uint64_t kSubmenuHoverDelayMs = 150;
inline constexpr uint64_t kSubmenuCloseGraceMs = 200;

// kept_child[k] is true while open submenu k (child of menu k-1) must stay open:
// the pointer is inside it or still on the parent row that opened it.
// Returns the parent level whose open child should close (shallowest first), or -1.
inline int submenu_close_parent_level(int menu_count, const bool* kept_child)
{
    for (int k = 1; k < menu_count; ++k) {
        if (!kept_child[k])
            return k - 1;
    }
    return -1;
}

}  // namespace core
