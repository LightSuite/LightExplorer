#pragma once

#include "text.h"

// Centralized font roles (Segoe UI Variable with Segoe UI fallback, Fluent Icons/MDL2).
// Sizes follow the measured reference typography (EXPLORER_UI_SPEC.md §14).
struct Fonts {
    UiFont body;         // 12 regular: secondary text, status bar, preview placeholder
    UiFont body_strong;  // 12 semibold: dialog buttons, small emphasis
    UiFont small;        // 11 regular: metadata captions
    UiFont small_strong; // 11 semibold: badges / chips
    UiFont display;      // 14 semibold: preview/details titles, dialog titles
    UiFont heading;      // 16 semibold: legacy headings
    UiFont glyph;        // 16 Fluent glyphs: chrome fallbacks
    UiFont glyph_small;  // 12 Fluent glyphs: chevrons, checks
    UiFont glyph_large;  // 24 Fluent glyphs
    UiFont glyph_20;     // 20 Fluent glyphs

    // App-surface ramp (UI-STANDARD §1): captions, body, strong body, subtitle, title.
    UiFont app_caption;      // 12/16 regular
    UiFont app_body;         // 14/20 regular
    UiFont app_body_strong;  // 14/20 semibold
    UiFont app_subtitle;     // 20/28 semibold
    UiFont app_title;        // 28/36 semibold

    // Reference roles.
    UiFont tab;          // 12 semibold: tab titles
    UiFont tab_inactive; // 12 regular: inactive tab titles
    UiFont nav;          // 13 regular default: navigation pane rows (user size 12..14)
    UiFont breadcrumb;   // 14 regular: address bar segments / edit text
    UiFont cmd;          // 13 regular: command bar labels, drive titles, grid names, menu items
    UiFont item;         // 13 regular: grid/tile item names, drive titles
    UiFont menu;         // 13 regular: classic context / column header menu items
    UiFont menu_classic; // 13 regular Segoe UI: Windows classic shell context menu (Win11)
    UiFont menu_flyout;  // 14 regular: command-bar flyout items (View/Sort/New/More)
    UiFont group;        // 15 regular Display: group headers ("Devices and drives")
    UiFont drive_title;  // 13 regular
    UiFont sub;          // 12 regular: item type / size, drive free text
    // Embedded terminal pane: Windows 11 modern monospace face (Windows Terminal default) for
    // both PowerShell and Terminal/cmd: Cascadia Mono 14, then Cascadia Code, then Consolas.
    UiFont terminal;       // 14 regular Cascadia Mono (fallbacks above)
    UiFont terminal_bold;  // 14 semibold (same face)
};

inline Fonts make_fonts(int dpi)
{
    Fonts f;
    const wchar_t* text_face = L"Segoe UI Variable Text";
    const wchar_t* display_face = L"Segoe UI Variable Display";
    f.body = make_ui_font(12, 400, text_face, dpi);
    f.body_strong = make_ui_font(12, 600, text_face, dpi);
    f.small = make_ui_font(11, 400, text_face, dpi);
    f.small_strong = make_ui_font(11, 600, text_face, dpi);
    f.display = make_ui_font(14, 600, display_face, dpi);
    f.heading = make_ui_font(16, 600, display_face, dpi);
    f.glyph = make_icon_font(16, dpi);
    f.glyph_small = make_icon_font(12, dpi);
    f.glyph_20 = make_icon_font(20, dpi);
    f.glyph_large = make_icon_font(24, dpi);
    f.app_caption = make_ui_font(12, 400, text_face, dpi);
    f.app_body = make_ui_font(14, 400, text_face, dpi);
    f.app_body_strong = make_ui_font(14, 600, text_face, dpi);
    f.app_subtitle = make_ui_font(20, 600, display_face, dpi);
    f.app_title = make_ui_font(28, 600, display_face, dpi);
    f.tab = make_ui_font(12, 600, text_face, dpi);
    f.tab_inactive = make_ui_font(12, 400, text_face, dpi);
    f.nav = make_ui_font(13, 400, text_face, dpi);
    f.breadcrumb = make_ui_font(14, 400, text_face, dpi);
    f.cmd = make_ui_font(13, 400, text_face, dpi);
    f.item = make_ui_font(13, 400, text_face, dpi);
    f.menu = make_ui_font(13, 400, text_face, dpi);
    f.menu_classic = make_ui_font(13, 400, L"Segoe UI", dpi);
    f.menu_flyout = make_ui_font(14, 400, text_face, dpi);
    f.group = make_ui_font(15, 400, display_face, dpi);
    f.drive_title = make_ui_font(13, 400, text_face, dpi);
    f.sub = make_ui_font(12, 400, text_face, dpi);
    f.terminal = make_terminal_font(14, 400, dpi);
    f.terminal_bold = make_terminal_font(14, 600, dpi);
    return f;
}
