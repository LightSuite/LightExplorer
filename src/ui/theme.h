#pragma once

#include <windows.h>

// Centralized Windows 11 Explorer palette. Every literal lives in theme.cpp and is derived
// from the live Windows theme (AppsUseLightTheme) and user accent (DWM/registry/system
// highlight) so LightExplorer follows the system colorization instead of a fixed tint.
// Views use these tokens and blend_color only; raw RGB literals belong in theme.cpp and icon
// artwork.
struct Theme {
    bool dark = false;

    // Window / title band / panes.
    COLORREF title_left = 0;
    COLORREF title_mid = 0;
    COLORREF title_right = 0;
    COLORREF title_edge = 0;
    COLORREF base = 0;          // window base / canvas clear
    COLORREF chrome = 0;        // nav row + active tab (Mica-style tinted neutral)
    COLORREF content = 0;       // content + nav pane (white in light, system dark base in dark)
    COLORREF command_bar = 0;   // subtle command bar band
    COLORREF status_bg = 0;     // status bar band
    COLORREF card = 0;
    COLORREF card_hover = 0;
    COLORREF card_border = 0;

    // Fields (address bar, search box) and legacy control tokens.
    COLORREF control = 0;
    COLORREF control_border = 0;
    COLORREF control_border_bottom = 0;
    COLORREF control_focus_border = 0;
    COLORREF field_fill = 0;
    COLORREF field_border = 0;
    COLORREF field_focus_fill = 0;
    COLORREF field_underline = 0;
    COLORREF edit_selection = 0;
    COLORREF edit_selection_text = 0;

    // Text roles.
    COLORREF text = 0;
    COLORREF text_secondary = 0;
    COLORREF text_tertiary = 0;
    COLORREF text_disabled = 0;
    COLORREF on_accent = 0;
    COLORREF title_text_active = 0;
    COLORREF title_text_inactive = 0;
    COLORREF breadcrumb_text = 0;
    COLORREF breadcrumb_chevron = 0;
    COLORREF search_placeholder = 0;
    COLORREF status_text = 0;
    COLORREF item_text = 0;
    COLORREF item_sub = 0;
    COLORREF cmd_text = 0;
    COLORREF cmd_icon = 0;
    COLORREF cmd_disabled_icon = 0;
    COLORREF nav_text = 0;
    COLORREF nav_pin = 0;
    COLORREF nav_chevron = 0;

    // Accent and interaction states.
    COLORREF accent = 0;
    // Disk-usage file category palette (win11-inspired, theme-aware).
    COLORREF cat_system = 0;
    COLORREF cat_games = 0;
    COLORREF cat_images = 0;
    COLORREF cat_music = 0;
    COLORREF cat_videos = 0;
    COLORREF cat_documents = 0;
    COLORREF cat_archives = 0;
    COLORREF cat_diskimages = 0;
    COLORREF cat_development = 0;
    COLORREF cat_design = 0;
    COLORREF cat_other = 0;
    COLORREF accent_pressed = 0;
    COLORREF hover = 0;
    COLORREF pressed = 0;
    COLORREF hover_strong = 0;
    COLORREF cmd_hover = 0;
    COLORREF cmd_sep = 0;
    COLORREF cmd_divider = 0;
    COLORREF nav_row_divider = 0;

    // Selection: accent-tinted fill derived from the user's system accent; inactive gray.
    COLORREF selected_bg = 0;
    COLORREF selected_border = 0;
    COLORREF sel_fill = 0;
    COLORREF sel_border_single = 0;
    COLORREF sel_border_multi = 0;
    COLORREF sel_inactive_fill = 0;
    COLORREF sel_inactive_border = 0;
    COLORREF nav_selected = 0;
    COLORREF nav_selected_border = 0;
    COLORREF nav_sel_fill = 0;
    COLORREF nav_sel_border = 0;
    COLORREF tab_hover = 0;
    COLORREF tab_divider = 0;
    COLORREF focus_border = 0;
    COLORREF marquee = 0;

    // Menus / dialogs (native flat near-white panel in light, ~#2C2C2C in dark; subtle 1 px border).
    COLORREF menu_bg = 0;
    COLORREF menu_bg_top = 0;
    COLORREF menu_bg_bottom = 0;
    COLORREF menu_border = 0;
    COLORREF menu_border_bottom = 0;
    COLORREF menu_hover = 0;
    COLORREF menu_hover_classic = 0;  // neutral gray hover for classic shell menus (no accent tint)
    COLORREF menu_sep = 0;
    COLORREF menu_text = 0;
    COLORREF menu_bullet = 0;
    COLORREF menu_check = 0;
    COLORREF menu_chevron = 0;
    COLORREF menu_disabled = 0;
    COLORREF menu_shortcut = 0;
    // Classic shell context menu (Win11 "Show more options" style).
    COLORREF menu_classic_bg = 0;
    COLORREF menu_classic_border = 0;
    COLORREF menu_classic_sep = 0;
    COLORREF menu_classic_text = 0;
    COLORREF menu_classic_hover = 0;
    // Modern Windows 11 context menu (acrylic-like light surface + command bar).
    COLORREF menu_modern_bg = 0;
    COLORREF menu_modern_border = 0;
    COLORREF menu_modern_sep = 0;
    COLORREF menu_modern_text = 0;
    COLORREF menu_modern_shortcut = 0;
    COLORREF menu_modern_hover = 0;
    COLORREF menu_modern_bar_bg = 0;
    COLORREF menu_modern_bar_divider = 0;
    COLORREF menu_shadow_ink = 0;  // diffuse modern drop-shadow ink (blended over window base)
    COLORREF menu_shadow_far = 0;
    COLORREF menu_shadow_outer = 0;
    COLORREF menu_shadow_inner = 0;
    // Dialogs keep their own softer panel/border tokens (independent of the flyout outline).
    COLORREF dialog_bg = 0;
    COLORREF dialog_border = 0;

    // Dividers, scrollbars, drives, group header.
    COLORREF separator = 0;
    // Details-view column header separators / drag-reorder pill / insertion marker.
    COLORREF column_separator = 0;
    COLORREF column_separator_hot = 0;
    COLORREF column_drag_fill = 0;
    COLORREF column_drag_border = 0;
    COLORREF column_insert = 0;
    COLORREF pane_divider = 0;
    COLORREF nav_divider = 0;
    COLORREF nav_section_sep = 0;
    COLORREF scrollbar = 0;
    COLORREF scrollbar_hover = 0;
    COLORREF drive_track = 0;
    COLORREF drive_fill = 0;
    COLORREF drive_fill_low = 0;
    COLORREF drive_bar_used = 0;
    COLORREF drive_bar_free = 0;
    COLORREF drive_bar_outline = 0;
    COLORREF drive_led = 0;
    COLORREF windows_badge = 0;
    COLORREF edit_bg = 0;
    COLORREF nav_disabled = 0;
    COLORREF drive_title = 0;
    COLORREF drive_free = 0;
    COLORREF group_header = 0;
    COLORREF caption_hover = 0;
    COLORREF caption_pressed = 0;
    COLORREF caption_close_hover = 0;
    COLORREF caption_close_pressed = 0;
    COLORREF caption_close_glyph = 0;

    // Embedded terminal pane (dark console surface in both themes, Campbell-like ANSI palette).
    COLORREF terminal_bg = 0;
    COLORREF terminal_fg = 0;
    COLORREF terminal_cursor = 0;
    COLORREF terminal_header_bg = 0;
    COLORREF terminal_header_text = 0;
    COLORREF terminal_header_border = 0;
    COLORREF terminal_exited = 0;
    COLORREF terminal_scrollbar = 0;
    COLORREF terminal_ansi[16]{};
};

// Cached desktop wallpaper / system colorization samples (left/center/right thirds) that tint
// the title/tab strip like Windows 11 Mica. Invalid = neutral accent-derived chrome only.
struct TitleTint {
    COLORREF left = 0;
    COLORREF mid = 0;
    COLORREF right = 0;
    bool valid = false;
};

// Pure palette derivation from the resolved dark/light mode, system accent color and optional
// cached wallpaper tint.
Theme make_theme(bool dark, COLORREF accent, const TitleTint& tint = TitleTint{});
// Reads the user's Windows accent/colorization color at runtime (registry -> DWM ->
// system highlight -> Win11 default fallback).
COLORREF system_accent_color();
// Samples the desktop wallpaper (WIC 3x1 downsample of SPI_GETDESKWALLPAPER ->
// TranscodedWallpaper -> DwmGetColorizationColor fallback). Cached; refresh only on system
// theme/colorization/wallpaper change notifications, never per paint.
TitleTint system_title_tint(bool refresh = false);
// Never blocks on the wallpaper decode: returns the last sampled tint when available,
// otherwise the cheap DWM colorization fallback. Safe on the UI thread during startup.
TitleTint system_title_tint_quick();
// theme_mode: 0 = follow system, 1 = light, 2 = dark.
Theme load_theme(int theme_mode = 0, bool refresh_system = false);
// Non-blocking startup/navigation variant: uses system_title_tint_quick() so the first frame
// paints immediately; callers refresh the tint asynchronously via system_title_tint(true).
Theme load_theme_quick(int theme_mode = 0);
void apply_window_theme(HWND hwnd, const Theme& theme);
// Keeps the window out of DWM composition until its first frame is painted.
bool apply_window_cloak(HWND hwnd, bool cloaked);
COLORREF blend_color(COLORREF a, COLORREF b, double t);
