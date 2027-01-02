#include "explorer_app.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "app_version.h"
#include "metrics.h"

namespace ui {

using namespace metrics;

namespace {

bool rect_empty(const RECT& r)
{
    return r.right <= r.left || r.bottom <= r.top;
}

int rect_w(const RECT& r) { return std::max(0, static_cast<int>(r.right - r.left)); }
int rect_h(const RECT& r) { return std::max(0, static_cast<int>(r.bottom - r.top)); }

void draw_bgra_scaled(Canvas& c, const std::vector<uint32_t>& src, int sw, int sh, int dx, int dy, int dst)
{
    if (sw <= 0 || sh <= 0 || dst <= 0 || src.size() < static_cast<size_t>(sw) * static_cast<size_t>(sh))
        return;
    if (sw == dst && sh == dst) {
        c.blend_premul(dx, dy, dst, dst, src.data(), sw * 4);
        return;
    }
    std::vector<uint32_t> out(static_cast<size_t>(dst) * static_cast<size_t>(dst));
    for (int y = 0; y < dst; ++y) {
        const int sy = std::min(sh - 1, y * sh / dst);
        for (int x = 0; x < dst; ++x) {
            const int sx = std::min(sw - 1, x * sw / dst);
            out[static_cast<size_t>(y) * static_cast<size_t>(dst) + static_cast<size_t>(x)] =
                src[static_cast<size_t>(sy) * static_cast<size_t>(sw) + static_cast<size_t>(sx)];
        }
    }
    c.blend_premul(dx, dy, dst, dst, out.data(), dst * 4);
}

void stroke_rect(Canvas& c, const RECT& r, int th, COLORREF color)
{
    c.fill_rect(r.left, r.top, r.right, r.top + th, color);
    c.fill_rect(r.left, r.bottom - th, r.right, r.bottom, color);
    c.fill_rect(r.left, r.top, r.left + th, r.bottom, color);
    c.fill_rect(r.right - th, r.top, r.right, r.bottom, color);
}

// One shadow language for every in-window popup/dialog: diffuse downward falloff, 0-1 px
// lateral spread. Never draw the old symmetric 3-step halo: it reads as a hard gray band/double
// outline on the left/right edges (zoomed Win11 comparisons).
void draw_diffuse_panel_shadow(Canvas& c, const Theme& th, const RECT& r, int radius_px, int unit)
{
    struct Layer {
        int side;
        int bottom;
        double alpha;
    };
    static const Layer kLayers[] = {
        { 1, 20, 0.011 }, { 1, 16, 0.018 }, { 0, 13, 0.027 },
        { 0, 10, 0.037 }, { 0, 7, 0.047 },  { 0, 4, 0.057 },
    };
    const double strength = th.dark ? 1.6 : 1.0;
    for (const Layer& l : kLayers) {
        const COLORREF col = blend_color(th.base, th.menu_shadow_ink,
                                         std::min(0.35, l.alpha * strength));
        c.round_fill(r.left - l.side * unit, r.top, r.right + l.side * unit,
                     r.bottom + l.bottom * unit, radius_px + l.side * unit, col);
    }
}

// Selection/hover plate shared by tiles, grid cells, rows and drive cards.
void draw_selection(Canvas& c, const Theme& th, const RECT& r, bool selected, bool hovered, bool multi,
                    bool inactive, bool no_fill, int radius)
{
    if (!selected) {
        if (hovered && !no_fill && !rect_empty(r))
            c.round_fill(r.left, r.top, r.right, r.bottom, radius, th.hover_strong);
        return;
    }
    if (no_fill)
        return;
    if (radius <= 1) {
        c.fill_rect(r.left, r.top, r.right, r.bottom, inactive ? th.sel_inactive_fill : th.sel_fill);
        stroke_rect(c, r, 1, inactive ? th.sel_inactive_border : (multi ? th.sel_border_multi : th.sel_border_single));
        return;
    }
    c.round_fill(r.left, r.top, r.right, r.bottom, radius,
                 inactive ? th.sel_inactive_fill : th.sel_fill);
    // 1px outline approximated with straight edges inset to the rounded plate.
    const int inset = radius;
    const COLORREF border = inactive ? th.sel_inactive_border : (multi ? th.sel_border_multi : th.sel_border_single);
    if (r.right - r.left > 2 * inset && r.bottom - r.top > 2 * inset) {
        c.fill_rect(r.left + inset, r.top, r.right - inset, r.top + 1, border);
        c.fill_rect(r.left + inset, r.bottom - 1, r.right - inset, r.bottom, border);
        c.fill_rect(r.left, r.top + inset, r.left + 1, r.bottom - inset, border);
        c.fill_rect(r.right - 1, r.top + inset, r.right, r.bottom - inset, border);
    } else {
        stroke_rect(c, r, 1, border);
    }
}

void draw_checkbox(Canvas& c, const Theme& th, const Fonts& fonts, const RECT& box, bool checked)
{
    if (checked) {
        c.boxed(box.left, box.top, box.right, box.bottom, 3, th.accent, th.accent);
        const int s = std::max(8, rect_w(box) - 4);
        const int x = box.left + (rect_w(box) - s) / 2;
        const int y = box.top + (rect_h(box) - s) / 2;
        draw_icon(c, IconId::CheckMark, x, y, s, th.on_accent, th.on_accent, &fonts);
    } else {
        c.boxed(box.left, box.top, box.right, box.bottom, 3, th.edit_bg, th.text_secondary);
    }
}

}  // namespace

void ExplorerApp::draw_separator_v(Canvas& c, int x, int y0, int y1)
{
    c.fill_rect(x, y0, x + std::max(1, S(1)), y1, theme_.cmd_sep);
}

void ExplorerApp::draw_field(Canvas& c, const RECT& r, bool focused)
{
    const int radius = S(4);
    if (focused) {
        c.boxed(r.left, r.top, r.right, r.bottom, radius, theme_.field_focus_fill, theme_.field_border);
        c.fill_rect(r.left + S(2), r.bottom - S(2), r.right - S(2), r.bottom, theme_.field_underline);
    } else {
        c.boxed(r.left, r.top, r.right, r.bottom, radius, theme_.field_fill, theme_.field_border);
    }
}

bool ExplorerApp::draw_shell_folder_icon(Canvas& c, const std::wstring& path, const std::wstring& name, int x, int y,
                                         int px, bool is_drive, bool is_dir, bool is_image)
{
    if (!icons_ || px <= 0 || path.empty() || core::is_this_pc(path))
        return false;
    core::FileEntry e;
    e.path = path;
    e.name = name.empty() ? core::file_name(path) : name;
    if (e.name.empty())
        e.name = path;
    e.is_dir = is_dir;
    e.is_drive = is_drive;
    e.is_image = is_image;
    if (const core::IconImage* img = icons_->file_icon(e, px)) {
        if (img->w == px && img->h == px && !img->bgra.empty()) {
            c.blend_premul(x, y, img->w, img->h, img->bgra.data(), img->w * 4);
            return true;
        }
    }
    // Cache lookup only on the paint path; shell icons resolve on a worker. Directories use the
    // same stock Windows 11 folder icon immediately (no curved-vector -> shell-folder shape swap).
    request_icon_async(e, px);
    if (icons_ && is_dir && !is_drive && path.rfind(L"::", 0) != 0) {
        if (const core::IconImage* img = icons_->folder_icon(px)) {
            if (img->w == px && img->h == px && !img->bgra.empty()) {
                c.blend_premul(x, y, img->w, img->h, img->bgra.data(), img->w * 4);
                return true;
            }
        }
    }
    return false;
}

void ExplorerApp::draw_item_icon(Canvas& c, const core::FileEntry& e, int x, int y, int px)
{
    if (e.is_drive) {
        // Drives use the shell drive icon when cached, otherwise the crisp vector drive glyph
        // (never a folder preview/thumbnail placeholder).
        if (draw_shell_folder_icon(c, e.path, e.name, x, y, px, true, true, false))
            return;
        const bool is_c = !e.path.empty() && (e.path[0] == L'C' || e.path[0] == L'c');
        const int dw = std::max(S(15), (px * 3) / 4);
        const int dh = std::max(S(10), (px * 3) / 5);
        draw_drive_icon(c, x + (px - dw) / 2, y + (px - dh) / 2, dw, dh, is_c, theme_.drive_led);
        return;
    }
    if (icons_) {
        if (const core::IconImage* img = icons_->file_icon(e, px)) {
            if (img->w == px && img->h == px && !img->bgra.empty()) {
                c.blend_premul(x, y, img->w, img->h, img->bgra.data(), img->w * 4);
                return;
            }
        }
        // Cache lookup only on the paint path; shell icons resolve on a worker.
        request_icon_async(e, px);
        if (e.is_dir && !e.is_drive) {
            if (const core::IconImage* img = icons_->folder_icon(px)) {
                if (img->w == px && img->h == px && !img->bgra.empty()) {
                    c.blend_premul(x, y, img->w, img->h, img->bgra.data(), img->w * 4);
                    return;
                }
            }
        }
    }
    draw_file_icon_fallback(c, e, x, y, px, &fonts_);
}

void ExplorerApp::draw_item_title(Canvas& c, const UiFont& font, const std::wstring& text, const RECT& r,
                                   UINT format, COLORREF color, bool underline)
{
    c.text(font, text, r, format, color);
    if (!underline || text.empty() || r.right <= r.left)
        return;
    const int max_w = std::max(0, rect_w(r));
    const int tw = std::min(max_w, static_cast<int>(text_measure(font, text).cx));
    if (tw <= 0)
        return;
    int x = r.left;
    if (format & DT_CENTER)
        x = r.left + (max_w - tw) / 2;
    else if (format & DT_RIGHT)
        x = r.right - tw;
    const int th = std::max(1, S(1));
    const int y = std::min(static_cast<int>(r.bottom) - th,
                           static_cast<int>((r.top + r.bottom) / 2 + font.pixel_size * 0.5f + S(1)));
    c.fill_rect(x, y, x + tw, y + th, color);
}

void ExplorerApp::draw_thumb_or_icon(Canvas& c, const core::FileEntry& e, const RECT& box, int icon_px,
                                     bool allow_thumb)
{
    const int bw = rect_w(box);
    const int bh = rect_h(box);
    // Image/video/audio files get WIC/shell thumbnails in every view; folders request shell
    // content previews when the cell is at least 32 logical px (grid/tiles/content).
    // "Always show icons, never thumbnails" suppresses folder previews and file thumbnails.
    allow_thumb = allow_thumb && !always_show_icons_;
    const bool dir_preview = allow_thumb && e.is_dir && !e.is_drive && icon_px >= S(32);
    const bool file_thumb =
        allow_thumb && !e.is_dir &&
        (e.is_image || core::is_video_file(e.name) || core::is_audio_file(e.name));
    if (dir_preview || file_thumb) {
        const std::wstring key = core::thumb_cache_key(e.path, e.mtime, icon_px);
        if (const core::ThumbResult* th = thumb_for(e, icon_px)) {
            const int tw = std::min(th->w, bw);
            const int thh = std::min(th->h, bh);
            if (tw > 0 && thh > 0) {
                const int dx = box.left + (bw - tw) / 2;
                const int dy = box.top + (bh - thh) / 2;
                const int rad = std::min({ S(3), tw / 4, thh / 4 });
                if (rad > 0)
                    c.blend_premul_rounded(dx, dy, tw, thh, th->bgra.data(), th->w * 4, rad);
                else
                    c.blend_premul(dx, dy, tw, thh, th->bgra.data(), th->w * 4);
                return;
            }
        }
        if (file_thumb) {
            if (thumb_cache_.count(key) == 0) {
                // Pending thumbnail: calm skeleton plate instead of blank/white generic icon.
                const int inset = std::max(S(1), std::min(bw, bh) / 10);
                const RECT plate{ box.left + inset, box.top + inset, box.right - inset, box.bottom - inset };
                if (plate.right > plate.left && plate.bottom > plate.top) {
                    const int rad = std::min(S(4), std::min(rect_w(plate), rect_h(plate)) / 4);
                    c.round_fill(plate.left, plate.top, plate.right, plate.bottom, rad,
                                 blend_color(theme_.content, theme_.card_hover, 0.55));
                    if (icon_px >= S(32)) {
                        const int mark = std::max(S(4), icon_px / 5);
                        const int cx = (plate.left + plate.right) / 2;
                        const int cy = (plate.top + plate.bottom) / 2;
                        const COLORREF mark_col = blend_color(theme_.card_hover, theme_.text_tertiary, 0.45);
                        c.fill_rect(cx - mark, cy + mark / 3, cx + mark, cy + mark / 3 + std::max(S(1), mark / 5),
                                    mark_col);
                        c.line(cx - mark, cy + mark / 3, cx - mark / 4, cy - mark / 3,
                               std::max(S(1), S(1)), mark_col);
                        c.line(cx - mark / 4, cy - mark / 3, cx + mark / 8, cy + mark / 6,
                               std::max(S(1), S(1)), mark_col);
                        c.line(cx + mark / 8, cy + mark / 6, cx + mark / 2, cy - mark / 5,
                               std::max(S(1), S(1)), mark_col);
                        c.line(cx + mark / 2, cy - mark / 5, cx + mark, cy + mark / 3,
                               std::max(S(1), S(1)), mark_col);
                        c.fill_circle(cx + mark / 2, cy - mark / 2, std::max(S(1), mark / 5), mark_col);
                    }
                }
                return;
            }
            // Thumbnail resolved as unavailable: stable media fallback art (never a generic
            // text-page icon or a second icon swap for image/video/audio files).
            const int ix = box.left + (bw - icon_px) / 2;
            const int iy = box.top + (bh - icon_px) / 2;
            draw_file_icon_fallback(c, e, ix, iy, icon_px, &fonts_);
            return;
        }
    }
    const int ix = box.left + (bw - icon_px) / 2;
    const int iy = box.top + (bh - icon_px) / 2;
    draw_item_icon(c, e, ix, iy, icon_px);
}

void ExplorerApp::paint(Canvas& c)
{
    terminal_poll();
    if (!tabs_.empty()) {
        TabState& t = tab();
        if (t.loading && t.entries_dirty) {
            t.entries_dirty = false;
            rebuild_items(active_, true, true);
            relayout();
        }
    }
    sync_usage_visibility();
    // Geometry is recomputed by state changes (relayout); paint only reads the current layout
    // so hover/caret dirty-rect frames do not repeat a full column/nav/visuals layout pass.
    // Window base / content area (#FFFFFF in light, #202020 in dark).
    c.fill_rect(0, 0, client_w_, client_h_, theme_.base);

    paint_tab_strip(c);

    // Navigation row band (#CDD0D3) + divider, then the subtle light-gray command bar band.
    c.fill_rect(0, S(kTabStripH), client_w_, S(kTabStripH + kNavRowH), theme_.chrome);
    c.fill_rect(0, S(kTabStripH + kNavRowH), client_w_, S(kTabStripH + kNavRowH + kNavDividerH),
                theme_.nav_row_divider);
    // Redraw the active tab so it merges seamlessly into the navigation row band.
    paint_nav_row(c);
    if (picker_mode_ == 0) {
        c.fill_rect(0, S(kCmdY), client_w_, S(kTopH), theme_.command_bar);
        c.fill_rect(0, S(kTopH) - std::max(1, S(1)), client_w_, S(kTopH), theme_.cmd_divider);
        paint_command_bar(c);
    } else if (!rect_empty(layout_.command_bar)) {
        c.fill_rect(layout_.command_bar.left, layout_.command_bar.top, layout_.command_bar.right,
                    layout_.command_bar.bottom, theme_.command_bar);
        c.fill_rect(layout_.command_bar.left, layout_.command_bar.bottom - std::max(1, S(1)),
                    layout_.command_bar.right, layout_.command_bar.bottom, theme_.cmd_divider);
        paint_picker_command_bar(c);
    }
    paint_nav_pane(c);
    paint_content(c);
    paint_thispc_usage(c);
    if (picker_mode_ == 0)
        paint_status(c);
    else
        paint_picker_footer(c);
    paint_drag_overlay(c);
    paint_rename_overlay(c);
    paint_menus(c);
    if (picker_mode_ == 0) {
        paint_columns_dialog(c);
        paint_settings(c);
        paint_folder_options(c);
    } else {
        paint_picker_overlays(c);
    }
    schedule_shell_context_prefetch();
}

void ExplorerApp::paint_tab_strip(Canvas& c)
{
    // Horizontal "Mica-like" title gradient (#B3BEC5 -> #BBBCB6 -> #B2BEC5).
    const int strip_h = S(kTabStripH);
    const int bands = 64;
    for (int i = 0; i < bands; ++i) {
        const int x0 = client_w_ * i / bands;
        const int x1 = client_w_ * (i + 1) / bands;
        const double t = (i + 0.5) / bands;
        const COLORREF col = (t < 0.5) ? blend_color(theme_.title_left, theme_.title_mid, t * 2.0)
                                       : blend_color(theme_.title_mid, theme_.title_right, (t - 0.5) * 2.0);
        c.fill_rect(x0, 0, x1, strip_h, col);
    }

    if (picker_mode_ != 0) {
        const std::wstring title = picker_request_.title.empty() ? core::picker_default_title(picker_mode_)
                                                                 : picker_request_.title;
        c.text(fonts_.body_strong, title,
               RECT{ S(16), 0, layout_.caption_min.left - S(8), strip_h },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
               theme_.dark ? theme_.text : theme_.title_text_active);
    }
    // Bottom edge of the title band is visible only right of the active tab.
    int active_right = 0;
    if (!layout_.tab_rects.empty() && active_ >= 0 && static_cast<size_t>(active_) < layout_.tab_rects.size())
        active_right = layout_.tab_rects[static_cast<size_t>(active_)].right;
    c.fill_rect(active_right, strip_h - std::max(1, S(1)), client_w_, strip_h, theme_.title_edge);
    if (picker_mode_ == 0) {
    const uint64_t tab_anim_now = menu_clock_now();
    const double tab_anim_p = animations_enabled_
        ? core::ui_ease_out(static_cast<double>(tab_anim_now > tab_anim_start_ms_
                                                    ? tab_anim_now - tab_anim_start_ms_
                                                    : 0) /
                            static_cast<double>(core::kUiAnimMs))
        : 1.0;
    const bool open_in_range = tab_open_index_ >= 0 &&
                               static_cast<size_t>(tab_open_index_) < layout_.tab_rects.size();
    const int open_dy = open_in_range
        ? static_cast<int>((1.0 - tab_anim_p) * S(8) + 0.5)
        : 0;

    // Active tab fill merges into the nav row (drawn after the nav band so it joins it).
    for (size_t i = 0; i < layout_.tab_rects.size(); ++i) {
        const RECT r = layout_.tab_rects[i];
        const bool active = static_cast<int>(i) == active_;
        const bool opening = animations_enabled_ && open_in_range &&
                             static_cast<int>(i) == tab_open_index_;
        const bool hovered = (hover_.kind == Hit::Kind::Tab || hover_.kind == Hit::Kind::TabClose) &&
                             hover_.index == static_cast<int>(i);
        if (active) {
            const int dy = opening ? open_dy : 0;
            const COLORREF fill = opening
                ? blend_color(theme_.title_mid, theme_.chrome, tab_anim_p)
                : theme_.chrome;
            c.round_fill(r.left, r.top + dy, r.right, r.bottom + S(10), S(kTabRadius), fill);
        } else if (hovered)
            c.round_fill(r.left + S(1), r.top + S(2), r.right - S(1), r.bottom - S(2), S(6), theme_.tab_hover);
    }
    // Real shell folder icon for the tab (async path cache; vector fallback while pending).
    for (size_t i = 0; i < layout_.tab_rects.size(); ++i) {
        const RECT r = layout_.tab_rects[i];
        const bool active = static_cast<int>(i) == active_;
        const bool opening = animations_enabled_ && open_in_range &&
                             static_cast<int>(i) == tab_open_index_;
        const int dy = opening ? open_dy : 0;
        const TabState& t = tabs_[i];
        const std::wstring title = core::tab_title_for(t.path, t.drives.empty() ? drives_ : t.drives);
        const int tab_w = rect_w(r);
        const bool show_icon = tab_w >= S(78);
        const bool show_title = tab_w >= S(64);
        const int isz = S(16);
        const int ix = r.left + S(8);
        const int iy = r.top + dy + (rect_h(r) - isz) / 2;
        if (show_icon) {
            if (core::is_this_pc(t.path))
                draw_pc_icon(c, ix, iy, isz);
            else if (!draw_shell_folder_icon(c, t.path, core::file_name(t.path), ix, iy, isz, false))
                draw_icon(c, IconId::NewFolder, ix, iy, isz, theme_.title_text_active, theme_.title_text_active, &fonts_);
        }
        const RECT close = layout_.tab_close_rects[i];
        if (show_title) {
            const int text_left = static_cast<int>(r.left) + (show_icon ? S(34) : S(8));
            const int text_right = std::max(text_left, static_cast<int>(close.left) - S(2));
            RECT tr{ text_left, r.top + dy, text_right, r.bottom + dy };
            if (tr.right > tr.left) {
                const COLORREF base_col = active ? theme_.title_text_active : theme_.title_text_inactive;
                const COLORREF title_col = opening
                    ? blend_color(theme_.title_mid, base_col, tab_anim_p)
                    : base_col;
                c.text(active ? fonts_.tab : fonts_.tab_inactive, title, tr, DT_LEFT | DT_END_ELLIPSIS,
                       title_col);
            }
        }
        const bool close_hover = hover_.kind == Hit::Kind::TabClose && hover_.index == static_cast<int>(i);
        const bool close_pressed = pressed_.kind == Hit::Kind::TabClose && pressed_.index == static_cast<int>(i) && close_hover;
        if (close_hover)
            c.round_fill(close.left + S(2), close.top + S(2), close.right - S(2), close.bottom - S(2), S(4),
                         close_pressed ? theme_.pressed : theme_.cmd_hover);
        const int xs = S(10);
        draw_icon(c, IconId::CloseIcon, (close.left + close.right) / 2 - xs / 2,
                  (close.top + close.bottom) / 2 - xs / 2, xs,
                  close_hover ? theme_.title_text_active : theme_.title_text_active, theme_.title_text_active, &fonts_);
    }

    // Closing tab ghost: width/fade collapse with the shared ease-out curve (logical tab already
    // removed from tabs_/layout_, so input/undo/active-tab state stay instant and consistent).
    if (animations_enabled_ && tab_close_anim_ && rect_w(tab_close_rect_) > 0 && tab_anim_p < 1.0) {
        const int full_w = rect_w(tab_close_rect_);
        const int w = static_cast<int>((1.0 - tab_anim_p) * full_w + 0.5);
        if (w > 1) {
            RECT gr{ tab_close_rect_.left, tab_close_rect_.top, tab_close_rect_.left + w,
                     tab_close_rect_.bottom };
            const COLORREF fill = blend_color(theme_.chrome, theme_.title_mid, tab_anim_p);
            c.round_fill(gr.left, gr.top, gr.right, gr.bottom + S(10), S(kTabRadius), fill);
            if (w > S(36)) {
                const COLORREF text_col = blend_color(theme_.title_text_active, theme_.title_mid, tab_anim_p);
                c.text(fonts_.tab, tab_close_title_, RECT{ gr.left + S(12), gr.top, gr.right - S(8), gr.bottom },
                       DT_LEFT | DT_END_ELLIPSIS, text_col);
            }
        }
    }

    // "+" new tab button.
    {
        const RECT r = layout_.new_tab;
        if (!rect_empty(r)) {
            if (hover_.kind == Hit::Kind::NewTab)
                c.round_fill(r.left + S(4), r.top + S(4), r.right - S(4), r.bottom - S(4), S(4),
                             pressed_.kind == Hit::Kind::NewTab ? theme_.pressed : theme_.cmd_hover);
            const int s = S(14);
            draw_icon(c, IconId::NewTabPlus, (r.left + r.right) / 2 - s / 2, (r.top + r.bottom) / 2 - s / 2, s,
                      theme_.title_text_active, theme_.accent, &fonts_);
        }
    }
    }  // picker_mode_ == 0 tabs

    // Caption buttons: 46x32 logical hit/fill rects flush to the window top/right edges
    // (close rightmost); hover fills the full rect, clipped only by the outer top-right
    // rounded window corner (square when maximized). Win11 glyph metrics: close X ~10-11 px
    // span, minimize ~10 px line, maximize/restore ~10 px square at a DPI-scaled ~1 px stroke.
    const COLORREF cap_color = theme_.dark ? theme_.text : theme_.title_text_active;
    const int stroke = std::max(1, S(1));
    const int span = S(10);
    const int half = span / 2;
    auto caption_hover_bg = [&](const RECT& r, Hit::Kind kind, COLORREF hover_bg, COLORREF pressed_bg) {
        if (hover_.kind != kind)
            return;
        const bool pressed = pressed_.kind == kind;
        c.fill_rect(r.left, r.top, r.right, r.bottom, pressed ? pressed_bg : hover_bg);
    };
    auto glyph_outline = [&](int l, int t, int rr, int b, COLORREF col) {
        c.fill_rect(l, t, rr, t + stroke, col);
        c.fill_rect(l, b - stroke, rr, b, col);
        c.fill_rect(l, t, l + stroke, b, col);
        c.fill_rect(rr - stroke, t, rr, b, col);
    };
    {
        const RECT r = layout_.caption_close;
        const bool hovered = hover_.kind == Hit::Kind::CaptionClose;
        const bool pressed = pressed_.kind == Hit::Kind::CaptionClose && hovered;
        if (hovered) {
            const int corner = window_maximized_ ? 0 : S(kWindowCornerRadius);
            c.fill_rect_top_right_rounded(r.left, r.top, r.right, r.bottom, corner,
                                          pressed ? theme_.caption_close_pressed : theme_.caption_close_hover);
        }
        const int cx = (r.left + r.right) / 2;
        const int cy = (r.top + r.bottom) / 2;
        const COLORREF glyph = hovered ? theme_.caption_close_glyph : cap_color;
        const int xth = std::max(1, static_cast<int>(std::lround(S(1) * 1.15)));
        c.line(cx - half, cy - half, cx + half, cy + half, xth, glyph);
        c.line(cx + half, cy - half, cx - half, cy + half, xth, glyph);
    }
    {
        const RECT r = layout_.caption_min;
        caption_hover_bg(r, Hit::Kind::CaptionMin, theme_.caption_hover, theme_.caption_pressed);
        const int cx = (r.left + r.right) / 2;
        const int cy = (r.top + r.bottom) / 2;
        const int t = cy - (stroke + 1) / 2;
        c.fill_rect(cx - half, t, cx + half, t + stroke, cap_color);
    }
    {
        const RECT r = layout_.caption_max;
        caption_hover_bg(r, Hit::Kind::CaptionMax, theme_.caption_hover, theme_.caption_pressed);
        const int cx = (r.left + r.right) / 2;
        const int cy = (r.top + r.bottom) / 2;
        if (window_maximized_) {
            // Restore glyph: back window top-right (top/right + stubs) and front window.
            const int off = S(2);
            const int back_l = cx - half + off;
            const int back_t = cy - half;
            const int back_r = cx + half;
            const int back_b = cy + half - off;
            c.fill_rect(back_l, back_t, back_r, back_t + stroke, cap_color);
            c.fill_rect(back_r - stroke, back_t, back_r, back_b, cap_color);
            c.fill_rect(back_l, back_t, back_l + stroke, back_t + S(3), cap_color);
            c.fill_rect(back_l, back_b - stroke, back_l + S(3), back_b, cap_color);
            const int front_l = cx - half;
            const int front_t = cy - half + off;
            const int front_r = cx + half - off;
            const int front_b = cy + half;
            glyph_outline(front_l, front_t, front_r, front_b, cap_color);
        } else {
            glyph_outline(cx - half, cy - half, cx + half, cy + half, cap_color);
        }
    }
}

void ExplorerApp::paint_nav_row(Canvas& c)
{
    if (tabs_.empty())
        return;
    const TabState& t = tab();
    const int cy = S(kTabStripH + kNavBtnY + kNavBtn / 2);
    auto nav_button = [&](Hit::Kind kind, const RECT& r, wchar_t code, bool enabled) {
        if (enabled && hover_.kind == kind)
            c.round_fill(r.left + S(2), r.top + S(2), r.right - S(2), r.bottom - S(2), S(4), theme_.cmd_hover);
        // 12 px Fluent glyph centered in the 36x36 hit target (lighter than the 16 px toolbar icons).
        draw_glyph(c, fonts_.glyph_small, code, r, enabled ? theme_.cmd_icon : theme_.cmd_disabled_icon);
    };
    nav_button(Hit::Kind::Back, layout_.back, glyph::Back, !t.back.empty());
    nav_button(Hit::Kind::Forward, layout_.forward, glyph::Forward, !t.forward.empty());
    const bool can_up = !core::parent_path(t.path).empty();
    nav_button(Hit::Kind::Up, layout_.up, glyph::Up, can_up);
    if (picker_mode_ == 0)
        nav_button(Hit::Kind::Refresh, layout_.refresh, glyph::Refresh, true);

    draw_field(c, layout_.address, path_edit_active_);
    const RECT addr = layout_.address;
    const int inner_l = addr.left + S(12);
    const int inner_r = addr.right - S(8);
    if (path_edit_active_) {
        const int clear_w = S(28);
        const int text_r = inner_r - clear_w;
        const std::wstring& shown = path_edit_text_;
        const bool all_selected = path_edit_replace_ && !shown.empty();
        if (shown.empty()) {
            c.text(fonts_.breadcrumb, L"Type a path", RECT{ inner_l, addr.top, text_r, addr.bottom },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.search_placeholder);
            const int caret_x = inner_l;
            if (caret_visible())
                c.fill_rect(caret_x, addr.top + S(7), caret_x + std::max(1, S(1)), addr.bottom - S(9), theme_.text);
        } else {
            const int tw = static_cast<int>(text_measure(fonts_.breadcrumb, shown).cx);
            const int avail = text_r - inner_l;
            if (all_selected) {
                const int sel_w = std::max(S(4), std::min(tw, avail));
                c.fill_rect(inner_l - S(2), addr.top + S(4), inner_l + sel_w + S(2), addr.bottom - S(4),
                            theme_.edit_selection);
                c.text(fonts_.breadcrumb, shown, RECT{ inner_l, addr.top, text_r, addr.bottom },
                       DT_LEFT | DT_END_ELLIPSIS, theme_.edit_selection_text);
            } else if (tw <= avail - S(2)) {
                c.text(fonts_.breadcrumb, shown, RECT{ inner_l, addr.top, text_r, addr.bottom },
                       DT_LEFT | DT_END_ELLIPSIS, theme_.text);
                const int caret_x = inner_l + tw + S(1);
                if (caret_visible())
                    c.fill_rect(caret_x, addr.top + S(7), caret_x + std::max(1, S(1)), addr.bottom - S(9), theme_.text);
            } else {
                c.text(fonts_.breadcrumb, shown, RECT{ inner_l, addr.top, text_r, addr.bottom },
                       DT_RIGHT | DT_END_ELLIPSIS, theme_.text);
                if (caret_visible())
                    c.fill_rect(text_r, addr.top + S(7), text_r + std::max(1, S(1)), addr.bottom - S(9), theme_.text);
            }
        }
        // Clear "x" right button.
        const int cs = S(12);
        const int ccx = addr.right - S(18);
        draw_icon(c, IconId::CloseIcon, ccx - cs / 2, cy - cs / 2, cs, theme_.text_secondary, theme_.text_secondary,
                  &fonts_);
    } else {
        // Leading monochrome monitor glyph (still clickable -> This PC).
        const RECT ic = layout_.address_icon;
        if (!rect_empty(ic))
            draw_glyph(c, fonts_.glyph, glyph::Monitor, ic, theme_.breadcrumb_text);
        const int cs = S(12);
        for (size_t i = 0; i < layout_.crumbs.size(); ++i) {
            const Crumb& cr = layout_.crumbs[i];
            if (cr.chevron_before) {
                const bool chev_hot = cr.has_chevron && hover_.kind == Hit::Kind::CrumbChevron &&
                                      hover_.index == static_cast<int>(i);
                if (chev_hot)
                    c.round_fill(cr.chevron.left, cr.chevron.top, cr.chevron.right, cr.chevron.bottom, S(4),
                                 theme_.cmd_hover);
                const int ccx = cr.has_chevron ? (cr.chevron.left + cr.chevron.right) / 2 : cr.rect.left - S(10);
                const RECT gr{ ccx - cs / 2, cy - cs / 2, ccx + cs / 2, cy + cs / 2 };
                draw_glyph(c, fonts_.glyph_small, glyph::ChevronRight, gr,
                           chev_hot ? theme_.text : theme_.breadcrumb_chevron);
            }
            const bool hovered = !cr.is_ellipsis && hover_.kind == Hit::Kind::Crumb && hover_.index == static_cast<int>(i);
            if (hovered)
                c.round_fill(cr.rect.left, cr.rect.top, cr.rect.right, cr.rect.bottom, S(4), theme_.cmd_hover);
            const std::wstring label = cr.is_ellipsis ? std::wstring(L"\u2026") : cr.label;
            c.text(fonts_.breadcrumb, label, cr.rect, DT_LEFT | DT_END_ELLIPSIS, theme_.breadcrumb_text);
        }
        // Trailing chevron after the last segment (subfolders dropdown; rect from layout).
        if (!rect_empty(layout_.crumb_trailing_chevron)) {
            const RECT tr = layout_.crumb_trailing_chevron;
            const int trail_index = static_cast<int>(layout_.crumbs.size());
            const bool chev_hot = hover_.kind == Hit::Kind::CrumbChevron && hover_.index == trail_index;
            if (chev_hot)
                c.round_fill(tr.left, tr.top, tr.right, tr.bottom, S(4), theme_.cmd_hover);
            const int ccx = (tr.left + tr.right) / 2;
            const RECT gr{ ccx - cs / 2, cy - cs / 2, ccx + cs / 2, cy + cs / 2 };
            draw_glyph(c, fonts_.glyph_small, glyph::ChevronRight, gr,
                       chev_hot ? theme_.text : theme_.breadcrumb_chevron);
        }
    }

    // Search box.
    draw_field(c, layout_.search, search_focus_);
    const RECT sr = layout_.search;
    const int text_l = sr.left + S(12);
    const bool has_query = !t.search.empty();
    const RECT go = layout_.search_go;
    const int text_r = has_query ? layout_.search_clear.left - S(2) : go.left - S(4);
    if (!has_query) {
        const std::wstring placeholder = L"Search " + folder_title();
        c.text(fonts_.breadcrumb, placeholder, RECT{ text_l, sr.top, text_r, sr.bottom },
               DT_LEFT | DT_END_ELLIPSIS, theme_.search_placeholder);
        if (search_focus_ && caret_visible())
            c.fill_rect(text_l, sr.top + S(7), text_l + std::max(1, S(1)), sr.bottom - S(9), theme_.text);
    } else if (search_focus_ && search_replace_) {
        const int tw = static_cast<int>(text_measure(fonts_.breadcrumb, t.search).cx);
        const int avail = text_r - text_l;
        const int sel_w = std::max(S(4), std::min(tw, avail));
        c.fill_rect(text_l - S(2), sr.top + S(4), text_l + sel_w + S(2), sr.bottom - S(4), theme_.edit_selection);
        c.text(fonts_.breadcrumb, t.search, RECT{ text_l, sr.top, text_r, sr.bottom },
               DT_LEFT | DT_END_ELLIPSIS, theme_.edit_selection_text);
    } else {
        c.text(fonts_.breadcrumb, t.search, RECT{ text_l, sr.top, text_r, sr.bottom },
               DT_LEFT | DT_END_ELLIPSIS, theme_.text);
        if (search_focus_) {
            const int tw = static_cast<int>(text_measure(fonts_.breadcrumb, t.search).cx);
            const int caret_x = std::min(text_r - S(1), text_l + tw + S(1));
            if (caret_visible())
                c.fill_rect(caret_x, sr.top + S(7), caret_x + std::max(1, S(1)), sr.bottom - S(9), theme_.text);
        }
    }
    // Magnifier button (always available): commits the search.
    if (hover_.kind == Hit::Kind::SearchGo)
        c.round_fill(go.left + S(2), go.top + S(2), go.right - S(2), go.bottom - S(2), S(4), theme_.cmd_hover);
    const int ms = S(16);
    const RECT mr{ (go.left + go.right) / 2 - ms / 2, cy - ms / 2, (go.left + go.right) / 2 + ms / 2,
                   cy + ms / 2 };
    draw_glyph(c, fonts_.glyph, glyph::Search, mr, theme_.breadcrumb_chevron);
    if (has_query) {
        const RECT clr = layout_.search_clear;
        if (hover_.kind == Hit::Kind::SearchClear)
            c.round_fill(clr.left + S(2), clr.top + S(2), clr.right - S(2), clr.bottom - S(2), S(4), theme_.cmd_hover);
        const int cs = S(12);
        const RECT cr{ (clr.left + clr.right) / 2 - cs / 2, cy - cs / 2, (clr.left + clr.right) / 2 + cs / 2,
                       cy + cs / 2 };
        draw_glyph(c, fonts_.glyph_small, glyph::Cancel, cr, theme_.text_secondary);
    }
}

void ExplorerApp::paint_command_bar(Canvas& c)
{
    if (tabs_.empty() || rect_empty(layout_.btn_new))
        return;
    const RECT nb = layout_.btn_new;
    const int cy = (nb.top + nb.bottom) / 2;
    const bool new_enabled = cmd_new_enabled();
    const bool sel_enabled = cmd_selection_enabled();
    const bool paste_enabled = cmd_paste_enabled();
    const bool rename_enabled = cmd_rename_enabled();
    const int isz = S(16);
    auto pill_bg = [&](const RECT& r, bool active) {
        if (active)
            c.round_fill(r.left, r.top, r.right, r.bottom, S(4), theme_.cmd_hover);
    };
    // Real Explorer toolbar glyphs (Segoe Fluent Icons, monochrome) at ~16 px logical.
    auto glyph_only = [&](Hit::Kind kind, const RECT& r, wchar_t code, bool enabled) {
        if (enabled && hover_.kind == kind && !rect_empty(r))
            pill_bg(r, true);
        const int gs = S(16);
        const int cx_btn = static_cast<int>((r.left + r.right) / 2);
        const RECT gr{ cx_btn - gs / 2, cy - gs / 2, cx_btn + gs / 2, cy + gs / 2 };
        draw_glyph(c, fonts_.glyph, code, gr, enabled ? theme_.cmd_icon : theme_.cmd_disabled_icon);
    };
    auto text_pill_glyph = [&](Hit::Kind kind, const RECT& r, wchar_t code, const wchar_t* label, bool enabled,
                               bool show_chevron, bool compact_icon_only) {
        if (rect_empty(r))
            return;
        if (enabled && hover_.kind == kind)
            pill_bg(r, true);
        const int ix = compact_icon_only ? (r.left + r.right) / 2 - isz / 2 : r.left + S(kCmdPadX);
        draw_glyph(c, fonts_.glyph, code, RECT{ ix, cy - isz / 2, ix + isz, cy + isz / 2 },
                   enabled ? theme_.cmd_icon : theme_.cmd_disabled_icon);
        if (compact_icon_only)
            return;
        const int lx = ix + isz + S(4);
        const int lw = static_cast<int>(text_measure(fonts_.cmd, label).cx);
        c.text(fonts_.cmd, label, RECT{ lx, r.top, lx + lw + S(2), r.bottom }, DT_LEFT | DT_END_ELLIPSIS,
               enabled ? theme_.cmd_text : theme_.text_disabled);
        if (show_chevron) {
            const int cs = S(kCmdChevronSize);
            const int cl = lx + lw + S(kCmdChevronGap);
            draw_glyph(c, fonts_.glyph_small, glyph::ChevronDown,
                       RECT{ cl, cy - cs / 2, cl + cs, cy + cs / 2 },
                       enabled ? theme_.cmd_icon : theme_.cmd_disabled_icon);
        }
    };

    // New (+ circle, monochrome; disabled on This PC).
    const bool new_active = (!menus_.empty() && menus_[0].kind == MenuKind::New) ||
                            (hover_.kind == Hit::Kind::CmdNew && new_enabled);
    if (new_active)
        pill_bg(nb, true);
    const int nix = nb.left + S(kCmdPadX);
    draw_glyph(c, fonts_.glyph, glyph::AddCircle, RECT{ nix, cy - isz / 2, nix + isz, cy + isz / 2 },
               new_enabled ? theme_.cmd_icon : theme_.cmd_disabled_icon);
    const int nlx = nix + isz + S(4);
    const int nlw = static_cast<int>(text_measure(fonts_.cmd, L"New").cx);
    c.text(fonts_.cmd, L"New", RECT{ nlx, nb.top, nlx + nlw + S(2), nb.bottom }, DT_LEFT | DT_END_ELLIPSIS,
           new_enabled ? theme_.cmd_text : theme_.text_disabled);
    {
        const int cs = S(kCmdChevronSize);
        const int cl = nlx + nlw + S(2);
        draw_glyph(c, fonts_.glyph_small, glyph::ChevronDown,
                   RECT{ cl, cy - cs / 2, cl + cs, cy + cs / 2 },
                   new_enabled ? theme_.cmd_icon : theme_.cmd_disabled_icon);
    }

    glyph_only(Hit::Kind::CmdCut, layout_.btn_cut, glyph::Cut, sel_enabled);
    glyph_only(Hit::Kind::CmdCopy, layout_.btn_copy, glyph::Copy, sel_enabled);
    glyph_only(Hit::Kind::CmdPaste, layout_.btn_paste, glyph::Paste, paste_enabled);
    glyph_only(Hit::Kind::CmdRename, layout_.btn_rename, glyph::Rename, rename_enabled);
    glyph_only(Hit::Kind::CmdShare, layout_.btn_share, glyph::Share, sel_enabled);
    glyph_only(Hit::Kind::CmdDelete, layout_.btn_delete, glyph::Delete, sel_enabled);
    if (!rect_empty(layout_.btn_empty_bin) || !rect_empty(layout_.btn_restore_all)) {
        text_pill_glyph(Hit::Kind::CmdEmptyBin, layout_.btn_empty_bin, glyph::Delete,
                        L"Empty Recycle Bin", cmd_empty_bin_enabled(), false, false);
        text_pill_glyph(Hit::Kind::CmdRestoreAll, layout_.btn_restore_all, glyph::Refresh,
                        L"Restore all items", cmd_restore_all_enabled(), false, false);
    }

    const int sep_top = nb.top + S(2);
    const int sep_bottom = nb.bottom - S(2);
    draw_separator_v(c, (nb.right + layout_.btn_cut.left) / 2 - S(1), sep_top, sep_bottom);
    draw_separator_v(c, (layout_.btn_delete.right + layout_.btn_sort.left) / 2 - S(1), sep_top, sep_bottom);

    // Sort and View always stay visible, then contextual groups, then overflow.
    int group_right = layout_.btn_view.right;
    if (!rect_empty(layout_.btn_sort)) {
        const bool sort_active = (!menus_.empty() && menus_[0].kind == MenuKind::Sort);
        const bool view_active = (!menus_.empty() && menus_[0].kind == MenuKind::View);
        if (sort_active)
            pill_bg(layout_.btn_sort, true);
        if (view_active)
            pill_bg(layout_.btn_view, true);
        text_pill_glyph(Hit::Kind::CmdSort, layout_.btn_sort, glyph::Sort, L"Sort", true, true,
                        layout_.cmd_compact_pills);
        text_pill_glyph(Hit::Kind::CmdView, layout_.btn_view, glyph::ViewList, L"View", true, true,
                        layout_.cmd_compact_pills);
        if (layout_.show_image_actions) {
            text_pill_glyph(Hit::Kind::CmdSetBg, layout_.btn_set_bg, glyph::Picture, L"Set as background",
                            true, false, false);
            text_pill_glyph(Hit::Kind::CmdRotateLeft, layout_.btn_rotate_left, glyph::RotateLeft, L"Rotate left",
                            true, false, false);
            text_pill_glyph(Hit::Kind::CmdRotateRight, layout_.btn_rotate_right, glyph::RotateRight,
                            L"Rotate right", true, false, false);
            group_right = layout_.btn_rotate_right.right;
        } else if (layout_.show_zip_actions) {
            text_pill_glyph(Hit::Kind::CmdExtractAll, layout_.btn_extract_all, glyph::ZipFolder, L"Extract all",
                            true, false, false);
            group_right = layout_.btn_extract_all.right;
        }
        if (in_recycle_bin() && !rect_empty(layout_.btn_restore_all))
            group_right = layout_.btn_restore_all.right;
        draw_separator_v(c, (group_right + layout_.btn_more.left) / 2 - S(1), sep_top, sep_bottom);
    }

    // More "..." Fluent glyph (E712), monochrome.
    {
        const RECT r = layout_.btn_more;
        const bool active = (!menus_.empty() && menus_[0].kind == MenuKind::More) || hover_.kind == Hit::Kind::CmdMore;
        if (active)
            pill_bg(r, true);
        draw_glyph(c, fonts_.glyph, glyph::More, r, theme_.cmd_icon);
    }

    // Terminal toggle (left of Preview; right-click opens the PowerShell / Terminal menu).
    if (!rect_empty(layout_.btn_terminal)) {
        const RECT r = layout_.btn_terminal;
        const bool active = terminal_visible();
        const bool hovered = hover_.kind == Hit::Kind::CmdTerminal ||
                             (!menus_.empty() && menus_[0].kind == MenuKind::TerminalMenu);
        if (active || hovered)
            pill_bg(r, true);
        const int ix = r.left + S(kCmdPadX);
        draw_glyph(c, fonts_.glyph, glyph::Terminal, RECT{ ix, cy - isz / 2, ix + isz, cy + isz / 2 },
                   active ? theme_.accent : theme_.cmd_icon);
        const int lx = ix + isz + S(5);
        c.text(fonts_.cmd, L"Terminal", RECT{ lx, r.top, r.right - S(4), r.bottom }, DT_LEFT | DT_END_ELLIPSIS,
               theme_.cmd_text);
    }

    // Preview toggle (right aligned).
    {
        const RECT r = layout_.btn_preview;
        const bool active = preview_pane_;
        const bool hovered = hover_.kind == Hit::Kind::CmdPreview;
        if (active || hovered)
            pill_bg(r, true);
        const int ix = r.left + S(kCmdPadX);
        draw_glyph(c, fonts_.glyph, glyph::PreviewPane, RECT{ ix, cy - isz / 2, ix + isz, cy + isz / 2 },
                   active ? theme_.accent : theme_.cmd_icon);
        const int lx = ix + isz + S(5);
        c.text(fonts_.cmd, L"Preview", RECT{ lx, r.top, r.right - S(4), r.bottom }, DT_LEFT | DT_END_ELLIPSIS,
               theme_.cmd_text);
    }
}

void ExplorerApp::paint_picker_command_bar(Canvas& c)
{
    if (tabs_.empty() || rect_empty(layout_.picker_organize))
        return;
    const int cy = (layout_.picker_organize.top + layout_.picker_organize.bottom) / 2;
    auto pill = [&](const RECT& r, bool active) {
        if (active)
            c.round_fill(r.left, r.top, r.right, r.bottom, S(4), theme_.cmd_hover);
    };
    auto menu_open = [&](MenuKind kind) { return !menus_.empty() && menus_[0].kind == kind; };

    // Organize dropdown: label + chevron.
    {
        const RECT r = layout_.picker_organize;
        const bool active = menu_open(MenuKind::PickerOrganize) || hover_.kind == Hit::Kind::PickerOrganize;
        pill(r, active);
        const int lx = r.left + S(12);
        const int tw = static_cast<int>(text_measure(fonts_.cmd, L"Organize").cx);
        c.text(fonts_.cmd, L"Organize", RECT{ lx, r.top, lx + tw + S(2), r.bottom },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, theme_.cmd_text);
        const int cs = S(12);
        const int cl = lx + tw + S(4);
        draw_glyph(c, fonts_.glyph_small, glyph::ChevronDown,
                   RECT{ cl, cy - cs / 2, cl + cs, cy + cs / 2 }, theme_.cmd_icon);
    }
    // New folder: folder glyph + label.
    {
        const RECT r = layout_.picker_new_folder;
        const bool active = hover_.kind == Hit::Kind::PickerNewFolder;
        pill(r, active);
        const int isz = S(16);
        const int ix = r.left + S(10);
        draw_glyph(c, fonts_.glyph, glyph::Folder, RECT{ ix, cy - isz / 2, ix + isz, cy + isz / 2 },
                   theme_.cmd_icon);
        const int lx = ix + isz + S(6);
        c.text(fonts_.cmd, L"New folder", RECT{ lx, r.top, r.right - S(4), r.bottom },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.cmd_text);
    }
    // View/layout dropdown (icon + chevron only, as in the compact dialog).
    {
        const RECT r = layout_.picker_view;
        const bool active = menu_open(MenuKind::View) || hover_.kind == Hit::Kind::PickerView;
        pill(r, active);
        const int isz = S(16);
        const int cs = S(10);
        const int total = isz + S(2) + cs;
        const int ix = r.left + (static_cast<int>(r.right - r.left) - total) / 2;
        draw_glyph(c, fonts_.glyph, glyph::ViewList, RECT{ ix, cy - isz / 2, ix + isz, cy + isz / 2 },
                   theme_.cmd_icon);
        const int cl = ix + isz + S(2);
        draw_glyph(c, fonts_.glyph_small, glyph::ChevronDown,
                   RECT{ cl, cy - cs / 2, cl + cs, cy + cs / 2 }, theme_.cmd_icon);
    }
}

void ExplorerApp::paint_picker_footer(Canvas& c)
{
    const RECT f = layout_.picker_footer;
    if (rect_empty(f))
        return;
    c.fill_rect(f.left, f.top, f.right, f.bottom, theme_.dialog_bg);
    c.fill_rect(f.left, f.top, f.right, f.top + std::max(1, S(1)), theme_.separator);

    // Row 1: label + full-width field (+ file type/filter dropdown for files and save).
    const std::wstring label_text = picker_mode_ == static_cast<int>(core::PickerMode::PickFolder)
                                        ? L"Folder:"
                                        : L"File name:";
    c.text(fonts_.app_body, label_text, layout_.picker_label,
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text);
    draw_field(c, layout_.picker_field, picker_field_focus_);
    {
        const RECT r = layout_.picker_field;
        const int inner_l = r.left + S(10);
        const int inner_r = r.right - S(10);
        const std::wstring& shown = picker_field_text_;
        if (shown.empty()) {
            if (picker_field_focus_ && caret_visible())
                c.fill_rect(inner_l, r.top + S(7), inner_l + std::max(1, S(1)), r.bottom - S(7), theme_.text);
        } else {
            const int tw = static_cast<int>(text_measure(fonts_.app_body, shown).cx);
            const int avail = inner_r - inner_l;
            if (picker_field_replace_ && picker_field_focus_ && tw > 0) {
                const int sel_w = std::max(S(4), std::min(tw, avail));
                c.fill_rect(inner_l - S(2), r.top + S(4), inner_l + sel_w + S(2), r.bottom - S(4),
                            theme_.edit_selection);
                c.text(fonts_.app_body, shown, RECT{ inner_l, r.top, inner_r, r.bottom },
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                       theme_.edit_selection_text);
            } else if (tw <= avail - S(2)) {
                c.text(fonts_.app_body, shown, RECT{ inner_l, r.top, inner_r, r.bottom },
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX,
                       picker_field_focus_ ? theme_.text : theme_.menu_text);
                if (picker_field_focus_ && caret_visible())
                    c.fill_rect(inner_l + tw + S(1), r.top + S(7),
                                inner_l + tw + S(1) + std::max(1, S(1)), r.bottom - S(7), theme_.text);
            } else {
                c.text(fonts_.app_body, shown, RECT{ inner_l, r.top, inner_r, r.bottom },
                       DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                       picker_field_focus_ ? theme_.text : theme_.menu_text);
                if (picker_field_focus_ && caret_visible())
                    c.fill_rect(inner_r, r.top + S(7), inner_r + std::max(1, S(1)), r.bottom - S(7), theme_.text);
            }
        }
    }
    if (!rect_empty(layout_.picker_filter) && !picker_request_.filters.empty()) {
        const int fi = std::clamp(picker_filter_index_, 0,
                                  static_cast<int>(picker_request_.filters.size()) - 1);
        const bool menu_open = !menus_.empty() && menus_[0].kind == MenuKind::PickerFilter;
        draw_field(c, layout_.picker_filter, menu_open);
        const RECT r = layout_.picker_filter;
        const int cs = S(12);
        const int cx_right = r.right - S(14);
        c.text(fonts_.app_body, picker_request_.filters[static_cast<size_t>(fi)].name,
               RECT{ r.left + S(10), r.top, cx_right - cs / 2 - S(4), r.bottom },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
        const int cy = (r.top + r.bottom) / 2;
        draw_glyph(c, fonts_.glyph_small, glyph::ChevronDown,
                   RECT{ cx_right - cs / 2, cy - cs / 2, cx_right + cs / 2, cy + cs / 2 }, theme_.cmd_icon);
    }

    // Inline footer buttons: Cancel first, then the primary Open/Save action.
    auto pbutton = [&](const RECT& r, const std::wstring& label, bool primary, Hit::Kind kind) {
        if (rect_empty(r))
            return;
        const bool hot = hover_.kind == kind;
        const COLORREF fill = primary
            ? (hot ? theme_.accent_pressed : theme_.accent)
            : (hot ? theme_.cmd_hover : theme_.dialog_bg);
        const COLORREF edge = primary ? fill : theme_.dialog_border;
        c.boxed(r.left, r.top, r.right, r.bottom, S(4), fill, edge);
        c.text(fonts_.tab, label.c_str(), r,
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
               primary ? theme_.on_accent : theme_.menu_text);
    };
    pbutton(layout_.picker_cancel, L"Cancel", false, Hit::Kind::PickerCancel);
    pbutton(layout_.picker_select, picker_ok_label(), true, Hit::Kind::PickerSelect);
}

void ExplorerApp::paint_picker_overlays(Canvas& c)
{
    if (picker_help_active_) {
        const RECT p = layout_.picker_help_rect;
        if (!rect_empty(p)) {
            c.round_fill(p.left, p.top, p.right, p.bottom, S(8), theme_.dialog_bg);
            stroke_rect(c, p, std::max(1, S(1)), theme_.dialog_border);
            const int l = p.left + S(20);
            const int r = p.right - S(20);
            c.text(fonts_.display, L"File picker help", RECT{ l, p.top + S(16), r, p.top + S(44) },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, theme_.menu_text);
            const int line_h = S(24);
            int y = p.top + S(56);
            auto line = [&](const wchar_t* s) {
                c.text(fonts_.body, s, RECT{ l, y, r, y + line_h },
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text);
                y += line_h;
            };
            line(L"Select a file or folder from the list, then choose the action button.");
            line(L"Type a name or path in the File name / Folder field.");
            line(L"Organize: cut, copy, paste, rename, delete, select all, refresh.");
            line(L"New folder creates a folder here; the view button changes layout.");
            line(L"Double-click a folder to open it; press Esc to cancel.");
            const RECT b = layout_.picker_help_close;
            if (!rect_empty(b)) {
                const bool hot = hover_.kind == Hit::Kind::PickerHelpClose;
                c.boxed(b.left, b.top, b.right, b.bottom, S(4), hot ? theme_.cmd_hover : theme_.dialog_bg,
                        theme_.dialog_border);
                c.text(fonts_.body_strong, L"Close", b,
                       DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, theme_.menu_text);
            }
        }
    }
    if (picker_overwrite_active_) {
        const RECT p = layout_.picker_overwrite_rect;
        if (!rect_empty(p)) {
            c.round_fill(p.left, p.top, p.right, p.bottom, S(8), theme_.dialog_bg);
            stroke_rect(c, p, std::max(1, S(1)), theme_.dialog_border);
            const int l = p.left + S(20);
            const int r = p.right - S(20);
            c.text(fonts_.display, L"Confirm Save As", RECT{ l, p.top + S(16), r, p.top + S(44) },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, theme_.menu_text);
            const std::wstring name = core::file_name(picker_overwrite_path_);
            c.text(fonts_.body, L"\"" + name + L"\" already exists.", RECT{ l, p.top + S(52), r, p.top + S(76) },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text);
            c.text(fonts_.body, L"Do you want to replace it?", RECT{ l, p.top + S(76), r, p.top + S(100) },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, theme_.text);
            auto ow_button = [&](const RECT& b, const wchar_t* label, bool primary, Hit::Kind kind) {
                if (rect_empty(b))
                    return;
                const bool hot = hover_.kind == kind;
                const COLORREF fill = primary ? (hot ? theme_.accent_pressed : theme_.accent)
                                              : (hot ? theme_.cmd_hover : theme_.dialog_bg);
                c.boxed(b.left, b.top, b.right, b.bottom, S(4), fill,
                        primary ? fill : theme_.dialog_border);
                c.text(fonts_.body_strong, label, b,
                       DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX,
                       primary ? theme_.on_accent : theme_.menu_text);
            };
            ow_button(layout_.picker_overwrite_yes, L"Yes", true, Hit::Kind::PickerOverwriteYes);
            ow_button(layout_.picker_overwrite_no, L"No", false, Hit::Kind::PickerOverwriteNo);
        }
    }
}

void ExplorerApp::paint_drag_overlay(Canvas& c)
{
    if (!item_drag_active_)
        return;
    const bool over = item_drag_over_sidebar_ && show_nav_pane_;
    const bool over_recycle = over && item_drag_over_recycle_;
    if (over_recycle) {
        // Highlight only the Recycle Bin sidebar row (standard drop target feedback).
        for (const auto& row : layout_.nav_rows) {
            if (row.kind != NavRow::Kind::Recycle)
                continue;
            const int l = static_cast<int>(row.rect.left);
            const int r = static_cast<int>(row.rect.right);
            const int t = static_cast<int>(row.rect.top);
            const int b = static_cast<int>(row.rect.bottom);
            c.round_fill(l, t, r, b, S(4), blend_color(theme_.base, theme_.accent, 0.22));
            c.boxed(l, t, r, b, S(4), theme_.accent, theme_.accent);
            break;
        }
    } else if (over) {
        const RECT n = layout_.nav_pane;
        const int l = static_cast<int>(n.left) + S(1);
        const int r = static_cast<int>(n.right) - S(1);
        c.fill_rect_alpha(l, n.top, r, n.bottom, theme_.accent, 28);
        const int th = std::max(1, S(2));
        c.fill_rect(l, n.top, r, n.top + th, theme_.accent);
        c.fill_rect(l, n.bottom - th, r, n.bottom, theme_.accent);
        c.fill_rect(l, n.top, l + th, n.bottom, theme_.accent);
        c.fill_rect(r - th, n.top, r, n.bottom, theme_.accent);
    }
    const int count = static_cast<int>(item_drag_paths_.size());
    std::wstring label = over_recycle
                             ? (count == 1 ? std::wstring(L"Move to Recycle Bin")
                                           : L"Move " + std::to_wstring(count) + L" items to Recycle Bin")
                             : (count == 1 ? std::wstring(L"Pin to Quick access")
                                           : L"Pin " + std::to_wstring(count) + L" items to Quick access");
    const int tw = static_cast<int>(text_measure(fonts_.body, label).cx);
    const int bw = tw + S(24);
    const int bh = S(30);
    int x = item_drag_pos_.x + S(14);
    int y = item_drag_pos_.y + S(14);
    x = std::clamp(x, S(4), std::max(S(4), client_w_ - bw - S(4)));
    y = std::clamp(y, S(4), std::max(S(4), client_h_ - bh - S(4)));
    c.boxed(x, y, x + bw, y + bh, S(6), theme_.menu_bg,
            over ? theme_.accent : theme_.dialog_border);
    c.text(fonts_.body, label, RECT{ x, y, x + bw, y + bh },
           DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, theme_.menu_text);
}

void ExplorerApp::paint_nav_pane(Canvas& c)
{
    if (tabs_.empty() || !show_nav_pane_)
        return;
    // Right divider between nav pane and content (layout-driven so drag resizing tracks it).
    const int pane_r = static_cast<int>(layout_.nav_pane.right);
    const int div_x = pane_r;
    c.fill_rect(div_x, layout_.nav_pane.top, div_x + S(1), layout_.nav_pane.bottom, theme_.nav_divider);
    if (layout_.has_nav_sep) {
        c.fill_rect(S(6), layout_.nav_sep_y, pane_r - S(6), layout_.nav_sep_y + std::max(1, S(1)),
                    theme_.nav_section_sep);
    }
    c.set_clip(layout_.nav_pane.left, layout_.nav_pane.top, layout_.nav_pane.right, layout_.nav_pane.bottom);
    for (size_t i = 0; i < layout_.nav_rows.size(); ++i) {
        const NavRow& row = layout_.nav_rows[i];
        const int cy = (row.rect.top + row.rect.bottom) / 2;
        if (row.selected) {
            c.boxed(row.rect.left, row.rect.top, row.rect.right, row.rect.bottom, 0, theme_.nav_sel_fill,
                    theme_.nav_sel_border);
        } else if (hover_.kind == Hit::Kind::NavRow && hover_.index == static_cast<int>(i)) {
            c.fill_rect(row.rect.left, row.rect.top, row.rect.right, row.rect.bottom,
                        blend_color(theme_.content, theme_.text, 0.05));
        }
        if (picker_mode_ == 0 && nav_focus_ == static_cast<int>(i)) {
            // Keyboard focus ring while the navigation pane owns the keyboard (F6/Tab/click).
            c.boxed(row.rect.left, row.rect.top, row.rect.right, row.rect.bottom, 0,
                    row.selected ? theme_.nav_sel_fill : blend_color(theme_.content, theme_.text, 0.05),
                    theme_.focus_border);
        }
        // Disclosure chevron (8 px) only while the pointer is over the nav pane.
        if (nav_hover_ && row.show_chevron) {
            const int gs = S(12);
            const wchar_t code = (row.kind == NavRow::Kind::ThisPc && this_pc_expanded_) ? glyph::ChevronDown
                                                                                         : glyph::ChevronRight;
            draw_glyph(c, fonts_.glyph_small, code,
                       RECT{ S(10), cy - gs / 2, S(10) + gs, cy + gs / 2 }, theme_.nav_chevron);
        }
        const bool compact = compact_view_;
        const int base_icon_x = S(35);
        const int base_text_x = S(55);
        int text_x = base_text_x;
        int text_r = pane_r - S(8);
        const int isz = S(16);
        const int iy = cy - isz / 2;
        // Real shell icons (IShellItemImageFactory via IconProvider); the vector artwork only
        // draws while the shell icon is pending or when the shell lookup fails/harness fake.
        switch (row.kind) {
        case NavRow::Kind::Quick:
            if (row.is_file) {
                if (!draw_shell_folder_icon(c, row.icon_path, row.label, base_icon_x, iy, isz, false, false,
                                            core::is_image_file(row.label))) {
                    core::FileEntry fe;
                    fe.name = row.label;
                    fe.path = row.path;
                    fe.is_dir = false;
                    fe.is_image = core::is_image_file(row.label);
                    draw_file_icon_fallback(c, fe, base_icon_x, iy, isz, &fonts_);
                }
            } else if (!draw_shell_folder_icon(c, row.icon_path, row.label, base_icon_x, iy, isz, false)) {
                draw_quick_access_icon(c, row.folder_kind, base_icon_x, iy, isz);
            }
            if (!compact && picker_mode_ == 0) {
                text_r = pane_r - S(28);
                draw_icon(c, IconId::PinIcon, pane_r - S(26), cy - S(5), S(11), theme_.nav_pin, theme_.nav_pin,
                          &fonts_);
            }
            break;
        case NavRow::Kind::OneDrive:
            if (!draw_shell_folder_icon(c, row.icon_path, row.label, base_icon_x, iy, isz, false))
                draw_glyph(c, fonts_.glyph, glyph::Folder,
                           RECT{ base_icon_x, iy, base_icon_x + isz, iy + isz }, theme_.accent);
            break;
        case NavRow::Kind::Home:
            if (!draw_shell_folder_icon(c, row.icon_path, row.label, base_icon_x, iy, isz, false))
                draw_user_icon(c, base_icon_x, iy, isz, theme_.nav_text, theme_.accent);
            break;
        case NavRow::Kind::ThisPc:
            if (!draw_shell_folder_icon(c, row.icon_path, row.label, base_icon_x, iy, isz, false))
                draw_pc_icon(c, base_icon_x, iy, isz);
            break;
        case NavRow::Kind::Drive: {
            const bool is_c = !row.path.empty() && (row.path[0] == L'C' || row.path[0] == L'c');
            const int drive_icon_x = S(42);
            if (!draw_shell_folder_icon(c, row.icon_path, row.label, drive_icon_x, iy, isz, true)) {
                const int dw = S(15), dh = S(10);
                draw_drive_icon(c, drive_icon_x, cy - dh / 2 + S(1), dw, dh, is_c, theme_.drive_led);
            }
            text_x = S(63);
            break;
        }
        case NavRow::Kind::Network:
            if (!draw_shell_folder_icon(c, row.icon_path, row.label, base_icon_x, iy, isz, false)) {
                draw_pc_icon(c, base_icon_x, iy, isz);
                c.fill_circle(base_icon_x + S(2), cy - S(1), S(5), theme_.accent);
                c.fill_circle(base_icon_x + S(2), cy - S(1), S(2), theme_.chrome);
            }
            break;
        case NavRow::Kind::Recycle:
            if (!draw_shell_folder_icon(c, row.icon_path, row.label, base_icon_x, iy, isz, false))
                draw_icon(c, IconId::CmdDelete, base_icon_x, iy, isz, theme_.nav_text, theme_.accent, &fonts_);
            break;
        }
        if (text_r > text_x)
            c.text(fonts_.nav, row.label, RECT{ text_x, row.rect.top, text_r, row.rect.bottom },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.nav_text);
    }
    c.clear_clip();
    // Drop insertion indicator: sidebar reorder or content -> sidebar pin drop.
    const int drop_y = nav_drag_active_ ? nav_drop_y_ : (item_drag_over_sidebar_ ? item_drop_y_ : -1);
    const bool show_drop = picker_mode_ == 0 && drop_y >= 0 &&
                           (nav_drag_active_ ? nav_drop_index_ >= 0 : item_drop_index_ >= 0);
    if (show_drop) {
        const int thick = std::max(1, S(2));
        const int lx = S(8);
        const int rx = std::max(lx + S(20), pane_r - S(8));
        c.round_fill(lx, drop_y - thick / 2, rx, drop_y - thick / 2 + thick, thick / 2, theme_.accent);
        c.fill_circle(lx, drop_y, std::max(1, S(3)), theme_.accent);
    }
}

void ExplorerApp::paint_thispc_usage(Canvas& c)
{
    if (!usage_visible_ || rect_empty(layout_.usage_drawer))
        return;
    const RECT d = layout_.usage_drawer;
    c.fill_rect(d.left, d.top, d.right, d.bottom, theme_.card);
    c.fill_rect(d.left, d.top, d.right, d.top + std::max(1, S(1)), theme_.card_border);

    // Header replicates the native Explorer command bar: same command_bar band, flat
    // icon+label buttons with rounded hover fill, vertical separators and divider.
    const RECT hdr = layout_.usage_header;
    c.fill_rect(hdr.left, hdr.top, hdr.right, hdr.bottom, theme_.command_bar);
    c.fill_rect(hdr.left, hdr.bottom - std::max(1, S(1)), hdr.right, hdr.bottom, theme_.cmd_divider);

    // Command-bar style flat button: glyph + optional label, hover pill, no outline.
    auto paint_cmd_button = [&](RECT r, wchar_t glyph_code, const std::wstring& label,
                                bool hot, bool pressed_now) {
        if (rect_empty(r))
            return;
        if (hot)
            c.round_fill(r.left + S(2), r.top + S(2), r.right - S(2), r.bottom - S(2), S(4),
                         pressed_now ? theme_.pressed : theme_.cmd_hover);
        const int gs = S(16);
        const int gy = (r.top + r.bottom) / 2 - gs / 2;
        if (glyph_code != 0) {
            const RECT gr{ r.left + S(8), gy, r.left + S(8) + gs, gy + gs };
            draw_glyph(c, fonts_.glyph, glyph_code, gr, theme_.cmd_icon);
        }
        const int lx = r.left + S(glyph_code != 0 ? 8 + 16 + 8 : 8);
        if (!label.empty())
            c.text(fonts_.cmd, label, RECT{ lx, r.top, r.right - S(8), r.bottom },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                   theme_.cmd_text);
        if (glyph_code == 0 && label.empty())
            draw_glyph(c, fonts_.glyph, glyph::ChevronDown, r, theme_.cmd_icon);
    };

    refresh_usage_drives();
    const std::wstring drive_label = usage_drives_.empty()
                                         ? L"C:\\"
                                         : usage_drives_[static_cast<size_t>(usage_drive_index_)];
    // Title with a small icon like native command-bar commands, plus the current drive
    // capacity / scanned summary right-aligned in the same header band.
    const int title_l = hdr.left + S(12);
    RECT title_r{ title_l + S(22), hdr.top, layout_.usage_legend_toggle.left - S(10), hdr.bottom };
    const core::DriveInfo* drive_info = nullptr;
    for (const core::DriveInfo& drv : drives_) {
        if (core::iequals(drv.root, drive_label)) {
            drive_info = &drv;
            break;
        }
    }
    std::wstring usage_summary;
    if (drive_info && drive_info->total > 0) {
        if (usage_has_result_ && usage_tree_)
            usage_summary += core::format_size(usage_tree_->total_bytes) + L" scanned \u00B7 ";
        usage_summary += core::format_capacity_line(drive_info->free, drive_info->total);
    }
    if (!usage_summary.empty()) {
        const int sw = static_cast<int>(text_measure(fonts_.sub, usage_summary).cx);
        const int title_w = static_cast<int>(text_measure(fonts_.cmd, L"Disk usage").cx);
        if (title_r.right - title_r.left > sw + title_w + S(18)) {
            c.text(fonts_.sub, usage_summary,
                   RECT{ title_r.right - sw, title_r.top, title_r.right, title_r.bottom },
                   DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, theme_.text_secondary);
            title_r.right -= sw + S(14);
        }
    }
    draw_glyph(c, fonts_.glyph, glyph::Monitor,
               RECT{ title_l, (hdr.top + hdr.bottom) / 2 - S(8), title_l + S(16),
                     (hdr.top + hdr.bottom) / 2 + S(8) },
               theme_.cmd_icon);
    c.text(fonts_.cmd, L"Disk usage", title_r,
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.cmd_text);
    // Thin separator between title and the actions, matching command-bar section splits.
    const int sep_x = layout_.usage_legend_toggle.left - S(6);
    c.fill_rect(sep_x, hdr.top + S(10), sep_x + std::max(1, S(1)), hdr.bottom - S(10),
                theme_.cmd_sep);

    // Drive selector: label + chevron, flat command-bar hover.
    {
        const RECT r = layout_.usage_drive;
        const bool hot = hover_.kind == Hit::Kind::UsageDrive;
        if (hot)
            c.round_fill(r.left + S(2), r.top + S(2), r.right - S(2), r.bottom - S(2), S(4),
                         (GetKeyState(VK_LBUTTON) & 0x8000) ? theme_.pressed : theme_.cmd_hover);
        c.text(fonts_.cmd, drive_label,
               RECT{ r.left + S(10), r.top, r.right - S(22), r.bottom },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
               theme_.cmd_text);
        draw_glyph(c, fonts_.glyph_small, glyph::ChevronDown,
                   RECT{ r.right - S(20), (r.top + r.bottom) / 2 - S(6), r.right - S(8),
                         (r.top + r.bottom) / 2 + S(6) },
                   theme_.cmd_icon);
    }
    paint_cmd_button(layout_.usage_legend_toggle, glyph::ViewList, L"Formats",
                     hover_.kind == Hit::Kind::UsageLegendToggle,
                     (GetKeyState(VK_LBUTTON) & 0x8000) != 0);
    paint_cmd_button(layout_.usage_rescan, glyph::Refresh, L"Rescan",
                     hover_.kind == Hit::Kind::UsageRescan,
                     (GetKeyState(VK_LBUTTON) & 0x8000) != 0);
    if (!rect_empty(layout_.usage_toggle)) {
        const bool hot = hover_.kind == Hit::Kind::UsageToggle;
        if (hot)
            c.round_fill(layout_.usage_toggle.left + S(2), layout_.usage_toggle.top + S(4),
                         layout_.usage_toggle.right - S(2), layout_.usage_toggle.bottom - S(4),
                         S(4), theme_.cmd_hover);
        draw_glyph(c, fonts_.glyph, usage_open_ ? glyph::ChevronDown : glyph::ChevronUp,
                   layout_.usage_toggle, theme_.cmd_icon);
    }
    // Visible resize grip (hold-drag the header strip to grow/shrink the drawer).
    if (usage_open_) {
        const int gx = (d.left + d.right) / 2;
        const bool grip_hot = hover_.kind == Hit::Kind::UsageHandle;
        c.round_fill(gx - S(18), d.top + S(2), gx + S(18), d.top + S(5), S(1),
                     grip_hot ? theme_.accent : theme_.cmd_sep);
    }
    if (!usage_open_ || rect_empty(layout_.usage_body))
        return;

    const RECT body = layout_.usage_body;
    auto category_color = [&](core::FileCategory cat) -> COLORREF {
        switch (cat) {
        case core::FileCategory::System: return theme_.cat_system;
        case core::FileCategory::Games: return theme_.cat_games;
        case core::FileCategory::Images: return theme_.cat_images;
        case core::FileCategory::Music: return theme_.cat_music;
        case core::FileCategory::Videos: return theme_.cat_videos;
        case core::FileCategory::Documents: return theme_.cat_documents;
        case core::FileCategory::Archives: return theme_.cat_archives;
        case core::FileCategory::DiskImages: return theme_.cat_diskimages;
        case core::FileCategory::Development: return theme_.cat_development;
        case core::FileCategory::Design: return theme_.cat_design;
        default: return theme_.cat_other;
        }
    };
    c.set_clip(layout_.usage_drawer.left, body.top, layout_.usage_drawer.right, body.bottom);
    c.fill_rect(layout_.usage_drawer.left, body.top, layout_.usage_drawer.right, body.bottom,
                theme_.content);
    if (usage_scanning_ && !usage_has_result_) {
        std::wstring msg = L"Scanning " + drive_label + L"...  " +
                           std::to_wstring(usage_entries_) + L" items";
        if (usage_bytes_ > 0)
            msg += L" \u00B7 " + core::format_size(usage_bytes_);
        c.text(fonts_.body, msg,
               RECT{ body.left + S(12), body.top, body.right - S(12), body.bottom },
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
               theme_.text_secondary);
    } else if (usage_has_result_ && !usage_cells_.empty()) {
        const uint64_t scanned_total = usage_tree_ ? usage_tree_->total_bytes : 0;
        for (size_t i = 0; i < usage_cells_.size() && i < usage_cell_rects_.size(); ++i) {
            const core::TreemapCell& cell = usage_cells_[i];
            const RECT r = usage_cell_rects_[i];
            const int w = static_cast<int>(r.right - r.left);
            const int h = static_cast<int>(r.bottom - r.top);
            if (w <= 1 || h <= 1)
                continue;
            const bool hovered =
                hover_.kind == Hit::Kind::UsageCell && hover_.index == static_cast<int>(i);
            const double base = theme_.dark ? 0.58 : 0.70;
            const double strength = std::clamp(base - 0.035 * std::min(4, cell.depth), 0.44, base);
            const COLORREF fill = blend_color(theme_.card, category_color(cell.category), strength);
            c.boxed(r.left, r.top, r.right, r.bottom, S(2), fill,
                    hovered ? theme_.accent : theme_.card_border);
            if (w >= S(64) && h >= S(44)) {
                const int pct = scanned_total > 0
                                    ? static_cast<int>(std::lround(100.0 * cell.size / scanned_total))
                                    : 0;
                c.text(fonts_.small_strong, cell.name,
                       RECT{ r.left + S(5), r.top + S(6), r.right - S(5), r.top + S(6) + S(17) },
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                       theme_.menu_text);
                const std::wstring line =
                    core::format_size(cell.size) + L" \u00B7 " + std::to_wstring(pct) + L"%";
                c.text(fonts_.small, line,
                       RECT{ r.left + S(5), r.top + S(25), r.right - S(5), r.top + S(25) + S(17) },
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                       theme_.text_secondary);
            } else if (w >= S(38) && h >= S(18)) {
                // Compact one-line label so medium tiles still say what folder they are.
                c.text(fonts_.small, cell.name,
                       RECT{ r.left + S(4), r.top, r.right - S(4), r.bottom },
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                       theme_.menu_text);
            }
        }
    } else if (usage_scanning_) {
        c.text(fonts_.body, L"Scanning " + drive_label + L"...",
               RECT{ body.left + S(12), body.top, body.right - S(12), body.bottom },
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
               theme_.text_secondary);
    } else {
        c.text(fonts_.body, L"Disk usage is not available for " + drive_label + L".",
               RECT{ body.left + S(12), body.top, body.right - S(12), body.bottom },
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
               theme_.text_secondary);
    }

    // Right-side formats legend (collapsible from the Formats command-bar button).
    const RECT legend = layout_.usage_legend;
    if (usage_legend_open_ && !rect_empty(legend)) {
        c.fill_rect(legend.left, legend.top, legend.right, legend.bottom, theme_.card);
        c.fill_rect(legend.left, legend.top, legend.left + std::max(1, S(1)), legend.bottom,
                    theme_.card_border);
        const int lx = legend.left + S(10);
        const int lr = legend.right - S(10);
        const int row_h = S(20);
        const RECT lhdr = layout_.usage_legend_header;
        const bool legend_hdr_hot = hover_.kind == Hit::Kind::UsageLegendMode;
        if (legend_hdr_hot)
            c.fill_rect(legend.left + S(1), lhdr.top, legend.right, lhdr.bottom, theme_.cmd_hover);
        const wchar_t* legend_title = L"Formats \u00B7 Types";
        if (usage_legend_mode_ == 1)
            legend_title = L"Formats \u00B7 Extensions";
        else if (usage_legend_mode_ == 2)
            legend_title = L"Formats \u00B7 Largest files";
        c.text(fonts_.small_strong, legend_title,
               RECT{ lx, lhdr.top, lr, lhdr.bottom },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
               theme_.menu_text);
        draw_glyph(c, fonts_.glyph_small, glyph::ChevronDown,
                   RECT{ lr - S(12), (lhdr.top + lhdr.bottom) / 2 - S(6), lr,
                         (lhdr.top + lhdr.bottom) / 2 + S(6) },
                   theme_.cmd_icon);
        if (usage_tree_) {
            int y = lhdr.bottom + S(2);
            const int max_rows = std::max(0, static_cast<int>((legend.bottom - y) / row_h));
            if (usage_legend_mode_ == 1) {
                const auto& exts = usage_tree_->top_extensions;
                for (int ri = 0; ri < static_cast<int>(exts.size()) && ri < max_rows; ++ri) {
                    const core::ExtensionStat& row = exts[static_cast<size_t>(ri)];
                    const int cy = y + row_h / 2;
                    c.round_fill(lx, cy - S(5), lx + S(10), cy + S(5), S(2),
                                 category_color(row.category));
                    const std::wstring size_text = core::format_size(row.bytes);
                    const int sw = static_cast<int>(text_measure(fonts_.small, size_text).cx);
                    c.text(fonts_.small, row.ext,
                           RECT{ lx + S(16), y, lr - sw - S(8), y + row_h },
                           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                           theme_.menu_text);
                    c.text(fonts_.small, size_text, RECT{ lr - sw - S(2), y, lr, y + row_h },
                           DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX,
                           theme_.text_secondary);
                    y += row_h;
                }
                if (exts.empty()) {
                    c.text(fonts_.small, L"No files yet",
                           RECT{ lx, y, lr, y + row_h },
                           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                           theme_.text_secondary);
                }
            } else if (usage_legend_mode_ == 2) {
                const auto& files = usage_tree_->top_files;
                for (int ri = 0; ri < static_cast<int>(files.size()) && ri < max_rows; ++ri) {
                    const core::LargestFile& row = files[static_cast<size_t>(ri)];
                    const size_t slash = row.path.find_last_of(L"\\/");
                    const std::wstring name = slash == std::wstring::npos
                                                  ? row.path
                                                  : row.path.substr(slash + 1);
                    const int cy = y + row_h / 2;
                    c.round_fill(lx, cy - S(5), lx + S(10), cy + S(5), S(2),
                                 category_color(row.category));
                    const std::wstring size_text = core::format_size(row.size);
                    const int sw = static_cast<int>(text_measure(fonts_.small, size_text).cx);
                    c.text(fonts_.small, name,
                           RECT{ lx + S(16), y, lr - sw - S(8), y + row_h },
                           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                           theme_.menu_text);
                    c.text(fonts_.small, size_text, RECT{ lr - sw - S(2), y, lr, y + row_h },
                           DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX,
                           theme_.text_secondary);
                    y += row_h;
                }
                if (files.empty()) {
                    c.text(fonts_.small, L"No files yet",
                           RECT{ lx, y, lr, y + row_h },
                           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                           theme_.text_secondary);
                }
            } else {
                struct CatRow {
                    core::FileCategory cat;
                    uint64_t bytes;
                };
                std::vector<CatRow> rows;
                for (int i = 0; i < core::kFileCategoryCount; ++i) {
                    const uint64_t b = usage_tree_->category_bytes[static_cast<size_t>(i)];
                    if (b > 0)
                        rows.push_back({ static_cast<core::FileCategory>(i), b });
                }
                std::sort(rows.begin(), rows.end(), [](const CatRow& a, const CatRow& b) {
                    if (a.bytes != b.bytes)
                        return a.bytes > b.bytes;
                    return static_cast<int>(a.cat) < static_cast<int>(b.cat);
                });
                for (int ri = 0; ri < static_cast<int>(rows.size()) && ri < max_rows; ++ri) {
                    const CatRow& row = rows[static_cast<size_t>(ri)];
                    const int cy = y + row_h / 2;
                    c.round_fill(lx, cy - S(5), lx + S(10), cy + S(5), S(2),
                                 category_color(row.cat));
                    const std::wstring size_text = core::format_size(row.bytes);
                    const int sw = static_cast<int>(text_measure(fonts_.small, size_text).cx);
                    RECT name_r{ lx + S(16), y, lr - sw - S(8), y + row_h };
                    c.text(fonts_.small, core::file_category_name(row.cat), name_r,
                           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                           theme_.menu_text);
                    c.text(fonts_.small, size_text, RECT{ lr - sw - S(2), y, lr, y + row_h },
                           DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX,
                           theme_.text_secondary);
                    y += row_h;
                }
                if (rows.empty()) {
                    c.text(fonts_.small, L"No files yet",
                           RECT{ lx, y, lr, y + row_h },
                           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                           theme_.text_secondary);
                }
            }
        }
    }
    c.clear_clip();

    // Hover tooltip for the treemap cell under the pointer. Painted only while a cell is
    // hovered, fully outside the treemap clip so it can overlap the legend/header.
    if (!usage_open_ || hover_.kind != Hit::Kind::UsageCell || hover_.index < 0 ||
        static_cast<size_t>(hover_.index) >= usage_cells_.size() || mouse_.x < 0 || mouse_.y < 0)
        return;
    const core::TreemapCell& cell = usage_cells_[static_cast<size_t>(hover_.index)];
    const uint64_t scanned_total = usage_tree_ ? usage_tree_->total_bytes : 0;
    const int pct = scanned_total > 0
                        ? static_cast<int>(std::lround(100.0 * cell.size / scanned_total))
                        : 0;
    std::vector<std::wstring> lines;
    lines.reserve(5);
    lines.push_back(cell.is_files ? cell.name + L" \u00B7 direct files" : cell.name);
    std::wstring stats = core::format_size(cell.size) + L" \u00B7 " +
                         std::to_wstring(pct) + L"% of scanned";
    if (cell.file_count > 0) {
        stats += L" \u00B7 " + std::to_wstring(cell.file_count) +
                 (cell.file_count == 1 ? L" file" : L" files");
    }
    lines.push_back(std::move(stats));
    std::wstring meta = core::file_category_name(cell.category);
    if (cell.is_files)
        meta = L"Direct files \u00B7 " + meta;
    lines.push_back(std::move(meta));
    lines.push_back(cell.path.empty() ? L"Multiple folders" : cell.path);
    if (!cell.path.empty())
        lines.push_back(L"Click to open \u00B7 Ctrl+click for new tab");

    const int pad_x = S(10);
    const int pad_y = S(8);
    const int line_h = S(18);
    const int max_w = std::max(S(140), std::min(S(440), client_w_ - S(8)));
    int content_w = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        const UiFont& f = i == 0 ? fonts_.small_strong : fonts_.small;
        content_w = std::max(content_w, static_cast<int>(text_measure(f, lines[i]).cx));
    }
    const int box_w = std::min(content_w + pad_x * 2, max_w);
    const int box_h = pad_y * 2 + line_h * static_cast<int>(lines.size());
    int tx = mouse_.x + S(14);
    int ty = mouse_.y + S(16);
    if (tx + box_w > client_w_ - S(4))
        tx = mouse_.x - box_w - S(10);
    if (ty + box_h > client_h_ - S(4))
        ty = mouse_.y - box_h - S(10);
    tx = std::clamp(tx, S(4), std::max(S(4), client_w_ - box_w - S(4)));
    ty = std::clamp(ty, S(4), std::max(S(4), client_h_ - box_h - S(4)));
    const RECT box{ tx, ty, tx + box_w, ty + box_h };
    draw_diffuse_panel_shadow(c, theme_, box, S(6), S(1));
    c.boxed(box.left, box.top, box.right, box.bottom, S(6), theme_.menu_bg, theme_.menu_border);
    int ly = box.top + pad_y;
    for (size_t i = 0; i < lines.size(); ++i) {
        const UiFont& f = i == 0 ? fonts_.small_strong : fonts_.small;
        COLORREF col = theme_.text_secondary;
        if (i == 0)
            col = theme_.menu_text;
        else if (i == 3 && !cell.path.empty())
            col = theme_.menu_text;
        else if (i == 4)
            col = theme_.text_secondary;
        c.text(f, lines[i],
               RECT{ box.left + pad_x, ly, box.right - pad_x, ly + line_h },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, col);
        ly += line_h;
    }
}

void ExplorerApp::paint_this_pc(Canvas& c, const TabState& t, const Visual& v, const core::FileEntry& entry,
                                bool selected, bool hovered)
{
    (void)hovered;
    const RECT card = v.rect;
    const bool inactive = selection_inactive();
    const bool focus_hidden = path_edit_active_ || search_focus_;
    const size_t sel_count = core::selected_count(t.selected);
    const bool title_underline = item_title_underlined(selected, hovered);
    COLORREF fill = 0;
    COLORREF border = 0;
    bool has_fill = false;
    bool has_border = false;
    if (selected) {
        if (!focus_hidden) {
            has_fill = true;
            fill = inactive ? theme_.sel_inactive_fill : theme_.sel_fill;
            has_border = true;
            border = inactive ? theme_.sel_inactive_border
                              : (sel_count > 1 ? theme_.sel_border_multi : theme_.sel_border_single);
        }
    } else if (hovered && !focus_hidden) {
        c.round_fill(card.left, card.top, card.right, card.bottom, S(4), theme_.hover_strong);
    }
    if (has_fill)
        c.fill_rect(card.left, card.top, card.right, card.bottom, fill);
    if (has_border)
        stroke_rect(c, card, 1, border);

    const core::DriveInfo* drive = nullptr;
    for (const auto& d : t.drives) {
        if (core::iequals(d.root, entry.path)) {
            drive = &d;
            break;
        }
    }
    core::DriveInfo fallback;
    fallback.root = entry.path;
    fallback.display_name = entry.name;
    fallback.type_name = entry.type_name;
    if (!drive) {
        for (const auto& d : drives_) {
            if (core::iequals(d.root, entry.path)) {
                drive = &d;
                break;
            }
        }
    }
    if (!drive)
        drive = &fallback;

    const bool is_c = !entry.path.empty() && (entry.path[0] == L'C' || entry.path[0] == L'c');
    if (is_c)
        draw_windows_badge(c, card.left + S(12), card.top + S(3), S(14), theme_.windows_badge);
    draw_drive_box(c, card.left + S(6), card.top + S(15), S(42), S(22), theme_.drive_led);

    const int tx = card.left + S(58);
    const int tr = card.right - S(6);
    draw_item_title(c, fonts_.drive_title, entry.name, RECT{ tx, card.top + S(3), tr, card.top + S(19) },
                    DT_LEFT | DT_END_ELLIPSIS, theme_.drive_title, title_underline);

    const int bl = static_cast<int>(card.left) + S(56);
    const int br = std::min(static_cast<int>(card.left) + S(244), tr);
    const int bt = card.top + S(19);
    const int bb = card.top + S(32);
    if (br > bl + S(4)) {
        c.fill_rect(bl + 1, bt + 1, br - 1, bb - 1, theme_.drive_bar_free);
        double ratio = 0.0;
        if (drive->total > 0) {
            const uint64_t used = drive->total > drive->free ? drive->total - drive->free : 0;
            ratio = static_cast<double>(used) / static_cast<double>(drive->total);
        }
        ratio = std::clamp(ratio, 0.0, 1.0);
        const int fill_w = static_cast<int>(std::lround((br - bl - 2) * ratio));
        if (fill_w > 0)
            c.fill_rect(bl + 1, bt + 1, std::min(br - 1, bl + 1 + fill_w), bb - 1, theme_.drive_bar_used);
        stroke_rect(c, RECT{ bl, bt, br, bb }, 1, theme_.drive_bar_outline);
    }
    c.text(fonts_.sub, core::format_capacity_line(drive->free, drive->total),
           RECT{ tx, card.top + S(34), tr, card.top + S(50) }, DT_LEFT | DT_END_ELLIPSIS, theme_.drive_free);
}

void ExplorerApp::paint_grid_item(Canvas& c, const TabState& t, const Visual& v, const core::FileEntry& entry,
                                  bool selected, bool hovered)
{
    const RECT r = v.rect;
    const GridSpec spec = grid_spec(t.view);
    const bool inactive = selection_inactive();
    const bool focus_hidden = path_edit_active_ || search_focus_;
    const bool multi = core::selected_count(t.selected) > 1;
    const RECT sel{ r.left + S(2), r.top + S(2), r.right - S(2), r.bottom - S(2) };
    draw_selection(c, theme_, sel, selected, hovered, multi, inactive, focus_hidden, S(3));

    const int icon_px = S(spec.icon_px);
    const int bx = r.left + (rect_w(r) - icon_px) / 2;
    const int by = r.top + S(spec.icon_top);
    draw_thumb_or_icon(c, entry, RECT{ bx, by, bx + icon_px, by + icon_px }, icon_px, true);

    const std::wstring name = core::display_name(entry.name, entry.is_dir, show_extensions_);
    const bool title_underline = item_title_underlined(selected, hovered);
    const int name_top = r.top + S(spec.name_top);
    draw_item_title(c, fonts_.item, name, RECT{ r.left + S(6), name_top, r.right - S(6), name_top + S(spec.name_h) },
                    DT_CENTER | DT_END_ELLIPSIS, theme_.item_text, title_underline);
    if (spec.secondary_h > 0 && (entry.is_drive || !entry.is_dir)) {
        std::wstring sec;
        if (entry.is_drive)
            sec = core::format_capacity_line(entry.drive_free, entry.size);
        else {
            sec = entry.type_name;
            if (sec == L"File")
                sec = core::format_size(entry.size);
        }
        const int sec_top = r.top + S(spec.secondary_top);
        c.text(fonts_.sub, sec,
               RECT{ r.left + S(6), sec_top, r.right - S(6), sec_top + S(spec.secondary_h) },
               DT_CENTER | DT_END_ELLIPSIS, theme_.item_sub);
    }
    if (item_check_boxes_)
        draw_checkbox(c, theme_, fonts_, item_checkbox_rect(r, false), selected);
}

void ExplorerApp::paint_row_item(Canvas& c, const TabState& t, const Visual& v, const core::FileEntry& entry,
                                 bool selected, bool hovered, bool list_mode)
{
    const RECT r = v.rect;
    const bool inactive = selection_inactive();
    const bool focus_hidden = path_edit_active_ || search_focus_;
    const bool multi = core::selected_count(t.selected) > 1;
    const RECT sel{ r.left, r.top, r.right, r.bottom };
    draw_selection(c, theme_, sel, selected, hovered, multi, inactive, focus_hidden, S(2));

    const int isz = S(16);
    const int shift = item_check_boxes_ ? S(kItemCheckboxShift) : 0;
    if (item_check_boxes_)
        draw_checkbox(c, theme_, fonts_, item_checkbox_rect(r, true), selected);
    const bool title_underline = item_title_underlined(selected, hovered);
    if (list_mode) {
        const int ix = r.left + S(6) + shift;
        const int iy = r.top + (rect_h(r) - isz) / 2;
        draw_thumb_or_icon(c, entry, RECT{ ix, iy, ix + isz, iy + isz }, isz, true);
        draw_item_title(c, fonts_.item, core::display_name(entry.name, entry.is_dir, show_extensions_),
                        RECT{ r.left + S(30) + shift, r.top, r.right - S(8), r.bottom }, DT_LEFT | DT_END_ELLIPSIS,
                        theme_.item_text, title_underline);
        return;
    }
    add_detail_content_rects(v.item, r, entry);

    // Rows and header read the same DetailCol x/width rects computed once in relayout and
    // shift together with the horizontal scroll offset. Cells keep their column-anchored
    // rects (standard scrolling): the caller's viewport clip cuts them at both edges.
    for (size_t i = 0; i < layout_.detail_cols.size(); ++i) {
        const DetailCol& col = layout_.detail_cols[i];
        const int col_x = col.body_rect.left;
        const int col_w = rect_w(col.body_rect);
        if (col_x >= r.right || col_x + col_w <= r.left)
            continue;
        if (col.id == core::ColumnId::Name) {
            const int ix = col_x + S(kColNameIconX) + shift;
            const int iy = r.top + (rect_h(r) - isz) / 2;
            draw_thumb_or_icon(c, entry, RECT{ ix, iy, ix + isz, iy + isz }, isz, true);
            const int text_l = col_x + S(kColNameTextOffset) + shift;
            const int text_r = col_x + col_w - S(kColPadRight);
            if (text_r > text_l)
                draw_item_title(c, fonts_.item, core::display_name(entry.name, entry.is_dir, show_extensions_),
                                RECT{ text_l, r.top, text_r, r.bottom }, DT_LEFT | DT_END_ELLIPSIS,
                                theme_.item_text, title_underline);
            continue;
        }
        const std::wstring value = column_value(entry, col.id);
        if (value.empty())
            continue;
        const int pad_r = col.right_align ? S(kColPadRightAlign) : S(kColPadRight);
        const int cell_l = col_x + S(kColPadLeft);
        const int cell_r = col_x + col_w - pad_r;
        if (cell_r <= cell_l)
            continue;
        const RECT cell{ cell_l, r.top, cell_r, r.bottom };
        c.text(fonts_.sub, value, cell, (col.right_align ? DT_RIGHT : DT_LEFT) | DT_END_ELLIPSIS, theme_.item_sub);
    }
    (void)t;
}

void ExplorerApp::paint_tile_item(Canvas& c, const TabState& t, const Visual& v, const core::FileEntry& entry,
                                  bool selected, bool hovered, bool content_mode)
{
    const RECT r = v.rect;
    const bool inactive = selection_inactive();
    const bool focus_hidden = path_edit_active_ || search_focus_;
    const bool multi = core::selected_count(t.selected) > 1;

    const bool compact = compact_view_;
    const bool title_underline = item_title_underlined(selected, hovered);
    if (!content_mode) {
        // Reference Tiles cell: 250x52 normal / 250x56 compact (UseCompactMode), 48 px icon at
        // cellL+4/top+2 normal or cellL+6/top+0 compact, text x=cellL+57 normal / +56 compact.
        const RECT sel{ r.left, r.top, r.right, r.bottom };
        draw_selection(c, theme_, sel, selected, hovered, multi, inactive, focus_hidden, S(2));
        const int ix = r.left + S(compact ? kTileIconXCompact : 4);
        const int iy = r.top + S(compact ? 0 : 2);
        const RECT icon_box{ ix, iy, ix + S(kTileIcon), iy + S(kTileIcon) };
        draw_thumb_or_icon(c, entry, icon_box, S(kTileIcon), true);
        const int tx = r.left + S(compact ? kTileTextXCompact : kTileTextX);
        const int tr = r.right - S(4);
        const std::wstring name = core::display_name(entry.name, entry.is_dir, show_extensions_);
        if (entry.is_drive) {
            draw_item_title(c, fonts_.item, name, RECT{ tx, r.top + S(5), tr, r.top + S(21) },
                            DT_LEFT | DT_END_ELLIPSIS, theme_.item_text, title_underline);
            c.text(fonts_.sub, core::format_capacity_line(entry.drive_free, entry.size),
                   RECT{ tx, r.top + S(21), tr, r.top + S(35) },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.item_sub);
        } else if (entry.is_dir) {
            if (compact) {
                // Compact tiles allow the folder name to wrap up to two lines.
                const auto lines = wrap_text(c, fonts_.item, name, std::max(S(20), tr - tx), 2);
                const int line_h = S(16);
                const int total = static_cast<int>(lines.size()) * line_h;
                int ly = r.top + std::max(S(2), (rect_h(r) - total) / 2);
                for (const auto& line : lines) {
                    draw_item_title(c, fonts_.item, line, RECT{ tx, ly, tr, ly + line_h },
                                    DT_LEFT | DT_END_ELLIPSIS, theme_.item_text, title_underline);
                    ly += line_h;
                }
            } else {
                draw_item_title(c, fonts_.item, name, RECT{ tx, r.top, tr, r.bottom }, DT_LEFT | DT_END_ELLIPSIS,
                                theme_.item_text, title_underline);
            }
        } else {
            draw_item_title(c, fonts_.item, name, RECT{ tx, r.top + S(5), tr, r.top + S(21) },
                            DT_LEFT | DT_END_ELLIPSIS, theme_.item_text, title_underline);
            c.text(fonts_.sub, entry.type_name, RECT{ tx, r.top + S(21), tr, r.top + S(35) },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.item_sub);
            c.text(fonts_.sub, core::format_size(entry.size), RECT{ tx, r.top + S(35), tr, r.top + S(49) },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.item_sub);
        }
        if (item_check_boxes_)
            draw_checkbox(c, theme_, fonts_, item_checkbox_rect(r, false), selected);
        return;
    }

    // Windows 11 Content view: full-width single-column row, 48 px thumbnail/icon at left,
    // bold name line, secondary metadata line (Type/Dimensions or Date modified), right-aligned
    // Size, thin row separator.
    const RECT sel{ r.left, r.top + S(1), r.right, r.bottom - S(1) };
    draw_selection(c, theme_, sel, selected, hovered, multi, inactive, focus_hidden, S(4));
    const int shift = item_check_boxes_ ? S(kItemCheckboxShift) : 0;
    if (item_check_boxes_)
        draw_checkbox(c, theme_, fonts_, item_checkbox_rect(r, true), selected);
    const int isz = S(kContentIcon);
    const int ix = r.left + S(kContentSeparatorInset) + shift;
    const int iy = r.top + (rect_h(r) - isz) / 2;
    draw_thumb_or_icon(c, entry, RECT{ ix, iy, ix + isz, iy + isz }, isz, true);
    (void)t;
    const int tx = ix + isz + S(12);
    const int right_edge = r.right - S(16);
    std::wstring meta_left;
    std::wstring meta_right;
    content_metadata(entry, meta_left, meta_right);
    int meta_right_x = right_edge;
    if (!meta_right.empty()) {
        const int rw = static_cast<int>(text_measure(fonts_.app_caption, meta_right).cx);
        meta_right_x = std::max(tx + S(40), right_edge - rw);
        c.text(fonts_.app_caption, meta_right,
               RECT{ meta_right_x, r.top + S(31), right_edge, r.top + S(49) },
               DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.item_sub);
    }
    const int left_text_r = std::max(tx + S(24), meta_right_x - S(16));
    draw_item_title(c, fonts_.app_body_strong, core::display_name(entry.name, entry.is_dir, show_extensions_),
                    RECT{ tx, r.top + S(10), right_edge, r.top + S(30) }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
                    theme_.item_text, title_underline);
    if (!meta_left.empty()) {
        c.text(fonts_.app_caption, meta_left,
               RECT{ tx, r.top + S(31), left_text_r, r.top + S(49) },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.item_sub);
    }
    // Thin horizontal separator between rows (inset from both edges).
    const int sep_h = std::max(1, S(1));
    c.fill_rect(r.left + S(kContentSeparatorInset), r.bottom - sep_h, r.right - S(kContentSeparatorInset),
                r.bottom, theme_.separator);
}

void ExplorerApp::paint_group_header(Canvas& c, const Visual& v, bool row_based, bool grid_based, bool tiles_based)
{
    const RECT r = v.rect;
    if (grid_based) {
        c.text(fonts_.body_strong, v.label, RECT{ r.left + S(8), r.top + S(8), r.right - S(8), r.top + S(30) },
               DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
    } else if (row_based) {
        c.text(fonts_.body_strong, v.label, RECT{ r.left + S(10), r.top, r.right - S(8), r.bottom },
               DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
    } else if (tiles_based) {
        c.text(fonts_.body_strong, v.label, RECT{ r.left + S(8), r.top + S(5), r.right - S(8), r.top + S(27) },
               DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
    } else {
        c.text(fonts_.body_strong, v.label, RECT{ r.left + S(8), r.top + S(5), r.right - S(8), r.top + S(27) },
               DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
    }
}

void ExplorerApp::paint_details_header(Canvas& c)
{
    if (tabs_.empty() || layout_.detail_cols.empty())
        return;
    const TabState& t = tab();
    const RECT hdr = layout_.details_header;
    c.fill_rect(hdr.left, hdr.top, hdr.right, hdr.bottom, theme_.content);
    c.fill_rect(hdr.left, hdr.bottom - std::max(1, S(1)), hdr.right, hdr.bottom, theme_.separator);
    const int sep_w = std::max(1, S(1));
    // Header labels scroll with their columns and are clipped at the header edges (standard
    // horizontal scrolling); only the hover/drag pill is inset to the visible part.
    c.set_clip(hdr.left, hdr.top, hdr.right, hdr.bottom);
    for (size_t i = 0; i < layout_.detail_cols.size(); ++i) {
        const DetailCol& col = layout_.detail_cols[i];
        if (col.rect.left >= hdr.right)
            break;
        if (col.rect.right <= hdr.left)
            continue;
        const int cell_l = std::max(static_cast<int>(col.rect.left), static_cast<int>(hdr.left));
        const int cell_r = std::min(static_cast<int>(col.rect.right), static_cast<int>(hdr.right));
        const bool dragging = header_press_active_ && header_drag_active_ && col.id == header_drag_id_;
        const bool hovered = (hover_.kind == Hit::Kind::DetailHeader && hover_.index == static_cast<int>(i)) ||
                             (header_press_active_ && !header_drag_active_ && col.id == header_drag_id_);
        if (dragging) {
            c.boxed(cell_l + S(2), col.rect.top + S(4), cell_r - S(2), col.rect.bottom - S(5), S(4),
                    theme_.column_drag_fill, theme_.column_drag_border);
        } else if (hovered && !column_resize_active_) {
            c.round_fill(cell_l + S(2), col.rect.top + S(4), cell_r - S(2), col.rect.bottom - S(5), S(4),
                         theme_.hover_strong);
        }
        const int tw = static_cast<int>(text_measure(fonts_.sub, col.label).cx);
        const int pad_l = S(kColPadLeft);
        const int pad_r = col.right_align ? S(kColPadRightAlign) : S(kColPadRight);
        const int hdr_shift = (item_check_boxes_ && col.id == core::ColumnId::Name) ? S(kItemCheckboxShift) : 0;
        const COLORREF text_color = (dragging || hovered) ? theme_.text : theme_.text_secondary;
        const bool sorted = col.sortable && t.sort == col.field;
        if (col.right_align) {
            c.text(fonts_.sub, col.label,
                   RECT{ col.rect.left + pad_l, col.rect.top, col.rect.right - pad_r, col.rect.bottom },
                   DT_RIGHT | DT_END_ELLIPSIS, text_color);
            if (sorted) {
                const int cx = col.rect.right - pad_r - tw - S(kColSortIndicator);
                if (cx > col.rect.left + S(2))
                    draw_glyph(c, fonts_.glyph_small,
                               t.dir == core::SortDirection::Ascending ? glyph::ChevronUp : glyph::ChevronDown,
                               RECT{ cx, col.rect.top, cx + S(14), col.rect.bottom }, text_color);
            }
        } else {
            const int label_l = col.rect.left + pad_l + hdr_shift;
            c.text(fonts_.sub, col.label,
                   RECT{ label_l, col.rect.top, col.rect.right - pad_r, col.rect.bottom },
                   DT_LEFT | DT_END_ELLIPSIS, text_color);
            if (sorted) {
                const int cx = label_l + tw + S(4);
                if (cx + S(14) <= col.rect.right - pad_r)
                    draw_glyph(c, fonts_.glyph_small,
                               t.dir == core::SortDirection::Ascending ? glyph::ChevronUp : glyph::ChevronDown,
                               RECT{ cx, col.rect.top, cx + S(14), col.rect.bottom }, text_color);
            }
        }
        if (col.rect.right <= hdr.right && col.rect.right > hdr.left) {
            const bool hot = (hover_.kind == Hit::Kind::DetailDivider && hover_.index == static_cast<int>(i)) ||
                             (column_resize_active_ && column_resize_id_ == col.id);
            const int edge = col.rect.right;
            c.fill_rect(edge - sep_w, col.rect.top + S(6), edge, col.rect.bottom - S(6),
                        hot ? theme_.column_separator_hot : theme_.column_separator);
        }
    }
    c.clear_clip();
    if (item_check_boxes_ && layout_.details_select_all.right > layout_.details_select_all.left) {
        const size_t count = tab().arrangement.items.size();
        const size_t selected = core::selected_count(tab().selected);
        const bool all = count > 0 && selected == count;
        draw_checkbox(c, theme_, fonts_, layout_.details_select_all, all);
    }
    if (header_press_active_ && header_drag_active_ && header_drop_index_ >= 0) {
        std::vector<const DetailCol*> remaining;
        for (size_t i = 0; i < layout_.detail_cols.size(); ++i)
            if (layout_.detail_cols[i].id != header_drag_id_)
                remaining.push_back(&layout_.detail_cols[i]);
        int bx = static_cast<int>(hdr.left);
        if (remaining.empty()) {
            bx = hdr.right;
        } else if (header_drop_index_ < static_cast<int>(remaining.size())) {
            bx = remaining[static_cast<size_t>(header_drop_index_)]->rect.left;
        } else {
            bx = std::min(static_cast<int>(hdr.right), static_cast<int>(remaining.back()->rect.right));
        }
        if (bx >= hdr.left && bx <= hdr.right) {
            const int th = std::max(1, S(2));
            c.fill_rect(bx - th / 2, hdr.top + S(3), bx - th / 2 + th, hdr.bottom - S(3), theme_.column_insert);
        }
    }
}

void ExplorerApp::paint_content(Canvas& c)
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    const RECT vp = layout_.content_viewport;
    const bool this_pc = core::is_this_pc(t.path);
    const bool details = t.view == core::ViewMode::Details;
    const bool list = t.view == core::ViewMode::List;
    detail_hot_.clear();
    const bool grid = is_grid_view(t.view);
    const bool tiles = t.view == core::ViewMode::Tiles;
    const bool content_mode = t.view == core::ViewMode::Content;
    const int header_h = S(kDetailsHeaderH);

    // Content + pane background (white in light theme, dark gray in dark theme).
    c.fill_rect(layout_.content.left, layout_.content.top, layout_.content.right, layout_.content.bottom,
                theme_.content);

    // Rows scroll inside the viewport (below the sticky Details header) and are clipped there
    // on both axes, so cells slide under the edges instead of re-anchoring and partial rows
    // never leak under the chrome or into the scrollbar/padding bands.
    const int row_clip_top = details ? vp.top + header_h : vp.top;
    c.set_clip(vp.left, row_clip_top, vp.right, vp.bottom);
    // First candidate whose local bottom is below the viewport clip top (visuals_ is sorted
    // top-to-bottom), then only rows intersecting the dirty surface are painted. Hover moves
    // invalidate just the old/new row rects, so a hover frame no longer rebuilds strings,
    // measures cells or draws every visible row.
    const int local_clip_top = row_clip_top - vp.top + t.scroll_y;
    size_t vis_lo = 0;
    size_t vis_hi = visuals_.size();
    while (vis_lo < vis_hi) {
        const size_t mid = vis_lo + (vis_hi - vis_lo) / 2;
        if (visuals_[mid].rect.bottom <= local_clip_top)
            vis_lo = mid + 1;
        else
            vis_hi = mid;
    }
    for (size_t vi = vis_lo; vi < visuals_.size(); ++vi) {
        const Visual& local = visuals_[vi];
        Visual v = local;
        v.rect = { vp.left + local.rect.left, vp.top + local.rect.top - t.scroll_y,
                   vp.left + local.rect.right, vp.top + local.rect.bottom - t.scroll_y };
        if (v.rect.top >= vp.bottom)
            break;
        if (v.rect.bottom <= row_clip_top)
            continue;
        if (!c.intersects(v.rect.left, v.rect.top, v.rect.right, v.rect.bottom))
            continue;
        if (v.header) {
            paint_group_header(c, v, details || list, grid, tiles);
            continue;
        }
        if (v.item < 0 || static_cast<size_t>(v.item) >= t.arrangement.items.size())
            continue;
        const int entry_index = t.arrangement.items[static_cast<size_t>(v.item)].index;
        if (entry_index < 0 || static_cast<size_t>(entry_index) >= t.entries.size())
            continue;
        const core::FileEntry& e = t.entries[static_cast<size_t>(entry_index)];
        const bool selected = static_cast<size_t>(v.item) < t.selected.size() && t.selected[static_cast<size_t>(v.item)] != 0;
        const bool hovered = !selected && hover_.kind == Hit::Kind::Item && hover_.index == v.item;
        if (this_pc && !details)
            paint_this_pc(c, t, v, e, selected, hovered);
        else if (grid)
            paint_grid_item(c, t, v, e, selected, hovered);
        else if (details || list)
            paint_row_item(c, t, v, e, selected, hovered, list);
        else if (tiles || content_mode)
            paint_tile_item(c, t, v, e, selected, hovered, content_mode);
    }
    c.clear_clip();

    // "Devices and drives" group header (steel blue, 15 px regular), left-aligned like the
    // other group headers; no stray disclosure glyph in This PC. Details uses the real column
    // header instead.
    if (this_pc && t.search.empty() && !details) {
        c.text(fonts_.group, L"Devices and drives",
               RECT{ vp.left + S(8), vp.top, vp.right - S(8), vp.top + S(24) },
               DT_LEFT | DT_END_ELLIPSIS, theme_.group_header);
    }
    if (details)
        paint_details_header(c);

    // While a slow folder loads progressively, show the items already delivered (no loading
    // overlay over them); the overlay only appears while the list is still empty.
    if (t.arrangement.items.empty()) {
        std::wstring msg;
        if (t.loading) {
            msg = L"Loading\u2026";
        } else if (!t.search.empty() && t.search_loading) {
            msg = L"Searching\u2026";
        } else if (!t.search.empty()) {
            msg = L"No items match your search.";
        } else if (!t.enum_error.empty()) {
            msg = L"Couldn't load this folder. " + t.enum_error;
        } else if (this_pc) {
            msg = L"No drives found.";
        } else {
            msg = L"This folder is empty.";
        }
        const int content_right = rect_empty(layout_.pane) ? static_cast<int>(layout_.content.right)
                                                           : static_cast<int>(layout_.pane.left);
        RECT mr{ vp.left, vp.top + rect_h(vp) / 2 - S(12),
                 std::max(static_cast<int>(vp.left) + S(40), content_right - S(24)),
                 vp.top + rect_h(vp) / 2 + S(12) };
        c.text(fonts_.body, msg, mr, DT_CENTER | DT_END_ELLIPSIS, theme_.text_secondary);
    }

    if (!rect_empty(layout_.scrollbar_thumb)) {
        const bool hot = scroll_drag_active_ || hover_.kind == Hit::Kind::VScrollbar;
        c.round_fill(layout_.scrollbar_thumb.left, layout_.scrollbar_thumb.top, layout_.scrollbar_thumb.right,
                     layout_.scrollbar_thumb.bottom, S(3), hot ? theme_.scrollbar_hover : theme_.scrollbar);
    }
    if (!rect_empty(layout_.detail_hscroll_track)) {
        const RECT tr = layout_.detail_hscroll_track;
        c.fill_rect(tr.left, tr.top, tr.right, tr.bottom, theme_.content);
        const bool hot = hscroll_drag_active_ || hover_.kind == Hit::Kind::DetailHScroll;
        c.round_fill(layout_.detail_hscroll_thumb.left, layout_.detail_hscroll_thumb.top,
                     layout_.detail_hscroll_thumb.right, layout_.detail_hscroll_thumb.bottom, S(3),
                     hot ? theme_.scrollbar_hover : theme_.scrollbar);
    }

    if (preview_pane_ || details_pane_ || terminal_visible())
        paint_pane(c);

    // Rubber-band marquee: translucent accent fill + 1 px border, pixel-accurate to DPI.
    if (marquee_active_) {
        const RECT mr = marquee_rect();
        if (mr.right > mr.left && mr.bottom > mr.top) {
            c.fill_rect_alpha(mr.left, mr.top, mr.right, mr.bottom, theme_.marquee, 44);
            const int th = std::max(1, S(1));
            stroke_rect(c, mr, th, theme_.marquee);
        }
    }
}

std::vector<std::wstring> ExplorerApp::wrap_text(Canvas& c, const UiFont& font, const std::wstring& text,
                                                 int max_width, int max_lines)
{
    std::vector<std::wstring> lines;
    if (max_width <= 0 || max_lines <= 0)
        return lines;
    size_t pos = 0;
    while (pos <= text.size() && static_cast<int>(lines.size()) < max_lines) {
        size_t eol = text.find(L'\n', pos);
        if (eol == std::wstring::npos)
            eol = text.size();
        std::wstring para = text.substr(pos, eol - pos);
        if (!para.empty() && para.back() == L'\r')
            para.pop_back();
        pos = eol + 1;
        if (para.empty()) {
            if (static_cast<int>(lines.size()) < max_lines)
                lines.push_back(std::wstring());
            continue;
        }
        size_t wpos = 0;
        std::wstring line;
        while (wpos < para.size() && static_cast<int>(lines.size()) < max_lines) {
            while (wpos < para.size() && (para[wpos] == L' ' || para[wpos] == L'\t'))
                ++wpos;
            if (wpos >= para.size())
                break;
            size_t wend = wpos;
            while (wend < para.size() && para[wend] != L' ' && para[wend] != L'\t')
                ++wend;
            const std::wstring word = para.substr(wpos, wend - wpos);
            wpos = wend;
            const std::wstring candidate = line.empty() ? word : line + L" " + word;
            if (c.text_size(font, candidate).cx <= max_width || line.empty()) {
                if (line.empty() && c.text_size(font, candidate).cx > max_width) {
                    lines.push_back(candidate);
                    line.clear();
                } else {
                    line = candidate;
                }
            } else {
                lines.push_back(line);
                line = word;
                if (static_cast<int>(lines.size()) >= max_lines)
                    break;
                if (c.text_size(font, line).cx > max_width) {
                    lines.push_back(line);
                    line.clear();
                }
            }
        }
        if (!line.empty() && static_cast<int>(lines.size()) < max_lines)
            lines.push_back(line);
        if (eol >= text.size())
            break;
    }
    return lines;
}

void ExplorerApp::paint_pane(Canvas& c)
{
    const RECT pane = layout_.pane;
    if (rect_empty(pane))
        return;
    const bool divider_hot = pane_resize_active_ || hover_.kind == Hit::Kind::PaneDivider;
    c.fill_rect(pane.left - S(1), pane.top, pane.left, pane.bottom,
                divider_hot ? theme_.focus_border : theme_.pane_divider);
    if (terminal_visible()) {
        paint_terminal(c);
        return;
    }
    if (preview_pane_)
        paint_preview(c, layout_.preview_area);
    else {
        const RECT area{ pane.left + S(16), pane.top + S(16), pane.right - S(16), pane.bottom - S(14) };
        paint_details_pane(c, area);
    }
}

namespace {

COLORREF term_indexed_color(const Theme& th, uint32_t index)
{
    if (index < 16)
        return th.terminal_ansi[index];
    if (index < 232) {
        const uint32_t i = index - 16;
        auto level = [](uint32_t v) { return v == 0 ? 0 : 55 + static_cast<int>(v) * 40; };
        return RGB(level(i / 36), level((i / 6) % 6), level(i % 6));
    }
    const int gray = 8 + static_cast<int>(std::min<uint32_t>(index - 232, 23)) * 10;
    return RGB(gray, gray, gray);
}

COLORREF term_resolve_color(const Theme& th, uint8_t kind, uint32_t value, bool foreground)
{
    if (kind == 0)
        return foreground ? th.terminal_fg : th.terminal_bg;
    if (kind == 1)
        return term_indexed_color(th, value);
    return RGB((value >> 16) & 0xFF, (value >> 8) & 0xFF, value & 0xFF);
}

struct TermRunStyle {
    COLORREF fg = 0;
    COLORREF bg = 0;
    bool bold = false;
    bool underline = false;
};

TermRunStyle term_cell_style(const Theme& th, const TermCell& cell)
{
    TermRunStyle s;
    const uint8_t fg_kind = cell.bg_kind;
    const uint32_t fg_val = cell.bg;
    // Classic behavior: bold promotes the 8 base ANSI foreground colors to their bright pair.
    uint8_t real_fg_kind = cell.fg_kind;
    uint32_t real_fg_val = cell.fg;
    if (cell.bold && real_fg_kind == 1 && real_fg_val < 8)
        real_fg_val += 8;
    COLORREF fg = term_resolve_color(th, real_fg_kind, real_fg_val, true);
    COLORREF bg = term_resolve_color(th, cell.bg_kind, cell.bg, false);
    if (cell.inverse) {
        const COLORREF tmp = fg;
        fg = term_resolve_color(th, fg_kind, fg_val, false);
        bg = tmp;
    }
    if (cell.dim)
        fg = blend_color(fg, bg, 0.45);
    s.fg = fg;
    s.bg = bg;
    s.bold = cell.bold;
    s.underline = cell.underline;
    return s;
}

}  // namespace

void ExplorerApp::paint_terminal(Canvas& c)
{
    const RECT pane = layout_.pane;
    if (rect_empty(pane))
        return;
    // Console surface + header.
    c.fill_rect(pane.left, pane.top, pane.right, pane.bottom, theme_.terminal_bg);
    const RECT header = layout_.terminal_header;
    if (!rect_empty(header)) {
        c.fill_rect(header.left, header.top, header.right, header.bottom, theme_.terminal_header_bg);
        c.fill_rect(header.left, header.bottom - std::max(1, S(1)), header.right, header.bottom,
                    theme_.terminal_header_border);
        const int isz = S(16);
        const int icx = header.left + S(kTerminalTitleX);
        const int icy = (header.top + header.bottom) / 2 - isz / 2;
        draw_glyph(c, fonts_.glyph, glyph::Terminal, RECT{ icx, icy, icx + isz, icy + isz },
                   theme_.terminal_fg);
        const std::wstring title = terminal_title();
        RECT title_rect{ icx + isz + S(8), header.top, layout_.terminal_close.left - S(8), header.bottom };
        if (title_rect.right > title_rect.left)
            c.text(fonts_.cmd, title, title_rect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                   theme_.terminal_header_text);
        // Close X at the top-right of the pane (hover/pressed fill, kills the session).
        const RECT xr = layout_.terminal_close;
        if (!rect_empty(xr)) {
            const bool hot = hover_.kind == Hit::Kind::TerminalClose;
            const bool pressed = pressed_.kind == Hit::Kind::TerminalClose;
            if (hot || pressed) {
                c.round_fill(xr.left + S(2), xr.top + S(2), xr.right - S(2), xr.bottom - S(2), S(4),
                             blend_color(theme_.terminal_header_bg,
                                         pressed ? theme_.terminal_fg : theme_.terminal_header_text,
                                         pressed ? 0.24 : 0.13));
            }
            draw_glyph(c, fonts_.glyph_small, glyph::Cancel, xr, theme_.terminal_header_text);
        }
    }

    const RECT area = layout_.terminal_text_area;
    if (rect_empty(area))
        return;
    auto centered = [&](const std::wstring& text, int dy, COLORREF color) {
        const int cy = (area.top + area.bottom) / 2 + S(dy);
        c.text(fonts_.body, text,
               RECT{ area.left + S(4), cy - S(10), area.right - S(4), cy + S(10) },
               DT_CENTER | DT_END_ELLIPSIS | DT_NOPREFIX, color);
    };
    const TerminalSession& ts = active_terminal_session();
    if (!ts.error.empty()) {
        centered(L"Unable to start the terminal.", -S(12), theme_.terminal_exited);
        centered(ts.error, 8, theme_.terminal_fg);
        return;
    }
    if (!ts.started) {
        centered(L"Starting terminal...", 0, theme_.terminal_exited);
        return;
    }
    const TerminalVt& terminal_vt_ = ts.vt;

    const int cols = layout_.terminal_cols;
    const int rows = layout_.terminal_rows;
    const int cell_w = layout_.terminal_cell_w;
    const int cell_h = layout_.terminal_cell_h;
    const int total = terminal_vt_.total_lines();
    const int vt_rows = terminal_vt_.rows();
    const int offset = terminal_vt_.scroll_offset();
    const int first_line = total - vt_rows - offset;

    c.set_clip(area.left, area.top, area.right, area.bottom);
    for (int row = 0; row < rows; ++row) {
        const int line = first_line + row;
        if (line < 0 || line >= total)
            continue;
        const int y = area.top + row * cell_h;
        int col = 0;
        while (col < cols) {
            const TermCell& first = terminal_vt_.cell_at(line, col);
            if (first.continuation) {
                ++col;
                continue;
            }
            const TermRunStyle style = term_cell_style(theme_, first);
            std::wstring run;
            run.push_back(first.ch);
            int run_cells = 1;
            bool any_ink = first.ch != L' ';
            int end = col + 1;
            while (end < cols) {
                const TermCell& nc = terminal_vt_.cell_at(line, end);
                if (nc.continuation) {
                    // Wide glyph tail occupies its own cell but contributes no character.
                    ++run_cells;
                    ++end;
                    continue;
                }
                const TermRunStyle ns = term_cell_style(theme_, nc);
                if (ns.fg != style.fg || ns.bg != style.bg || ns.bold != style.bold ||
                    ns.underline != style.underline)
                    break;
                run.push_back(nc.ch);
                ++run_cells;
                if (nc.ch != L' ')
                    any_ink = true;
                ++end;
            }
            const int x0 = area.left + col * cell_w;
            const int x1 = x0 + run_cells * cell_w;
            if (style.bg != theme_.terminal_bg)
                c.fill_rect(x0, y, x1, y + cell_h, style.bg);
            if (any_ink) {
                c.text(style.bold ? fonts_.terminal_bold : fonts_.terminal, run,
                       RECT{ x0, y, x1 + 2, y + cell_h },
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, style.fg);
                if (style.underline) {
                    const int uy = y + cell_h - std::max(1, S(1));
                    c.fill_rect(x0, uy, x1, uy + std::max(1, S(1)), style.fg);
                }
            }
            col = end;
        }
    }

    // Scrollback indicator (thin overlay at the right edge when scrolled up).
    const int scrollback = terminal_vt_.scrollback_lines();
    if (scrollback > 0 && offset > 0) {
        const int track_h = rows * cell_h;
        const int thumb_h = std::max(S(24), track_h * rows / (rows + scrollback));
        const int span = std::max(1, track_h - thumb_h);
        const int pos = span * (scrollback - offset) / scrollback;
        const int x1 = area.right + S(kTerminalPadX) - S(2);
        c.round_fill(x1 - S(3), area.top + pos, x1, area.top + pos + thumb_h, S(1), theme_.terminal_scrollbar);
    }

    // Cursor: focused = blinking block honoring GetCaretBlinkTime() (INFINITE stays solid);
    // unfocused = steady hollow outline; fixed monospace cell so it lines up with columns.
    if (!ts.exited && terminal_vt_.cursor_visible() && offset == 0 &&
        (!terminal_focus_ || terminal_cursor_visible())) {
        const int cx = terminal_vt_.cursor_x();
        const int cy = terminal_vt_.cursor_y();
        if (cx >= 0 && cx < cols && cy >= 0 && cy < rows) {
            const int x = area.left + cx * cell_w;
            const int y = area.top + cy * cell_h;
            const int cw = std::max(cell_w, S(6));
            if (terminal_focus_) {
                c.fill_rect(x, y, x + cw, y + cell_h, theme_.terminal_cursor);
                const TermCell& cc = terminal_vt_.cell_at(first_line + cy, cx);
                if (cc.ch != L' ' && cc.ch != 0 && !cc.continuation) {
                    const std::wstring glyph_text(1, cc.ch);
                    c.text(fonts_.terminal, glyph_text, RECT{ x, y, x + cw + 2, y + cell_h },
                           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, theme_.terminal_bg);
                }
            } else {
                const int th = std::max(1, S(1));
                c.fill_rect(x, y, x + cw, y + th, theme_.terminal_cursor);
                c.fill_rect(x, y + cell_h - th, x + cw, y + cell_h, theme_.terminal_cursor);
                c.fill_rect(x, y, x + th, y + cell_h, theme_.terminal_cursor);
                c.fill_rect(x + cw - th, y, x + cw, y + cell_h, theme_.terminal_cursor);
            }
        }
    }
    c.clear_clip();

    // Exited state: keep the last console output visible and show a clear status line.
    if (ts.exited) {
        const int bh = S(26);
        const RECT bar{ area.left + S(4), area.bottom - bh - S(4), area.right - S(4), area.bottom - S(4) };
        c.fill_rect(bar.left, bar.top, bar.right, bar.bottom, theme_.terminal_header_bg);
        c.fill_rect(bar.left, bar.top, bar.right, bar.top + std::max(1, S(1)), theme_.terminal_header_border);
        c.text(fonts_.body, L"Process exited. Click Terminal to start a new session.",
               RECT{ bar.left + S(8), bar.top, bar.right - S(8), bar.bottom },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.terminal_exited);
    }
}

void ExplorerApp::paint_preview(Canvas& c, const RECT& area)
{
    if (tabs_.empty())
        return;
    const auto entries = selected_entries();
    const RECT pane = layout_.pane;
    const int sel_count = static_cast<int>(entries.size());
    if (sel_count > 1 && !rect_empty(layout_.preview_header)) {
        auto arrow = [&](const RECT& r, Hit::Kind kind, wchar_t code) {
            if (rect_empty(r))
                return;
            const bool hot = hover_.kind == kind;
            const bool pressed = pressed_.kind == kind;
            if (hot || pressed)
                c.round_fill(r.left, r.top, r.right, r.bottom, S(2),
                             pressed ? theme_.pressed : theme_.hover);
            draw_glyph(c, fonts_.glyph_small, code, r,
                       preview_focus_ ? theme_.accent : theme_.cmd_icon);
        };
        arrow(layout_.preview_prev, Hit::Kind::PreviewPrev, glyph::ChevronLeft);
        arrow(layout_.preview_next, Hit::Kind::PreviewNext, glyph::ChevronRight);
        const int cur = std::clamp(static_cast<int>(tab().preview_index), 0, sel_count - 1);
        const std::wstring counter =
            std::to_wstring(cur + 1) + L" / " + std::to_wstring(sel_count);
        c.text(fonts_.sub, counter, layout_.preview_counter,
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_secondary);
    }
    if (entries.empty()) {
        const int cy = (area.top + area.bottom) / 2;
        c.text(fonts_.sub, L"Select a file to preview.",
               RECT{ pane.left + S(12), cy - S(10), pane.right - S(12), cy + S(10) },
               DT_CENTER | DT_END_ELLIPSIS, theme_.text_secondary);
        return;
    }
    const core::FileEntry* ep = active_preview_entry();
    if (!ep)
        return;
    const core::FileEntry& e = *ep;
    const int aw = rect_w(area);
    const int ah = rect_h(area);

    auto centered_msg = [&](const wchar_t* text) {
        const int cy = (area.top + area.bottom) / 2;
        c.text(fonts_.sub, text, RECT{ area.left, cy - S(10), area.right, cy + S(10) },
               DT_CENTER | DT_END_ELLIPSIS, theme_.text_secondary);
    };
    auto fallback = [&](const wchar_t* text) {
        if (e.is_dir) {
            centered_msg(text);
            return;
        }
        const int isz = S(48);
        const int cx = (area.left + area.right) / 2;
        const int cy = (area.top + area.bottom) / 2;
        draw_item_icon(c, e, cx - isz / 2, cy - isz - S(6), isz);
        if (text) {
            c.text(fonts_.sub, text, RECT{ area.left, cy + S(2), area.right, cy + S(22) },
                   DT_CENTER | DT_END_ELLIPSIS, theme_.text_secondary);
        }
    };

    const std::wstring key = core::preview_cache_key(e.path, e.mtime, e.size);
    const core::PreviewResult* pv = preview_for(e, aw, ah);
    const bool resolved = preview_cache_.count(key) != 0;
    const core::PreviewResult* resolved_pv = nullptr;
    if (resolved) {
        const auto cit = preview_cache_.find(key);
        if (cit != preview_cache_.end())
            resolved_pv = &cit->second.value;
    }

    if (pv && pv->ok && pv->kind == core::PreviewKind::Archive) {
        const int title_h = S(kPreviewArchiveTitleH);
        const int meta_h = S(kPreviewArchiveMetaH);
        const int line_gap = S(kPreviewArchiveLinesGap);
        c.text(fonts_.display, core::display_name(e.name, false, show_extensions_),
               RECT{ area.left, area.top, area.right, area.top + title_h },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.item_text);
        std::wstring meta1 = std::to_wstring(pv->archive_total) +
                             (pv->archive_total == 1 ? L" item" : L" items") + L" \u00B7 " +
                             std::to_wstring(pv->archive_files) + L" files, " +
                             std::to_wstring(pv->archive_dirs) + L" folders";
        if (pv->archive_has_encrypted)
            meta1 += L" \u00B7 encrypted entries";
        c.text(fonts_.sub, meta1,
               RECT{ area.left, area.top + title_h, area.right, area.top + title_h + meta_h },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.item_sub);
        std::wstring meta2 = core::format_size(pv->archive_uncompressed) + L" original \u00B7 " +
                             core::format_size(pv->archive_compressed) + L" compressed";
        if (pv->archive_uncompressed > 0) {
            const unsigned long long pct =
                std::min<unsigned long long>(100, pv->archive_compressed * 100 / pv->archive_uncompressed);
            meta2 += L" \u00B7 " + std::to_wstring(pct) + L"% of original";
        }
        c.text(fonts_.sub, meta2,
               RECT{ area.left, area.top + title_h + meta_h, area.right,
                     area.top + title_h + 2 * meta_h },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.item_sub);
        int y = area.top + title_h + 2 * meta_h + line_gap;
        if (!pv->message.empty()) {
            c.text(fonts_.body, pv->message,
                   RECT{ area.left, y, area.right, y + S(kPreviewArchiveRowH) },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_secondary);
            return;
        }
        const int row_h = S(kPreviewArchiveRowH);
        const int avail = std::max(0, static_cast<int>(area.bottom) - y);
        int max_rows = std::clamp(avail / std::max(1, row_h), 1, kPreviewArchiveMaxRows);
        const size_t stored = pv->archive_entries.size();
        size_t shown = std::min(stored, static_cast<size_t>(max_rows));
        size_t hidden = pv->archive_total > shown ? pv->archive_total - shown : 0;
        if (hidden > 0 && shown == static_cast<size_t>(max_rows) && max_rows >= 2) {
            shown = static_cast<size_t>(max_rows - 1);
            hidden = pv->archive_total > shown ? pv->archive_total - shown : 0;
        }
        const int size_w = S(kPreviewArchiveSizeW);
        const int glyph_w = S(kPreviewArchiveGlyphW);
        const int indent_step = S(kPreviewArchiveIndent);
        const int name_gap = S(kPreviewArchiveNameGap);
        for (size_t i = 0; i < shown && y + row_h <= area.bottom; ++i) {
            const core::ArchiveEntry& ae = pv->archive_entries[i];
            int depth = 0;
            for (size_t cpos = 0; cpos < ae.name.size(); ++cpos) {
                if (ae.name[cpos] == L'/' || ae.name[cpos] == L'\\')
                    ++depth;
            }
            depth = std::clamp(depth, 0, kPreviewArchiveMaxIndent);
            int x = area.left + depth * indent_step;
            const int glyph_x = x;
            x += glyph_w + name_gap;
            const RECT glyph_rect{ glyph_x, y, glyph_x + glyph_w, y + row_h };
            draw_glyph(c, fonts_.glyph_small, ae.is_dir ? glyph::Folder : glyph::Page, glyph_rect,
                       ae.is_dir ? theme_.item_sub : theme_.cmd_icon);
            const int size_left = std::max(x + S(40), static_cast<int>(area.right) - size_w);
            std::wstring label = ae.name;
            if (ae.encrypted)
                label += L"  \u00B7 encrypted";
            c.text(fonts_.body, label, RECT{ x, y, size_left - S(4), y + row_h },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.item_text);
            if (!ae.is_dir) {
                c.text(fonts_.sub, core::format_size(ae.uncompressed),
                       RECT{ size_left, y, area.right, y + row_h },
                       DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.item_sub);
            }
            y += row_h;
        }
        if (hidden > 0 && y + row_h <= area.bottom) {
            c.text(fonts_.sub, L"\u2026 +" + std::to_wstring(hidden) + L" more",
                   RECT{ area.left, y, area.right, y + row_h },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_secondary);
        }
        return;
    }
    if (pv && pv->ok && (!pv->bgra.empty() || pv->kind == core::PreviewKind::Text)) {
        if (pv->kind == core::PreviewKind::Text) {
            const int title_h = S(24);
            const int meta_h = S(18);
            const int line_h = S(18);
            c.text(fonts_.display, core::display_name(e.name, false, show_extensions_),
                   RECT{ area.left, area.top, area.right, area.top + title_h },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
            std::wstring meta = e.type_name.empty() ? pv->format : e.type_name;
            if (!pv->format.empty() && !e.type_name.empty())
                meta += L" \u00B7 " + pv->format;
            if (e.size > 0)
                meta += L" \u00B7 " + core::format_size(e.size);
            c.text(fonts_.sub, meta, RECT{ area.left, area.top + title_h, area.right, area.top + title_h + meta_h },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.item_sub);
            const int y0 = area.top + title_h + meta_h + S(10);
            const int max_lines = std::max(1, static_cast<int>(area.bottom) - y0) / std::max(1, line_h);
            if (pv->text.empty()) {
                c.text(fonts_.body, L"(Empty file)", RECT{ area.left, y0, area.right, y0 + line_h },
                       DT_LEFT | DT_END_ELLIPSIS, theme_.text_tertiary);
                return;
            }
            const auto lines = wrap_text(c, fonts_.body, pv->text, aw, max_lines);
            int y = y0;
            for (const auto& line : lines) {
                c.text(fonts_.body, line, RECT{ area.left, y, area.right, y + line_h }, DT_LEFT | DT_END_ELLIPSIS,
                       theme_.text);
                y += line_h;
            }
            return;
        }
        if (pv->w > 0 && pv->h > 0 && !pv->bgra.empty()) {
            // Paint scales the cached master/vector image immediately to fit the pane geometry
            // (aspect preserved, bilinear premultiplied) so divider drag/window resize never
            // flashes "Loading" or triggers a decode per pixel.
            const double fit = std::min(1.0, std::min(static_cast<double>(aw) / pv->w,
                                                  static_cast<double>(ah) / pv->h));
            const int tw = std::max(1, static_cast<int>(std::lround(pv->w * fit)));
            const int th = std::max(1, static_cast<int>(std::lround(pv->h * fit)));
            const int x = area.left + (aw - tw) / 2;
            const int y = area.top + (ah - th) / 2;
            std::vector<uint32_t> scaled;
            const uint32_t* pixels = pv->bgra.data();
            int stride_px = pv->w;
            if (tw != pv->w || th != pv->h) {
                scaled.assign(static_cast<size_t>(tw) * static_cast<size_t>(th), 0);
                const double sx = static_cast<double>(pv->w) / tw;
                const double sy = static_cast<double>(pv->h) / th;
                for (int dy = 0; dy < th; ++dy) {
                    const double fy = std::max(0.0, (dy + 0.5) * sy - 0.5);
                    const int y0 = std::min(pv->h - 1, static_cast<int>(std::floor(fy)));
                    const int y1 = std::min(pv->h - 1, y0 + 1);
                    const double ty = std::clamp(fy - y0, 0.0, 1.0);
                    for (int dx = 0; dx < tw; ++dx) {
                        const double fx = std::max(0.0, (dx + 0.5) * sx - 0.5);
                        const int x0 = std::min(pv->w - 1, static_cast<int>(std::floor(fx)));
                        const int x1 = std::min(pv->w - 1, x0 + 1);
                        const double tx = std::clamp(fx - x0, 0.0, 1.0);
                        const uint32_t p00 = pv->bgra[static_cast<size_t>(y0) * pv->w + x0];
                        const uint32_t p10 = pv->bgra[static_cast<size_t>(y0) * pv->w + x1];
                        const uint32_t p01 = pv->bgra[static_cast<size_t>(y1) * pv->w + x0];
                        const uint32_t p11 = pv->bgra[static_cast<size_t>(y1) * pv->w + x1];
                        auto ch = [&](int shift) {
                            const double c00 = (p00 >> shift) & 0xFF;
                            const double c10 = (p10 >> shift) & 0xFF;
                            const double c01 = (p01 >> shift) & 0xFF;
                            const double c11 = (p11 >> shift) & 0xFF;
                            const double top = c00 + (c10 - c00) * tx;
                            const double bot = c01 + (c11 - c01) * tx;
                            return static_cast<uint32_t>(std::clamp(std::lround(top + (bot - top) * ty), 0L, 255L));
                        };
                        scaled[static_cast<size_t>(dy) * tw + dx] =
                            (ch(24) << 24) | (ch(16) << 16) | (ch(8) << 8) | ch(0);
                    }
                }
                pixels = scaled.data();
                stride_px = tw;
            }
            if (pv->kind == core::PreviewKind::Audio) {
                const int rad = std::min({ S(4), tw / 4, th / 4 });
                if (rad > 0)
                    c.blend_premul_rounded(x, y, tw, th, pixels, stride_px * 4, rad);
                else
                    c.blend_premul(x, y, tw, th, pixels, stride_px * 4);
                if (!pv->text.empty())
                    c.text(fonts_.sub, pv->text,
                           RECT{ area.left, area.bottom - S(22), area.right, area.bottom },
                           DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                           theme_.text_secondary);
            } else {
                c.blend_premul(x, y, tw, th, pixels, stride_px * 4);
            }
            return;
        }
    }
    if (!resolved) {
        if (e.is_dir)
            centered_msg(L"No preview available.");
        else
            centered_msg(L"Loading preview\u2026");
        return;
    }
    // Resolved failure: archive shows its clear message; audio keeps its metadata card.
    if (resolved_pv && resolved_pv->kind == core::PreviewKind::Archive) {
        fallback(resolved_pv->message.empty() ? L"Could not read this ZIP archive."
                                               : resolved_pv->message.c_str());
        return;
    }
    if (e.is_dir || core::is_audio_file(e.name)) {
        if (!e.is_dir && core::is_audio_file(e.name)) {
            c.text(fonts_.display, core::display_name(e.name, false, show_extensions_),
                   RECT{ area.left, area.top, area.right, area.top + S(24) },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
            std::wstring meta = e.type_name;
            if (e.size > 0)
                meta += L" \u00B7 " + core::format_size(e.size);
            c.text(fonts_.sub, meta, RECT{ area.left, area.top + S(24), area.right, area.top + S(42) },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.item_sub);
            centered_msg(L"No album art available.");
            return;
        }
        centered_msg(L"No preview available.");
        return;
    }
    fallback(L"No preview available.");
}

void ExplorerApp::paint_details_pane(Canvas& c, const RECT& area)
{
    const auto entries = selected_entries();
    if (entries.empty()) {
        RECT hint{ area.left, area.top + S(36), area.right, area.top + S(60) };
        c.text(fonts_.body, L"Select a file to see details.", hint, DT_CENTER | DT_END_ELLIPSIS, theme_.text_tertiary);
        return;
    }
    if (entries.size() > 1) {
        uint64_t total = 0;
        for (const auto* e : entries)
            total += e->size;
        c.text(fonts_.display, std::to_wstring(entries.size()) + L" items selected",
               RECT{ area.left, area.top, area.right, area.top + S(24) }, DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
        c.text(fonts_.body, L"Total size: " + core::format_size(total),
               RECT{ area.left, area.top + S(28), area.right, area.top + S(48) }, DT_LEFT | DT_END_ELLIPSIS,
               theme_.item_sub);
        return;
    }
    const core::FileEntry& e = *entries[0];
    const int isz = S(48);
    if (!e.is_dir && (e.is_image || core::is_audio_file(e.name))) {
        if (const core::ThumbResult* th = thumb_for(e, isz)) {
            const int tw = std::min(th->w, isz);
            const int thh = std::min(th->h, isz);
            c.blend_premul(area.left + (isz - tw) / 2, area.top + (isz - thh) / 2, tw, thh, th->bgra.data(),
                           th->w * 4);
        } else {
            draw_item_icon(c, e, area.left, area.top, isz);
        }
    } else {
        draw_item_icon(c, e, area.left, area.top, isz);
    }
    const int tx = area.left + isz + S(12);
    c.text(fonts_.display, core::display_name(e.name, e.is_dir, show_extensions_),
           RECT{ tx, area.top + S(2), area.right, area.top + S(26) }, DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
    c.text(fonts_.sub, e.type_name, RECT{ tx, area.top + S(26), area.right, area.top + S(44) },
           DT_LEFT | DT_END_ELLIPSIS, theme_.item_sub);
    c.fill_rect(area.left, area.top + S(58), area.right, area.top + S(59), theme_.separator);

    struct Row {
        const wchar_t* label;
        std::wstring value;
    };
    std::vector<Row> rows;
    rows.push_back({ L"Type", e.type_name });
    if (!e.is_dir)
        rows.push_back({ L"Size", core::format_size(e.size) });
    rows.push_back({ L"Date modified", core::format_filetime(e.mtime) });
    rows.push_back({ L"Date created", core::format_filetime(e.ctime) });
    const std::wstring location = e.is_drive ? e.path : core::parent_path(e.path);
    if (!location.empty() && location != core::kThisPcPath)
        rows.push_back({ L"Location", location });
    if (e.is_drive) {
        for (const auto& d : tab().drives) {
            if (core::iequals(d.root, e.path)) {
                rows.push_back({ L"Capacity", core::format_capacity_line(d.free, d.total) });
                rows.push_back({ L"File system", d.fs });
                break;
            }
        }
    }
    int y = area.top + S(70);
    for (const auto& row : rows) {
        if (y + S(26) > area.bottom)
            break;
        if (!row.value.empty()) {
            c.text(fonts_.sub, row.label, RECT{ area.left, y, area.left + S(86), y + S(26) },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.item_sub);
            c.text(fonts_.body, row.value, RECT{ area.left + S(90), y, area.right, y + S(26) },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
        }
        y += S(28);
    }
}

void ExplorerApp::paint_status(Canvas& c)
{
    if (tabs_.empty())
        return;
    const RECT s = layout_.status;
    c.fill_rect(s.left, s.top, s.right, s.bottom, theme_.status_bg);
    c.fill_rect(s.left, s.top, s.right, s.top + std::max(1, S(1)), theme_.separator);
    if (picker_mode_ != 0) {
        const TabState& t = tab();
        const std::wstring hint = picker_mode_ == 1
            ? (core::is_this_pc(t.path) ? L"Open a folder, then select it" : t.path)
            : (core::selected_count(t.selected) > 0 ? L"Selected items ready" : L"Select one or more files");
        c.text(fonts_.app_body, hint, RECT{ s.left + S(16), s.top, layout_.picker_select.left - S(12), s.bottom },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.status_text);
        auto pbutton = [&](const RECT& r, const wchar_t* label, bool primary, Hit::Kind kind) {
            if (rect_empty(r))
                return;
            const bool hot = hover_.kind == kind;
            const COLORREF fill = primary
                ? (hot ? theme_.accent_pressed : theme_.accent)
                : (hot ? theme_.cmd_hover : theme_.dialog_bg);
            const COLORREF edge = primary ? fill : theme_.dialog_border;
            c.boxed(r.left, r.top, r.right, r.bottom, S(4), fill, edge);
            c.text(fonts_.app_body_strong, label, r,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                   primary ? theme_.on_accent : theme_.menu_text);
        };
        const wchar_t* sel_label = picker_mode_ == 1 ? L"Select folder" : L"Select files";
        pbutton(layout_.picker_select, sel_label, true, Hit::Kind::PickerSelect);
        pbutton(layout_.picker_cancel, L"Cancel", false, Hit::Kind::PickerCancel);
        return;
    }
    const TabState& t = tab();
    const size_t count = t.arrangement.items.size();
    const size_t sel = core::selected_count(t.selected);
    const uint64_t bytes = core::selected_bytes(t.entries, t.arrangement.items, t.selected);
    const std::wstring items = core::format_count_label(count, 0, 0);
    const int left = s.left + S(12);
    const int text_top = s.top + S(1);
    c.text(fonts_.body, items, RECT{ left, text_top, s.right - S(90), s.bottom }, DT_LEFT | DT_END_ELLIPSIS,
           theme_.status_text);
    if (sel > 0) {
        const int items_w = static_cast<int>(text_measure(fonts_.body, items).cx);
        const std::wstring summary = core::format_selection_summary(sel, bytes);
        c.text(fonts_.body, summary, RECT{ left + items_w + S(23), text_top, s.right - S(90), s.bottom },
               DT_LEFT | DT_END_ELLIPSIS, theme_.status_text);
    }

    // Notice / toast at the right, before the view toggles.
    if (!notice_.empty()) {
        const int notice_right = layout_.status_details_toggle.left - S(8);
        const int notice_left = std::max(left + S(220), notice_right - S(430));
        if (notice_right > notice_left)
            c.text(fonts_.body, notice_, RECT{ notice_left, text_top, notice_right, s.bottom },
                   DT_RIGHT | DT_END_ELLIPSIS,
                   notice_error_ ? theme_.caption_close_hover : theme_.text_secondary);
    }

    // Right view switchers: Details (left) and Large icons (right). Active state reflects the
    // current tab view; preview/details panes remain on Alt+P / View menu.
    auto toggle = [&](const RECT& r, IconId icon, bool active, bool hovered) {
        const bool pressed = hovered && (GetKeyState(VK_LBUTTON) & 0x8000) != 0;
        if (active || hovered)
            c.round_fill(r.left + S(2), r.top + S(2), r.right - S(2), r.bottom - S(2), S(4),
                         pressed ? theme_.pressed : theme_.cmd_hover);
        const int isz = S(16);
        draw_icon(c, icon, (r.left + r.right) / 2 - isz / 2, (r.top + r.bottom) / 2 - isz / 2, isz,
                  active ? theme_.text : theme_.cmd_icon, active ? theme_.accent : theme_.cmd_icon, &fonts_);
    };
    toggle(layout_.status_details_toggle, IconId::ViewDetails,
           tab().view == core::ViewMode::Details, hover_.kind == Hit::Kind::StatusDetails);
    toggle(layout_.status_large_toggle, IconId::ViewLarge,
           tab().view == core::ViewMode::Large, hover_.kind == Hit::Kind::StatusLarge);
}

void ExplorerApp::paint_rename_overlay(Canvas& c)
{
    if (!rename_active_)
        return;
    const RECT edit = rename_edit_rect();
    if (rect_empty(edit))
        return;
    c.boxed(edit.left, edit.top, edit.right, edit.bottom, S(2), theme_.edit_bg, theme_.accent);
    const RECT tr{ edit.left + S(6), edit.top, edit.right - S(6), edit.bottom };
    const int tw = static_cast<int>(text_measure(fonts_.item, rename_text_).cx);
    const int avail = rect_w(tr);
    if (rename_replace_ && rename_sel_len_ > 0 && !rename_text_.empty()) {
        const size_t sel_len = std::min(rename_sel_len_, rename_text_.size());
        const std::wstring selected = rename_text_.substr(0, sel_len);
        const std::wstring rest = rename_text_.substr(sel_len);
        const int sel_w = static_cast<int>(text_measure(fonts_.item, selected).cx);
        const int fill_w = std::max(S(4), std::min(sel_w, avail));
        c.fill_rect(tr.left - S(2), edit.top + S(3), tr.left + fill_w + S(2), edit.bottom - S(3),
                    theme_.edit_selection);
        c.text(fonts_.item, selected, tr, DT_LEFT | DT_END_ELLIPSIS, theme_.edit_selection_text);
        if (!rest.empty() && sel_w < avail) {
            RECT rr{ tr.left + sel_w, tr.top, tr.right, tr.bottom };
            c.text(fonts_.item, rest, rr, DT_LEFT | DT_END_ELLIPSIS, theme_.text);
        }
    } else {
        c.text(fonts_.item, rename_text_, tr, DT_LEFT | DT_END_ELLIPSIS, theme_.text);
        const size_t cur = std::min(rename_cursor_, rename_text_.size());
        const int prefix_w = cur > 0
            ? static_cast<int>(text_measure(fonts_.item, rename_text_.substr(0, cur)).cx)
            : 0;
        const int caret_x = tr.left + std::min(std::max(0, prefix_w + S(1)), std::max(0, avail - S(1)));
        if ((rename_text_.empty() || tw <= avail) && caret_visible())
            c.fill_rect(caret_x, edit.top + S(5), caret_x + std::max(1, S(1)), edit.bottom - S(5), theme_.text);
    }
}

void ExplorerApp::draw_menu(Canvas& c, const Menu& menu, int level)
{
    const double e = menu_open_progress(menu);
    if (e >= 0.999) {
        draw_menu_content(c, menu, level);
        return;
    }
    // Render the settled popup into a layer, pre-filled with the destination backdrop, then
    // alpha-blend/scale/slide it for this frame (no flicker, no opaque corner ghosting).
    const RECT r = menu.rect;
    const int pad = S(24);
    const int layer_l = r.left - pad;
    const int layer_t = r.top - pad;
    const int layer_w = rect_w(r) + pad * 2;
    const int layer_h = rect_h(r) + pad * 2;
    if (layer_w <= 0 || layer_h <= 0)
        return;
    Canvas layer;
    if (!layer.begin(c.dc(), layer_w, layer_h, theme_.menu_bg, dpi_, layer_l, layer_t)) {
        draw_menu_content(c, menu, level);
        return;
    }
    const double scale = menu.anim_scale ? 0.94 + 0.06 * e : 1.0;
    const int off_x = static_cast<int>(std::lround((1.0 - e) * S(menu.anim_dx)));
    const int off_y = static_cast<int>(std::lround((1.0 - e) * S(menu.anim_dy)));
    int dst_l = layer_l + off_x;
    int dst_t = layer_t + off_y;
    int dst_w = layer_w;
    int dst_h = layer_h;
    if (menu.anim_scale) {
        dst_l = menu.anim_origin.x + static_cast<int>(std::lround((layer_l - menu.anim_origin.x) * scale)) + off_x;
        dst_t = menu.anim_origin.y + static_cast<int>(std::lround((layer_t - menu.anim_origin.y) * scale)) + off_y;
        dst_w = static_cast<int>(std::lround(layer_w * scale));
        dst_h = static_cast<int>(std::lround(layer_h * scale));
    }
    layer.capture_backdrop(c, dst_l, dst_t, dst_w, dst_h);
    draw_menu_content(layer, menu, level);
    const int alpha = std::clamp(static_cast<int>(std::lround(e * 255.0)), 0, 255);
    layer.blend_over(c, dst_l, dst_t, dst_w, dst_h, alpha);
}

void ExplorerApp::draw_menu_content(Canvas& c, const Menu& menu, int level)
{
    const RECT r = menu.rect;
    const MenuStyle st = menu_style(menu.kind, menu.classic_style);
    const bool modern = st.modern;
    const bool classic_ctx = !st.flyout && !modern &&
                             (menu.kind == MenuKind::Context || menu.kind == MenuKind::OpenWithSub ||
                              menu.kind == MenuKind::SendToSub || menu.kind == MenuKind::ShellSub);
    const int radius = S(st.radius);
    const int border = std::max(1, S(1));  // 1 px logical hairline outline (native Win11 flyout)
    // All menu/flyout surfaces (modern context + submenus, classic, View/Sort/Group/New/More
    // dropdowns, picker/overflow menus) use only the rounded 1 px card border as their contour:
    // no external shadow layers are painted, so no gray band/strip can leak below or around the
    // actual rounded menu rect (the previous layered draw extended several px past the card).
    const COLORREF panel_border = modern ? theme_.menu_modern_border
                                   : classic_ctx ? theme_.menu_classic_border : theme_.menu_border;
    c.round_fill(r.left, r.top, r.right, r.bottom, radius, panel_border);
    if (modern)
        c.round_fill(r.left + border, r.top + border, r.right - border, r.bottom - border,
                     std::max(0, radius - border), theme_.menu_modern_bg);
    else if (classic_ctx)
        c.round_fill(r.left + border, r.top + border, r.right - border, r.bottom - border,
                     std::max(0, radius - border), theme_.menu_classic_bg);
    else
        c.round_fill_vertical(r.left + border, r.top + border, r.right - border, r.bottom - border,
                              std::max(0, radius - border), theme_.menu_bg_top, theme_.menu_bg_bottom);

    // Win11 modern context menu: horizontal Cut/Copy/Rename/Share/Delete bar on the cursor-near
    // edge, slightly darker surface, 1 px divider, 5 equal columns + 4 vertical 36 px dividers.
    if (modern && menu.command_bar && !rect_empty(menu.command_bar_rect)) {
        const RECT br = menu.command_bar_rect;
        const int cr = std::max(0, radius - border);
        c.round_fill_corners(br.left, br.top, br.right, br.bottom, cr, theme_.menu_modern_bar_bg,
                             menu.command_bar_top, menu.command_bar_top,
                             !menu.command_bar_top, !menu.command_bar_top);
        const int line_y = menu.command_bar_top ? br.bottom : br.top - border;
        c.fill_rect(r.left + border, line_y, r.right - border, line_y + border,
                    theme_.menu_modern_bar_divider);
        for (int bi = 1; bi < 5; ++bi) {
            const int x = menu.command_buttons[bi].left - border;
            c.fill_rect(x, br.top + S(11), x + border, br.top + S(47), theme_.menu_modern_bar_divider);
        }
        static const wchar_t kBarGlyphs[5] = { glyph::Cut, glyph::Copy, glyph::Rename, glyph::Share,
                                               glyph::Delete };
        static const wchar_t* kBarLabels[5] = { L"Cut", L"Copy", L"Rename", L"Share", L"Delete" };
        for (int bi = 0; bi < 5; ++bi) {
            const RECT btn = menu.command_buttons[bi];
            const bool enabled = modern_context_bar_enabled(bi);
            const bool hot = hover_.kind == Hit::Kind::MenuCmdBar && hover_.index == bi;
            const bool pressed = pressed_.kind == Hit::Kind::MenuCmdBar && pressed_.index == bi && hot;
            if ((hot || pressed) && enabled) {
                // Win11 modern command-bar hover is clearly visible (not the subtle list-row tint).
                const COLORREF hover_fill = blend_color(theme_.menu_modern_bar_bg, theme_.menu_modern_text,
                                                        pressed ? 0.10 : 0.065);
                c.round_fill(btn.left + S(2), btn.top + S(2), btn.right - S(2), btn.bottom - S(2), S(4),
                             hover_fill);
            }
            const COLORREF col = enabled ? theme_.menu_modern_text : theme_.menu_disabled;
            const int isz = S(16);
            const int cx = (btn.left + btn.right) / 2;
            draw_glyph(c, fonts_.glyph, kBarGlyphs[bi],
                       RECT{ cx - isz / 2, br.top + S(12), cx + isz / 2, br.top + S(12) + isz }, col);
            c.text(fonts_.body, kBarLabels[bi],
                   RECT{ btn.left, br.top + S(30), btn.right, br.top + S(56) },
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, col);
        }
    }

    // Rows are clipped to the panel; when the menu is taller than the usable area it scrolls
    // and shows small chevrons at the clipped edge.
    const RECT clip{ r.left, r.top + border, r.right, r.bottom - border };
    const COLORREF menu_chev = modern ? theme_.menu_modern_shortcut : theme_.menu_chevron;
    // Tall menus scroll with the wheel/arrow keys; no stray scroll-chevron indicator is painted
    // over the last row (it read as an unexplained dropdown arrow in the context menu).

    for (size_t i = 0; i < menu.items.size(); ++i) {
        const MenuItem& it = menu.items[i];
        const bool footer_item = menu.footer_pinned && i + 2 >= menu.items.size();
        const int row_clip_bottom = menu.footer_pinned && !footer_item ? menu.footer_sep_rect.top
                                                                      : clip.bottom;
        if (it.rect.top < clip.top || it.rect.bottom > row_clip_bottom)
            continue;  // partially scrolled-out rows are not painted
        if (it.kind == MenuItem::Kind::Separator) {
            const int th = std::max(1, S(1));
            const int mid = static_cast<int>(it.rect.top) + (rect_h(it.rect) - th) / 2;
            const int inset = S(st.sep_inset);
            const COLORREF sep_col = modern ? theme_.menu_modern_sep
                                     : classic_ctx ? theme_.menu_classic_sep
                                     : st.flyout ? blend_color(theme_.menu_bg, theme_.menu_border, 0.45)
                                                 : theme_.menu_sep;
            c.fill_rect(it.rect.left + inset, mid, it.rect.right - inset, mid + th, sep_col);
            continue;
        }
        const bool current =
            ((level == 0 && hover_.kind == Hit::Kind::MenuItem) ||
             (level > 0 && hover_.kind == Hit::Kind::SubMenuItem && hover_.level == level)) &&
            hover_.index == static_cast<int>(i);
        // The parent row that owns the open submenu stays highlighted while the pointer is in
        // the submenu or still on that row; hovering another row of this same menu takes over
        // immediately (no double highlight while the submenu-open delay counts down).
        const bool hover_other_row_here =
            (level == 0 && hover_.kind == Hit::Kind::MenuItem && hover_.index != static_cast<int>(i)) ||
            (level > 0 && hover_.kind == Hit::Kind::SubMenuItem && hover_.level == level &&
             hover_.index != static_cast<int>(i));
        const bool parent_active = !hover_other_row_here &&
                                   menus_.size() > static_cast<size_t>(level + 1) &&
                                   menus_[static_cast<size_t>(level + 1)].parent_row == static_cast<int>(i);
        const bool hovered = it.enabled && (current || parent_active);
        if (hovered) {
            if (modern)
                c.round_fill(it.rect.left + S(4), it.rect.top + S(2), it.rect.right - S(4),
                             it.rect.bottom - S(2), S(4), theme_.menu_modern_hover);
            else if (classic_ctx)
                c.round_fill(it.rect.left + S(4), it.rect.top, it.rect.right - S(4), it.rect.bottom, S(2),
                             theme_.menu_classic_hover);
            else {
                const int hy = S(st.row_h >= 30 ? 3 : 0);
                c.round_fill(it.rect.left + S(4), it.rect.top + hy, it.rect.right - S(4),
                             it.rect.bottom - hy, S(4),
                             st.flyout ? theme_.menu_hover : theme_.menu_hover_classic);
            }
        }
        const int cy = (it.rect.top + it.rect.bottom) / 2;
        const COLORREF text_col = it.enabled
            ? (modern ? theme_.menu_modern_text
                      : classic_ctx ? theme_.menu_classic_text : theme_.menu_text)
            : theme_.menu_disabled;
        const COLORREF accent_col = it.enabled ? theme_.accent : theme_.menu_disabled;

        if (st.mark_x > 0 && it.checked) {
            const int cx = it.rect.left + S(st.mark_x);
            if (it.radio) {
                const int r = std::max(2, S(st.flyout ? 2 : 3));
                c.fill_circle(cx, cy, r, it.enabled ? theme_.menu_bullet : theme_.menu_disabled);
            } else {
                const int cs = S(12);
                const COLORREF check_col =
                    st.flyout ? accent_col : (it.enabled ? theme_.menu_check : theme_.menu_disabled);
                draw_icon(c, IconId::CheckMark, cx - cs / 2, cy - cs / 2, cs,
                          check_col, accent_col, &fonts_);
            }
        }
        if (it.shell_icon_w > 0 && it.shell_icon_h > 0 && !it.shell_icon_bgra.empty()) {
            const int isz = S(st.icon_size);
            const int ix = it.rect.left + S(st.icon_x) - isz / 2;
            draw_bgra_scaled(c, it.shell_icon_bgra, it.shell_icon_w, it.shell_icon_h, ix, cy - isz / 2, isz);
        } else if (st.icons && it.icon != IconId::None) {
            const int isz = S(st.icon_size);
            const int ix = it.rect.left + S(st.icon_x) - isz / 2;
            draw_icon(c, it.icon, ix, cy - isz / 2, isz, text_col, accent_col, &fonts_);
        }
        const UiFont& menu_font = (st.flyout || modern) ? fonts_.menu_flyout
                                 : classic_ctx ? fonts_.menu_classic : fonts_.menu;
        const int label_l = it.rect.left + S(st.text_x);
        const int short_r = it.rect.right - S(it.submenu != MenuKind::None ? st.chevron_right + 10 : 12);
        // Optical lift: flyout/dropdown and modern menu text sits on the icon/bullet axis; the
        // DirectWrite line box centers ~1 logical px low at the 14 px menu font.
        const int text_lift = (st.flyout || modern) ? S(kMenuTextLift) : 0;
        const int text_top = it.rect.top - text_lift;
        const int text_bottom = it.rect.bottom - text_lift;
        int label_r = short_r;
        if (modern) {
            if (!it.shortcut.empty()) {
                const int sx = it.rect.left + S(st.shortcut_x);
                c.text(fonts_.body, it.shortcut, RECT{ sx, text_top, it.rect.right - S(12), text_bottom },
                       DT_LEFT | DT_END_ELLIPSIS,
                       it.enabled ? theme_.menu_modern_shortcut : theme_.menu_disabled);
                label_r = std::min(label_r, sx - S(8));
            }
        } else if (!classic_ctx && !it.shortcut.empty()) {
            // Classic shell menus do not render keyboard shortcuts; flyouts/column/edit menus do.
            const int sw = static_cast<int>(text_measure(menu_font, it.shortcut).cx);
            c.text(menu_font, it.shortcut, RECT{ label_l, text_top, short_r, text_bottom },
                   DT_RIGHT | DT_END_ELLIPSIS,
                   it.enabled ? theme_.menu_shortcut : theme_.menu_disabled);
            label_r = std::max(label_l, short_r - sw - S(16));
        }
        UiFont f = menu_font;
        if (it.bold && !modern)
            f.weight = 600;
        label_r = std::max(label_l, label_r);
        c.text(f, it.label, RECT{ label_l, text_top, label_r, text_bottom }, DT_LEFT | DT_END_ELLIPSIS, text_col);
        if (it.submenu != MenuKind::None) {
            // Thin neutral chevron: modern ~18 px from right at y-center; classic same 4x7 shape.
            const int ccx = it.rect.right - S(st.chevron_right);
            const int half_h = S(st.flyout || modern ? 4 : 3);
            const int half_w = S(2);
            const int stroke = std::max(1, S(1));
            const COLORREF chev_col = !it.enabled ? theme_.menu_disabled
                                                  : (st.accent_chevron ? theme_.accent : menu_chev);
            c.line(ccx - half_w, cy - half_h, ccx + half_w, cy, stroke, chev_col);
            c.line(ccx + half_w, cy, ccx - half_w, cy + half_h, stroke, chev_col);
        }
    }
}

void ExplorerApp::paint_menus(Canvas& c)
{
    const uint64_t now = menu_clock_now();
    for (size_t i = 0; i < menus_.size(); ++i) {
        Menu& m = menus_[i];
        if (m.animating && now > m.anim_start_ms &&
            now - m.anim_start_ms >= static_cast<uint64_t>(std::max(0, m.anim_duration_ms)))
            m.animating = false;
        draw_menu(c, m, static_cast<int>(i));
    }
}

void ExplorerApp::paint_columns_dialog(Canvas& c)
{
    if (!columns_dialog_active_)
        return;
    const RECT r = layout_.col_dialog_rect;
    if (rect_empty(r))
        return;
    // Native dialog elevation + 1 px hairline surface (shared diffuse shadow language).
    draw_diffuse_panel_shadow(c, theme_, r, S(kSettingsRadius), S(1));
    c.boxed(r.left, r.top, r.right, r.bottom, S(kSettingsRadius), theme_.dialog_bg, theme_.menu_border);

    const int pad = S(16);
    c.text(fonts_.app_subtitle, L"More columns",
           RECT{ r.left + pad, r.top + pad, r.right - pad, r.top + pad + S(kAppSubtitleLine) },
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);

    const std::vector<core::ColumnId> ids = core::extra_column_order();
    const int focus_w = std::max(1, S(2));
    auto focus_ring = [&](const RECT& box, int index) {
        if (!columns_dialog_focus_visible_ || columns_dialog_focus_ != index)
            return;
        stroke_rect(c, RECT{ box.left - S(2), box.top - S(2), box.right + S(2), box.bottom + S(2) }, focus_w,
                    theme_.accent);
    };
    const int box_s = S(kOptionCheckboxSize);
    for (size_t i = 0; i < layout_.col_dialog_rows.size() && i < ids.size(); ++i) {
        const int raw = static_cast<int>(ids[i]);
        const RECT row = layout_.col_dialog_rows[i];
        const bool hovered = hover_.kind == Hit::Kind::ColumnDialogRow && hover_.index == static_cast<int>(i);
        const bool pressed = columns_dialog_pressed_.kind == Hit::Kind::ColumnDialogRow &&
                             columns_dialog_pressed_.index == static_cast<int>(i);
        if (hovered || pressed)
            c.round_fill(row.left + S(2), row.top + S(2), row.right - S(2), row.bottom - S(2), S(4),
                         pressed ? theme_.hover_strong : theme_.cmd_hover);
        const RECT box{ row.left + S(8), row.top + (rect_h(row) - box_s) / 2, row.left + S(8) + box_s,
                        row.top + (rect_h(row) - box_s) / 2 + box_s };
        const bool checked = raw >= 0 && static_cast<size_t>(raw) < columns_pending_.size() &&
                             columns_pending_[static_cast<size_t>(raw)] != 0;
        draw_checkbox(c, theme_, fonts_, box, checked);
        c.text(fonts_.app_body, core::column_label(static_cast<core::ColumnId>(raw)),
               RECT{ box.right + S(12), row.top, row.right - S(8), row.bottom },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
        focus_ring(RECT{ row.left + S(2), row.top + S(2), row.right - S(2), row.bottom - S(2) },
                   static_cast<int>(i));
    }
    const int rows = static_cast<int>(ids.size());
    auto draw_button = [&](const RECT& b, const wchar_t* label, bool primary, Hit::Kind kind, int focus_index) {
        if (rect_empty(b))
            return;
        const bool hovered = hover_.kind == kind;
        const bool pressed = columns_dialog_pressed_.kind == kind;
        if (primary) {
            const COLORREF fill = pressed ? blend_color(theme_.accent_pressed, theme_.text, 0.12)
                                           : (hovered ? theme_.accent_pressed : theme_.accent);
            c.boxed(b.left, b.top, b.right, b.bottom, S(4), fill, fill);
            c.text(fonts_.app_body_strong, label, b,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.on_accent);
        } else {
            const COLORREF fill = pressed ? theme_.hover_strong
                                           : (hovered ? theme_.cmd_hover : theme_.dialog_bg);
            c.boxed(b.left, b.top, b.right, b.bottom, S(4), fill, theme_.dialog_border);
            c.text(fonts_.app_body_strong, label, b,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
        }
        focus_ring(b, focus_index);
    };
    draw_button(layout_.col_dialog_ok, L"OK", true, Hit::Kind::ColumnDialogOk, rows);
    draw_button(layout_.col_dialog_cancel, L"Cancel", false, Hit::Kind::ColumnDialogCancel, rows + 1);
}

void ExplorerApp::paint_folder_options(Canvas& c)
{
    if (!folder_options_active_)
        return;
    const RECT r = layout_.fo_rect;
    if (rect_empty(r))
        return;
    // Soft flyout elevation + 1 px hairline dialog surface (shared diffuse shadow language).
    draw_diffuse_panel_shadow(c, theme_, r, S(kSettingsRadius), S(1));
    c.boxed(r.left, r.top, r.right, r.bottom, S(kSettingsRadius), theme_.dialog_bg, theme_.menu_border);

    const int pad = S(16);
    // Title.
    c.text(fonts_.app_subtitle, L"Folder Options",
           RECT{ r.left + pad, r.top + pad, r.right - pad, r.top + pad + S(kAppSubtitleLine) },
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);

    const Hit focus_hit = (folder_options_focus_visible_ && folder_options_focus_ >= 0 &&
                           static_cast<size_t>(folder_options_focus_) < folder_options_focus_order_.size())
                              ? folder_options_focus_order_[static_cast<size_t>(folder_options_focus_)]
                              : Hit{};
    const int focus_w = std::max(1, S(2));
    auto focus_ring = [&](const RECT& box, Hit::Kind kind, int index) {
        if (focus_hit.kind == kind && focus_hit.index == index)
            stroke_rect(c, RECT{ box.left - S(2), box.top - S(2), box.right + S(2), box.bottom + S(2) },
                        focus_w, theme_.accent);
    };

    // Tabs: active tab = semibold text + accent underline; hover = subtle neutral fill.
    auto draw_tab = [&](const RECT& tab, const wchar_t* label, int index) {
        if (rect_empty(tab))
            return;
        const bool active = folder_options_tab_ == index;
        const bool hovered = hover_.kind == Hit::Kind::FolderOptionsTab && hover_.index == index;
        if (active || hovered)
            c.round_fill(tab.left, tab.top, tab.right, tab.bottom, S(4),
                         active ? blend_color(theme_.accent, theme_.dialog_bg, 0.88) : theme_.cmd_hover);
        c.text(active ? fonts_.app_body_strong : fonts_.app_body, label, tab,
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX,
               active ? theme_.menu_text : theme_.text_secondary);
        if (active)
            c.round_fill(tab.left + S(8), tab.bottom - S(3), tab.right - S(8), tab.bottom, S(1),
                         theme_.accent);
        focus_ring(tab, Hit::Kind::FolderOptionsTab, index);
    };
    draw_tab(layout_.fo_tab_general, L"General", 0);
    draw_tab(layout_.fo_tab_view, L"View", 1);

    const int row_h = S(32);
    const int box_s = S(kOptionCheckboxSize);
    auto draw_group = [&](const RECT& g, const wchar_t* title) {
        if (rect_empty(g))
            return;
        c.boxed(g.left, g.top, g.right, g.bottom, S(4), theme_.dialog_bg, theme_.card_border);
        c.text(fonts_.app_body_strong, title,
               RECT{ g.left + S(12), g.top + S(8), g.right - S(12), g.top + S(8) + S(kAppBodyLine) },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
    };
    auto draw_option = [&](FolderOption id, const wchar_t* label, bool radio, bool checked) {
        const RECT row = layout_.fo_option_rects[static_cast<size_t>(id)];
        if (rect_empty(row))
            return;
        const int ix = row.left + S(8);
        const int iy = row.top + (row_h - box_s) / 2;
        const RECT box{ ix, iy, ix + box_s, iy + box_s };
        if (radio) {
            const int cx = ix + box_s / 2;
            const int cy = iy + box_s / 2;
            c.fill_circle(cx, cy, box_s / 2, checked ? theme_.accent : theme_.text_secondary);
            c.fill_circle(cx, cy, box_s / 2 - std::max(1, S(2)), theme_.dialog_bg);
            if (checked)
                c.fill_circle(cx, cy, S(5), theme_.accent);
        } else {
            draw_checkbox(c, theme_, fonts_, box, checked);
        }
        c.text(fonts_.app_body, label,
               RECT{ box.right + S(12), row.top, row.right - S(8), row.bottom },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
        focus_ring(row, Hit::Kind::FolderOptionsRow, static_cast<int>(id));
    };

    const core::FolderOptions& p = folder_options_pending_;
    if (folder_options_tab_ == 0) {
        draw_group(layout_.fo_group_browse, L"Browse folders");
        draw_option(FolderOption::OpenSameWindow, L"Open each folder in the same window", true,
                    !p.open_new_window);
        draw_option(FolderOption::OpenNewWindow, L"Open each folder in its own window", true,
                    p.open_new_window);
        draw_group(layout_.fo_group_click, L"Click items as follows");
        draw_option(FolderOption::SingleClick, L"Single-click to open an item (point to select)", true,
                    p.single_click);
        draw_option(FolderOption::DoubleClick, L"Double-click to open an item (single-click to select)",
                    true, !p.single_click);
    } else {
        draw_group(layout_.fo_group_files, L"Files and folders");
        draw_option(FolderOption::AlwaysShowIcons, L"Always show icons, never thumbnails", false,
                    p.always_show_icons);
        draw_option(FolderOption::CompactView, L"Decrease space between items (compact view)", false,
                    p.compact_view);
        {
            const RECT label_row = layout_.fo_option_rects[static_cast<size_t>(FolderOption::ShowHidden)];
            c.text(fonts_.app_body, L"Hidden files and folders:",
                   RECT{ label_row.left + S(40), label_row.top - S(kAppBodyLine), label_row.right - S(8),
                         label_row.top },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
        }
        draw_option(FolderOption::ShowHidden, L"Show hidden files, folders, and drives", true,
                    p.show_hidden);
        draw_option(FolderOption::DontShowHidden, L"Don't show hidden files, folders, or drives", true,
                    !p.show_hidden);
        draw_option(FolderOption::HideExtensions, L"Hide extensions for known file types", false,
                    p.hide_extensions);
        draw_option(FolderOption::HideOsFiles, L"Hide protected operating system files (Recommended)",
                    false, p.hide_os_files);
        draw_group(layout_.fo_group_nav, L"Navigation and selection");
        draw_option(FolderOption::ItemCheckBoxes, L"Use check boxes to select items", false,
                    p.item_check_boxes);
        draw_option(FolderOption::FullPathTitle, L"Display the full path in the title bar", false,
                    p.full_path_title);
    }

    auto draw_button = [&](const RECT& b, const wchar_t* label, bool primary, bool enabled, Hit::Kind kind) {
        if (rect_empty(b))
            return;
        const bool hovered = enabled && hover_.kind == kind;
        if (primary) {
            const COLORREF fill = hovered ? theme_.accent_pressed : theme_.accent;
            c.boxed(b.left, b.top, b.right, b.bottom, S(4), fill, fill);
            c.text(fonts_.app_body_strong, label, b,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.on_accent);
        } else {
            const COLORREF fill = hovered ? theme_.cmd_hover : theme_.dialog_bg;
            const COLORREF edge = enabled ? theme_.dialog_border : theme_.card_border;
            c.boxed(b.left, b.top, b.right, b.bottom, S(4), fill, edge);
            c.text(fonts_.app_body_strong, label, b,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                   enabled ? theme_.menu_text : theme_.text_disabled);
        }
        if (enabled)
            focus_ring(b, kind, -1);
    };
    if (folder_options_tab_ == 0) {
        draw_group(layout_.fo_group_pins, L"Quick access");
        draw_button(layout_.fo_import_pins, L"Import pinned folders from Explorer", false, true,
                    Hit::Kind::FolderOptionsImportPins);
        draw_button(layout_.fo_restore_quick, L"Restore Quick access defaults", false, true,
                    Hit::Kind::FolderOptionsRestoreQuick);
        if (!folder_options_import_status_.empty() && !rect_empty(layout_.fo_group_pins)) {
            const RECT status_r{ layout_.fo_import_pins.right + S(12), layout_.fo_import_pins.top,
                                 layout_.fo_group_pins.right - S(12),
                                 layout_.fo_import_pins.bottom };
            c.text(fonts_.app_caption, folder_options_import_status_, status_r,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                   theme_.text_secondary);
        }
    }
    draw_button(layout_.fo_restore, L"Restore Defaults", false, true, Hit::Kind::FolderOptionsRestore);
    draw_button(layout_.fo_ok, L"OK", true, true, Hit::Kind::FolderOptionsOk);
    draw_button(layout_.fo_apply, L"Apply", false, folder_options_dirty(), Hit::Kind::FolderOptionsApply);
    draw_button(layout_.fo_cancel, L"Cancel", false, true, Hit::Kind::FolderOptionsCancel);
}

void ExplorerApp::paint_settings(Canvas& c)
{
    if (!settings_active_)
        return;
    const RECT r = layout_.settings_rect;
    if (rect_empty(r))
        return;
    // Soft flyout elevation + 1 px hairline dialog surface (shared diffuse shadow language).
    draw_diffuse_panel_shadow(c, theme_, r, S(kSettingsRadius), S(1));
    c.boxed(r.left, r.top, r.right, r.bottom, S(kSettingsRadius), theme_.dialog_bg, theme_.menu_border);

    const int pad = S(kSettingsPad);
    const RECT title{ r.left + pad, r.top + pad,
                      rect_empty(layout_.settings_close) ? r.right - pad : layout_.settings_close.left - S(8),
                      r.top + pad + S(kAppTitleLine) };
    const int focus_w = std::max(1, S(2));
    auto focus_ring = [&](const RECT& box) {
        stroke_rect(c, RECT{ box.left - S(2), box.top - S(2), box.right + S(2), box.bottom + S(2) },
                    focus_w, theme_.accent);
    };

    // Header: title 28/36 semibold + dismiss X (32x32). This overlay is the About page
    // (app identity, credits, GitHub link, updates).
    c.text(fonts_.app_title, L"About",
           RECT{ r.left + pad, title.top, layout_.settings_close.left - S(8), title.bottom },
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
    if (!rect_empty(layout_.settings_close)) {
        if (hover_.kind == Hit::Kind::SettingsClose)
            c.round_fill(layout_.settings_close.left, layout_.settings_close.top, layout_.settings_close.right,
                         layout_.settings_close.bottom, S(4), theme_.cmd_hover);
        draw_glyph(c, fonts_.glyph, glyph::Cancel, layout_.settings_close, theme_.menu_text);
    }

    // App identity: 40 px tile with a 16 px Fluent folder glyph + name/version/tagline.
    const RECT tile = layout_.settings_tile;
    if (!rect_empty(tile)) {
        c.round_fill(tile.left, tile.top, tile.right, tile.bottom, S(8),
                     blend_color(theme_.accent, theme_.dialog_bg, 0.84));
        draw_glyph(c, fonts_.glyph, glyph::Folder, tile, theme_.accent);
    }
    c.text(fonts_.app_subtitle, L"LightExplorer", layout_.settings_name,
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
    c.text(fonts_.app_caption, L"Version " LIGHTEXPLORER_VERSION_WIDE L" \u00b7 MIT License",
           layout_.settings_sub,
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_secondary);
    c.text(fonts_.app_body, L"Native Windows 11 file manager \u00b7 Created by Daniel Khadour",
           layout_.settings_tagline,
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_secondary);

    // Standard neutral GitHub button (rest, hover, pressed, focus).
    const RECT link = layout_.settings_link;
    if (!rect_empty(link)) {
        const bool hover = hover_.kind == Hit::Kind::SettingsLink;
        const bool pressed = hover && (GetKeyState(VK_LBUTTON) & 0x8000) != 0;
        const COLORREF fill = pressed ? blend_color(theme_.control, theme_.text, 0.12)
                                      : (hover ? theme_.cmd_hover : theme_.control);
        c.boxed(link.left, link.top, link.right, link.bottom, S(4), fill, theme_.control_border);
        c.text(fonts_.app_body_strong, kAboutGithubLabel, link,
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
               theme_.menu_text);
        if (settings_focus_ == 1 && settings_focus_visible_)
            focus_ring(link);
    }

    // Startup & shortcuts card: three standard 40x20 toggles (label left, switch right).
    const int card_pad = S(kSettingsCardPad);
    const RECT prefs = layout_.settings_prefs_card;
    if (!rect_empty(prefs)) {
        c.boxed(prefs.left, prefs.top, prefs.right, prefs.bottom, S(kSettingsCardRadius),
                theme_.card, theme_.card_border);
        const int prefs_l = prefs.left + card_pad;
        const int prefs_r = prefs.right - card_pad;
        c.text(fonts_.app_subtitle, L"Startup & shortcuts",
               RECT{ prefs_l, prefs.top + card_pad, prefs_r,
                     prefs.top + card_pad + S(kAppSubtitleLine) },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, theme_.menu_text);
        static const wchar_t* const kLabels[3] = {
            L"Restore previous tabs on startup", L"Desktop shortcut", L"Start Menu shortcut"
        };
        const bool values[3] = { restore_tabs_on_startup_, desktop_shortcut_, start_menu_shortcut_ };
        for (int i = 0; i < 3; ++i) {
            const RECT row = layout_.settings_toggle_rows[i];
            const RECT sw = layout_.settings_toggle_switches[i];
            if (rect_empty(row) || rect_empty(sw))
                continue;
            const bool enabled = settings_toggle_enabled(i);
            const bool on = values[i];
            const bool hot = hover_.kind == Hit::Kind::SettingsToggle && hover_.index == i;
            const bool pressed = hot && settings_pressed_toggle_ == i;
            c.text(fonts_.app_body, kLabels[i],
                   RECT{ row.left + S(8), row.top, sw.left - S(12), row.bottom },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                   enabled ? theme_.menu_text : theme_.text_disabled);
            COLORREF track = on ? theme_.accent : theme_.control;
            COLORREF edge = on ? track : theme_.control_border;
            COLORREF thumb = on ? theme_.on_accent : theme_.text_secondary;
            if (!enabled) {
                track = blend_color(theme_.control, theme_.dialog_bg, 0.45);
                edge = blend_color(theme_.control_border, theme_.dialog_bg, 0.45);
                thumb = blend_color(theme_.text_secondary, theme_.dialog_bg, 0.55);
            } else if (on) {
                if (pressed)
                    track = theme_.accent_pressed;
                else if (hot)
                    track = blend_color(theme_.accent, theme_.on_accent, 0.12);
                edge = track;
            } else if (pressed) {
                track = blend_color(theme_.control, theme_.text, 0.10);
            } else if (hot) {
                track = blend_color(theme_.control, theme_.text, 0.06);
            }
            c.boxed(sw.left, sw.top, sw.right, sw.bottom, S(10), track, edge);
            const int thumb_s = S(12);
            const int thumb_x = on ? sw.right - S(4) - thumb_s : sw.left + S(4);
            const int thumb_y = sw.top + (sw.bottom - sw.top - thumb_s) / 2;
            c.round_fill(thumb_x, thumb_y, thumb_x + thumb_s, thumb_y + thumb_s, S(6), thumb);
            if (settings_focus_ == 3 + i && settings_focus_visible_ && enabled)
                focus_ring(sw);
        }
    }

    // Text size card: 2x2 grid of font size cycling buttons with a section gap above it.
    const RECT fcard = layout_.settings_fonts_card;
    if (!rect_empty(fcard)) {
        c.boxed(fcard.left, fcard.top, fcard.right, fcard.bottom, S(kSettingsCardRadius),
                theme_.card, theme_.card_border);
        c.text(fonts_.app_subtitle, L"Text size",
               RECT{ fcard.left + card_pad, fcard.top + card_pad,
                     fcard.right - card_pad, fcard.top + card_pad + S(kAppSubtitleLine) },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, theme_.menu_text);
        static const wchar_t* const kFontRows[4] = {
            L"Sidebar", L"Main content", L"Menus", L"Top bar"
        };
        const int font_px[4] = { nav_font_size_, main_font_size_, menu_font_size_, chrome_font_size_ };
        for (int i = 0; i < 4; ++i) {
            const RECT frow = layout_.settings_font_rows[i];
            const RECT fbtn = layout_.settings_font_buttons[i];
            if (rect_empty(frow) || rect_empty(fbtn))
                continue;
            c.text(fonts_.app_body, kFontRows[i],
                   RECT{ frow.left + S(4), frow.top, fbtn.left - S(8), frow.bottom },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                   theme_.menu_text);
            const std::wstring flabel = std::to_wstring(font_px[i]) + L" px";
            const bool hot = hover_.kind == Hit::Kind::SettingsFontSize && hover_.index == i;
            const bool pressed = hot && (GetKeyState(VK_LBUTTON) & 0x8000) != 0;
            const COLORREF fill = pressed ? blend_color(theme_.control, theme_.text, 0.12)
                                          : (hot ? theme_.cmd_hover : theme_.control);
            c.boxed(fbtn.left, fbtn.top, fbtn.right, fbtn.bottom, S(4), fill, theme_.control_border);
            c.text(fonts_.app_body_strong, flabel, fbtn,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
                   theme_.menu_text);
            if (settings_focus_ == 6 + i && settings_focus_visible_)
                focus_ring(fbtn);
        }
    }

    // Updates card (height already computed from content in layout_settings).
    const RECT card = layout_.settings_card;
    if (rect_empty(card))
        return;
    c.boxed(card.left, card.top, card.right, card.bottom, S(kSettingsCardRadius), theme_.card,
            theme_.card_border);
    const int inner_l = card.left + card_pad;
    const int inner_r = card.right - card_pad;
    c.text(fonts_.app_subtitle, L"Updates",
           RECT{ inner_l, card.top + card_pad, inner_r, card.top + card_pad + S(kAppSubtitleLine) },
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, theme_.menu_text);

    const RECT sr = layout_.settings_status;
    if (!rect_empty(sr)) {
        const COLORREF status_color =
            update_state_ == UpdateUiState::Error ? theme_.caption_close_hover : theme_.text_secondary;
        const auto lines = text_wrap_measure(fonts_.app_body, settings_status_text(), rect_w(sr), 2);
        int sy = sr.top;
        for (const auto& line : lines) {
            c.text(fonts_.app_body, line, RECT{ sr.left, sy, sr.right, sy + S(kAppBodyLine) },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, status_color);
            sy += S(kAppBodyLine);
        }
    }
    const RECT track = layout_.settings_progress;
    if (!rect_empty(track)) {
        c.round_fill(track.left, track.top, track.right, track.bottom, S(3), theme_.drive_track);
        const int pct = update_state_ == UpdateUiState::Downloading ? std::clamp(update_progress_, 0, 100) : 100;
        const int full = static_cast<int>(track.right - track.left);
        const int fill_w = static_cast<int>(static_cast<long long>(full) * pct / 100);
        if (fill_w > 0)
            c.round_fill(track.left, track.top, track.left + std::max(S(6), fill_w), track.bottom, S(3),
                         theme_.accent);
    }
    const RECT nr = layout_.settings_note;
    if (!rect_empty(nr)) {
        const auto note_lines = text_wrap_measure(fonts_.app_body, settings_note_text(), rect_w(nr), 5);
        int ny = nr.top;
        for (const auto& line : note_lines) {
            c.text(fonts_.app_body, line, RECT{ nr.left, ny, nr.right, ny + S(kAppBodyLine) },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_secondary);
            ny += S(kAppBodyLine);
        }
    }

    // One adaptive primary button whose label/state changes with the update state.
    std::wstring label = L"Check for updates";
    switch (update_state_) {
    case UpdateUiState::Checking: label = L"Checking..."; break;
    case UpdateUiState::Available: label = L"Download & install"; break;
    case UpdateUiState::Downloading: label = L"Downloading..."; break;
    case UpdateUiState::Installing: label = L"Installing..."; break;
    case UpdateUiState::Installed: label = L"Update installed"; break;
    case UpdateUiState::Error: label = L"Retry"; break;
    default: break;
    }
    const RECT btn = layout_.settings_update;
    const bool enabled = settings_update_enabled();
    if (!rect_empty(btn)) {
        if (enabled) {
            const COLORREF fill = hover_.kind == Hit::Kind::SettingsUpdate ? theme_.accent_pressed : theme_.accent;
            c.boxed(btn.left, btn.top, btn.right, btn.bottom, S(4), fill, fill);
            c.text(fonts_.app_body_strong, label, btn,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.on_accent);
        } else {
            c.boxed(btn.left, btn.top, btn.right, btn.bottom, S(4), theme_.control, theme_.control_border);
            c.text(fonts_.app_body_strong, label, btn,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_disabled);
        }
        if (settings_focus_ == 0 && settings_focus_visible_ && enabled)
            focus_ring(btn);
    }
    if (settings_cancel_visible()) {
        const RECT cb = layout_.settings_cancel;
        if (!rect_empty(cb)) {
            const COLORREF fill = hover_.kind == Hit::Kind::SettingsCancel ? theme_.cmd_hover : theme_.control;
            c.boxed(cb.left, cb.top, cb.right, cb.bottom, S(4), fill, theme_.control_border);
            c.text(fonts_.app_body_strong, L"Cancel", cb,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
            if (settings_focus_ == 2 && settings_focus_visible_)
                focus_ring(cb);
        }
    }
}

}  // namespace ui
