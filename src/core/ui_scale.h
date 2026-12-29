#pragma once

namespace core {

// Resolution-aware UI scaling shared by the main window. The layout is
// authored in logical pixels at 96 DPI; resolve_ui_dpi converts the real
// monitor DPI and work area into the effective UI DPI so the interface keeps
// its designed size on 720p notebooks, 1080p, 1440p and 4K instead of looking
// tiny on high-resolution monitors at 100%.
int resolve_ui_dpi(int monitor_dpi, int work_width, int work_height,
                   int logical_width, int logical_height);

}  // namespace core
