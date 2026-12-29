#pragma once

#include "core/model.h"

// Shared logical (96 DPI) geometry for the Explorer shell, matched to the measured
// reference capture (EXPLORER_UI_SPEC.md). Paint, hit-test and layout all read these
// through ExplorerApp::S(); never duplicate them in view code.
namespace ui::metrics {

constexpr int kTabStripH = 40;
constexpr int kTabTop = 8;
constexpr int kTabH = 32;
constexpr int kTabRadius = 8;
constexpr int kTabSlotW = 240;
constexpr int kTabGap = 0;
constexpr int kTabMinW = 96;
constexpr int kTabMaxW = 240;
constexpr int kNewTabOffset = 23;  // "+" center is 23 px right of the last tab edge
constexpr int kNewTabW = 32;
constexpr int kCaptionW = 46;
constexpr int kCaptionH = 32;  // Win11 caption button hit rect, flush to window top/right edges
constexpr int kCaptionY = 0;
constexpr int kWindowCornerRadius = 8;  // outer top-right window corner clip for caption hover

constexpr int kNavRowH = 48;
constexpr int kNavDividerH = 1;
constexpr int kCmdY = kTabStripH + kNavRowH + kNavDividerH;  // 89
constexpr int kCmdH = 47;
constexpr int kTopH = kCmdY + kCmdH;  // 136
constexpr int kNavBtn = 36;
constexpr int kNavBtnW = 36;
constexpr int kNavBtnPitch = 48;
constexpr int kNavBtnFirstCx = 28;  // back center x (client coords): 28, 76, 124, 172
constexpr int kNavBtnY = 6;         // relative to tab strip bottom (40 + 6 = 46, centered in 48 row)
constexpr int kAddrLeft = 202;
constexpr int kAddrTop = 8;  // 40 + 8 = 48
constexpr int kAddrH = 32;
constexpr int kSearchMaxW = 210;
constexpr int kSearchMinW = 150;
constexpr int kSearchRightMargin = 12;
constexpr int kAddrSearchGap = 6;   // address bar right edge to search box left edge

constexpr int kCmdBtnH = 36;
constexpr int kCmdTop = 6;  // 89 + 6 = 95
constexpr int kCmdIconBtnW = 40;
constexpr int kCmdGap = 8;
constexpr int kCmdPadX = 8;
constexpr int kCmdCutLeft = 103;    // first icon button left (measured icon centers 123..364)
constexpr int kCmdSortGap = 15;     // Delete right edge to Sort left edge (separator)
constexpr int kCmdSortViewGap = 11; // Sort right edge to View left edge (View icon center 502)
constexpr int kCmdViewMoreGap = 14; // View/contextual group right edge to More left edge (center 599)
constexpr int kPillPad = 8;
constexpr int kCmdChevronGap = 4;   // gap between a split label and its dropdown chevron
constexpr int kCmdChevronSize = 12; // chevron glyph box (glyph_small)
constexpr int kMenuOpenMs = 150;   // Win11-style popup fade/slide duration (120-180 ms)

constexpr int kStatusH = 28;
constexpr int kNavDefaultW = 197;
constexpr int kNavMinW = 160;
constexpr int kNavMaxW = 420;
constexpr int kNavDividerHot = 4;  // draggable half-zone around the nav/content divider (logical px)
constexpr int kPaneDefaultW = 275;
constexpr int kPadLeft = 15;
constexpr int kPadTop = 6;
constexpr int kPadBottom = 8;
constexpr int kScrollReserve = 12;
constexpr int kScrollbarW = 6;

constexpr int kRowH = 28;
constexpr int kListRowH = 26;
constexpr int kDetailsHeaderH = 32;
constexpr int kColPadLeft = 8;        // shared header/cell left text margin
constexpr int kColPadRight = 6;       // shared left-aligned header/cell right margin
constexpr int kColPadRightAlign = 10; // right-aligned numeric/size margin (header + cell)
constexpr int kColSortIndicator = 18; // sort chevron slot in the header
constexpr int kColNameIconX = 8;
constexpr int kColNameTextOffset = 28;
constexpr int kHScrollbarH = 10;      // Details horizontal scrollbar band at viewport bottom
constexpr int kHScrollStep = 60;      // logical px per horizontal wheel notch
constexpr int kGroupGridH = 34;
constexpr int kGroupRowH = 32;

constexpr int kNavRowItemH = 32;
constexpr int kNavRowItemHCompact = 24;
constexpr int kNavTop = 6;
constexpr int kNavTopCompact = 3;  // compact first row center = 136 + 3 + 12 = 151
constexpr int kNavQuickGapTop = 16;
constexpr int kNavQuickGapBottom = 16;

constexpr int kMenuRowH = 32;
constexpr int kMenuSepH = 4;    // command-bar flyout separator block (1 px line + 3 px gap)
constexpr int kMenuFlyoutPad = 2; // top/bottom padding inside the flyout (border + 1 px)
constexpr int kMenuPadY = 4;
constexpr int kMenuRadius = 8;  // UI standard: menus/flyouts/dialogs corner radius 8

// Item checkboxes: 14x14 list/grid/header (paint + hit share one rect); 20x20 option groups.
constexpr int kItemCheckboxSize = 14;
constexpr int kItemCheckboxRowInset = 2;   // Details/List row + header left inset
constexpr int kItemCheckboxGridInset = 4;  // grid/tile cell top-left inset
constexpr int kItemCheckboxShift = 18;     // content shift when checkboxes are shown
constexpr int kOptionCheckboxSize = 20;    // standalone option-group checkbox (columns dialog)

constexpr int kButtonH = 32;
constexpr int kButtonPadX = 18;

// Settings overlay (Win11 Fluent card panel; shared by layout_settings and paint_settings).
constexpr int kSettingsW = 560;
constexpr int kSettingsH = 432;
constexpr int kSettingsPad = 24;
constexpr int kSettingsCardTop = 152;
constexpr int kSettingsCardPad = 16;
constexpr int kSettingsRadius = 8;
constexpr int kSettingsCardRadius = 4;

constexpr int kTileCellW = 250;
constexpr int kTileH = 52;
constexpr int kTileHCompact = 56;        // UseCompactMode cell height
constexpr int kTileGap = 4;
constexpr int kTileIcon = 48;
constexpr int kTileTextX = 57;
constexpr int kTileIconXCompact = 6;     // 198 + 15 + 6 = 219
constexpr int kTileTextXCompact = 56;    // 198 + 15 + 56 = 269
constexpr int kTileContentH = 64;
constexpr int kThisPcHeaderH = 28;
constexpr int kCardW = 250;
constexpr int kCardH = 52;
constexpr int kCardGap = 4;

struct GridSpec {
    int cell_w;
    int cell_h;
    int icon_px;
    int icon_top;
    int name_top;
    int name_h;
    int secondary_top;
    int secondary_h;
};

inline GridSpec grid_spec(core::ViewMode mode)
{
    switch (mode) {
    case core::ViewMode::ExtraLarge:
        return { 236, 204, 128, 12, 148, 18, 168, 14 };
    case core::ViewMode::Large:
        return { 196, 126, 76, 10, 92, 18, 111, 14 };
    case core::ViewMode::Medium:
        return { 132, 88, 48, 8, 62, 18, 0, 0 };
    case core::ViewMode::Small:
    default:
        return { 100, 78, 32, 8, 46, 18, 0, 0 };
    }
}

inline bool is_grid_view(core::ViewMode mode)
{
    return mode == core::ViewMode::ExtraLarge || mode == core::ViewMode::Large ||
           mode == core::ViewMode::Medium || mode == core::ViewMode::Small;
}

}  // namespace ui::metrics
