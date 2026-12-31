#pragma once

#include "core/model.h"
#include "fonts.h"
#include "gfx.h"
#include "theme.h"

namespace ui {

// Segoe Fluent Icons / MDL2 Assets codepoints used for chrome fallbacks.
namespace glyph {
constexpr wchar_t Back = L'\uE72B';
constexpr wchar_t Forward = L'\uE72A';
constexpr wchar_t Up = L'\uE74A';
constexpr wchar_t Refresh = L'\uE72C';
constexpr wchar_t Search = L'\uE721';
constexpr wchar_t Add = L'\uE710';
constexpr wchar_t Cancel = L'\uE711';
constexpr wchar_t Folder = L'\uE8B7';
constexpr wchar_t ChevronDown = L'\uE70D';
constexpr wchar_t ChevronUp = L'\uE70E';
constexpr wchar_t ChevronLeft = L'\uE76B';
constexpr wchar_t ChevronRight = L'\uE76C';
constexpr wchar_t More = L'\uE712';
constexpr wchar_t Check = L'\uE73E';
constexpr wchar_t Pin = L'\uE718';
// Real Explorer command-bar / address-bar Segoe Fluent Icons glyphs.
constexpr wchar_t Cut = L'\uE8C6';
constexpr wchar_t Copy = L'\uE8C8';
constexpr wchar_t Paste = L'\uE77F';
constexpr wchar_t Rename = L'\uE8AC';
constexpr wchar_t Share = L'\uE72D';
constexpr wchar_t Delete = L'\uE74D';
constexpr wchar_t Page = L'\uE7C3';
constexpr wchar_t Lock = L'\uE72E';
constexpr wchar_t Sort = L'\uE8CB';
constexpr wchar_t Monitor = L'\uE7F4';
// Command-bar Fluent glyphs (replacing hand-drawn vectors; both fonts carry them).
constexpr wchar_t AddCircle = L'\uECC8';      // circle plus (New)
constexpr wchar_t ViewList = L'\uE8FD';       // bulleted list (View)
constexpr wchar_t PreviewPane = L'\uE8A0';    // split pane (Preview)
constexpr wchar_t Picture = L'\uE8B9';        // image frame (Set as background)
constexpr wchar_t RotateLeft = L'\uE7A7';     // curved arrow left
constexpr wchar_t RotateRight = L'\uE7A6';    // curved arrow right
constexpr wchar_t ZipFolder = L'\uF012';      // zipped folder (Extract all)
constexpr wchar_t Terminal = L'\uE756';       // command prompt / terminal
}  // namespace glyph

// Reference icon set (EXPLORER_UI_SPEC.md §17) drawn as vector line art so it stays crisp
// at 16 px in menus/command bar and deterministic in the windowless harness.
enum class IconId {
    None = 0,
    // View menu
    ViewExtraLarge, ViewLarge, ViewMedium, ViewSmall, ViewList, ViewDetails, ViewTiles, ViewContent,
    PaneDetails, PanePreview,
    // Show submenu
    ShowNavPane, ShowCompact, ShowCheckBoxes, ShowExtensions, ShowHidden,
    // New menu
    NewFolder, NewShortcut, NewAccess, NewBitmap, NewWord, NewPowerPoint, NewExcel, NewZipFolder,
    NewArchive, NewText,
    // More menu
    MoreZip, MoreFavorite, MoreCopyPath, MoreSelectAll, MoreSelectNone, MoreInvert, MoreProperties,
    MoreOptions,
    // Command bar
    CmdSort, CmdMore, CmdCut, CmdCopy, CmdPaste, CmdRename, CmdShare, CmdDelete,
    // Context / misc
    ContextShare, ContextRunAsAdmin, ContextPin, ContextTerminal,
    ContextOpenNew, ContextExtract, ContextPrint, ContextShield, ContextNewFolder,
    CtxView, CtxSort, CtxGroup, CtxUndo, CtxNew, CtxProperties, CtxTerminal, CtxShowMore,
    CtxRefresh, CtxOpen, CtxOpenWith, ChevronRight,
    CheckMark, AddressChevron, Magnifier, CloseIcon, NewTabPlus, PinIcon,
};

// Draws a vector icon in a size×size box at (x, y). `color` is the primary stroke color,
// `accent` the blue accent (#25689C light / light-blue dark).
void draw_icon(Canvas& c, IconId id, int x, int y, int size, COLORREF color, COLORREF accent,
               const Fonts* fonts = nullptr);

// File/folder fallback artwork (when no shell icon is available, e.g. in the harness).
void draw_file_icon_fallback(Canvas& c, const core::FileEntry& entry, int x, int y, int size,
                             const Fonts* fonts = nullptr);

// Chrome artwork.
void draw_pc_icon(Canvas& c, int x, int y, int size);
void draw_windows_badge(Canvas& c, int x, int y, int size, COLORREF square_color);
void draw_drive_box(Canvas& c, int x, int y, int w, int h, COLORREF led);
void draw_drive_icon(Canvas& c, int x, int y, int w, int h, bool windows_badge, COLORREF led);
void draw_quick_access_icon(Canvas& c, int folder_kind, int x, int y, int size);
void draw_user_icon(Canvas& c, int x, int y, int size, COLORREF primary, COLORREF accent);

inline void draw_glyph(Canvas& c, const UiFont& font, wchar_t code, RECT rect, COLORREF color,
                       UINT align = DT_CENTER | DT_VCENTER | DT_SINGLELINE)
{
    const wchar_t text[2] = { code, 0 };
    c.text(font, text, rect, align, color);
}

}  // namespace ui
