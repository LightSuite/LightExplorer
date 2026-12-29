#include "explorer_app.h"

#include <algorithm>
#include <cmath>

#include "app_version.h"
#include "metrics.h"

namespace ui {

using namespace metrics;

namespace {

bool pt_in(const RECT& r, int x, int y)
{
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

bool rect_empty(const RECT& r)
{
    return r.right <= r.left || r.bottom <= r.top;
}

int rect_w(const RECT& r) { return std::max(0, static_cast<int>(r.right - r.left)); }
int rect_h(const RECT& r) { return std::max(0, static_cast<int>(r.bottom - r.top)); }

void stroke_rect(Canvas& c, const RECT& r, int th, COLORREF color)
{
    c.fill_rect(r.left, r.top, r.right, r.top + th, color);
    c.fill_rect(r.left, r.bottom - th, r.right, r.bottom, color);
    c.fill_rect(r.left, r.top, r.left + th, r.bottom, color);
    c.fill_rect(r.right - th, r.top, r.right, r.bottom, color);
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
        c.fill_rect(r.left, r.top, r.right, r.bottom, theme_.field_focus_fill);
        c.fill_rect(r.left + S(2), r.bottom - S(2), r.right - S(2), r.bottom, theme_.field_underline);
    } else {
        c.round_fill(r.left, r.top, r.right, r.bottom, radius, theme_.field_fill);
    }
}

void ExplorerApp::draw_item_icon(Canvas& c, const core::FileEntry& e, int x, int y, int px)
{
    if (icons_) {
        if (const core::IconImage* img = icons_->file_icon(e, px)) {
            if (img->w == px && img->h == px && !img->bgra.empty()) {
                c.blend_premul(x, y, img->w, img->h, img->bgra.data(), img->w * 4);
                return;
            }
        }
        // Cache lookup only on the paint path; path-based shell icons resolve on a worker.
        icons_->request_icon(e, px, [this]() { invalidate(); });
    }
    draw_file_icon_fallback(c, e, x, y, px, &fonts_);
}

void ExplorerApp::draw_thumb_or_icon(Canvas& c, const core::FileEntry& e, const RECT& box, int icon_px,
                                     bool allow_thumb)
{
    const int bw = rect_w(box);
    const int bh = rect_h(box);
    // Image files and audio (embedded album art/folder thumbnails) get shell/WIC thumbnails
    // in every view; folders request shell content previews when the cell is at least 32
    // logical px (grid/tiles/content).
    const bool dir_preview = allow_thumb && e.is_dir && icon_px >= S(32);
    const bool file_thumb =
        allow_thumb && !e.is_dir && (e.is_image || core::is_audio_file(e.name));
    if (dir_preview || file_thumb) {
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
    }
    const int ix = box.left + (bw - icon_px) / 2;
    const int iy = box.top + (bh - icon_px) / 2;
    draw_item_icon(c, e, ix, iy, icon_px);
}

void ExplorerApp::paint(Canvas& c)
{
    relayout();
    // Window base / content area (#FFFFFF in light, #202020 in dark).
    c.fill_rect(0, 0, client_w_, client_h_, theme_.base);

    paint_tab_strip(c);

    // Navigation row band (#CDD0D3) + divider, then the subtle light-gray command bar band.
    c.fill_rect(0, S(kTabStripH), client_w_, S(kTabStripH + kNavRowH), theme_.chrome);
    c.fill_rect(0, S(kTabStripH + kNavRowH), client_w_, S(kTabStripH + kNavRowH + kNavDividerH),
                theme_.nav_row_divider);
    // Re-draw the active tab so it merges seamlessly into the navigation row band.
    paint_nav_row(c);
    c.fill_rect(0, S(kCmdY), client_w_, S(kTopH), theme_.command_bar);
    c.fill_rect(0, S(kTopH) - std::max(1, S(1)), client_w_, S(kTopH), theme_.cmd_divider);
    paint_command_bar(c);
    paint_nav_pane(c);
    paint_content(c);
    paint_status(c);
    paint_rename_overlay(c);
    paint_menus(c);
    paint_dialog(c);
    paint_settings(c);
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

    // Bottom edge of the title band is visible only right of the active tab.
    int active_right = 0;
    if (!layout_.tab_rects.empty() && active_ >= 0 && static_cast<size_t>(active_) < layout_.tab_rects.size())
        active_right = layout_.tab_rects[static_cast<size_t>(active_)].right;
    c.fill_rect(active_right, strip_h - std::max(1, S(1)), client_w_, strip_h, theme_.title_edge);

    // Active tab fill merges into the nav row (drawn after the nav band so it joins it).
    for (size_t i = 0; i < layout_.tab_rects.size(); ++i) {
        const RECT r = layout_.tab_rects[i];
        const bool active = static_cast<int>(i) == active_;
        const bool hovered = (hover_.kind == Hit::Kind::Tab || hover_.kind == Hit::Kind::TabClose) &&
                             hover_.index == static_cast<int>(i);
        if (active)
            c.round_fill(r.left, r.top, r.right, r.bottom + S(10), S(kTabRadius), theme_.chrome);
        else if (hovered)
            c.round_fill(r.left + S(1), r.top + S(2), r.right - S(1), r.bottom - S(2), S(6), theme_.tab_hover);
    }
    for (size_t i = 0; i < layout_.tab_rects.size(); ++i) {
        const RECT r = layout_.tab_rects[i];
        const bool active = static_cast<int>(i) == active_;
        const TabState& t = tabs_[i];
        const std::wstring title = core::tab_title_for(t.path, t.drives.empty() ? drives_ : t.drives);
        const int isz = S(16);
        const int ix = r.left + S(8);
        const int iy = r.top + (rect_h(r) - isz) / 2;
        if (core::is_this_pc(t.path))
            draw_pc_icon(c, ix, iy, isz);
        else
            draw_icon(c, IconId::NewFolder, ix, iy, isz, theme_.title_text_active, theme_.accent, &fonts_);
        const RECT close = layout_.tab_close_rects[i];
        RECT tr{ r.left + S(34), r.top, close.left - S(2), r.bottom };
        c.text(active ? fonts_.tab : fonts_.tab_inactive, title, tr, DT_LEFT | DT_END_ELLIPSIS,
               active ? theme_.title_text_active : theme_.title_text_inactive);
        const bool close_hover = hover_.kind == Hit::Kind::TabClose && hover_.index == static_cast<int>(i);
        if (close_hover)
            c.round_fill(close.left + S(2), close.top + S(2), close.right - S(2), close.bottom - S(2), S(4),
                         theme_.cmd_hover);
        const int xs = S(10);
        draw_icon(c, IconId::CloseIcon, (close.left + close.right) / 2 - xs / 2,
                  (close.top + close.bottom) / 2 - xs / 2, xs,
                  close_hover ? theme_.title_text_active : theme_.title_text_active, theme_.title_text_active, &fonts_);
    }

    // "+" new tab button.
    {
        const RECT r = layout_.new_tab;
        if (!rect_empty(r)) {
            if (hover_.kind == Hit::Kind::NewTab)
                c.round_fill(r.left + S(4), r.top + S(4), r.right - S(4), r.bottom - S(4), S(4), theme_.cmd_hover);
            const int s = S(14);
            draw_icon(c, IconId::NewTabPlus, (r.left + r.right) / 2 - s / 2, (r.top + r.bottom) / 2 - s / 2, s,
                      theme_.title_text_active, theme_.accent, &fonts_);
        }
    }

    // Caption buttons: 46x32 logical hit rects centered in the 40 px strip (close rightmost).
    // Win11 glyph metrics: close X ~10-11 px span, minimize ~10 px line, maximize/restore
    // ~10 px square, all at a ~1 px stroke that scales with DPI.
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
        if (hovered)
            c.fill_rect(r.left, r.top, r.right, r.bottom,
                        pressed ? theme_.caption_close_pressed : theme_.caption_close_hover);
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
            c.round_fill(r.left + S(8), r.top + S(2), r.right - S(8), r.bottom - S(2), S(4), theme_.cmd_hover);
        const int gs = S(16);
        RECT gr{ (r.left + r.right) / 2 - gs / 2, cy - gs / 2, (r.left + r.right) / 2 + gs / 2, cy + gs / 2 };
        draw_glyph(c, fonts_.glyph, code, gr, enabled ? theme_.text : theme_.nav_disabled);
    };
    nav_button(Hit::Kind::Back, layout_.back, glyph::Back, !t.back.empty());
    nav_button(Hit::Kind::Forward, layout_.forward, glyph::Forward, !t.forward.empty());
    const bool can_up = !core::parent_path(t.path).empty();
    nav_button(Hit::Kind::Up, layout_.up, glyph::Up, can_up);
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
                c.fill_rect(caret_x, addr.top + S(7), caret_x + std::max(1, S(1)), addr.bottom - S(9), theme_.text);
            } else {
                c.text(fonts_.breadcrumb, shown, RECT{ inner_l, addr.top, text_r, addr.bottom },
                       DT_RIGHT | DT_END_ELLIPSIS, theme_.text);
                c.fill_rect(text_r, addr.top + S(7), text_r + std::max(1, S(1)), addr.bottom - S(9), theme_.text);
            }
        }
        // Clear "x" right button.
        const int cs = S(12);
        const int ccx = addr.right - S(18);
        draw_icon(c, IconId::CloseIcon, ccx - cs / 2, cy - cs / 2, cs, theme_.text_secondary, theme_.text_secondary,
                  &fonts_);
    } else {
        // Leading PC icon (also clickable -> This PC).
        const RECT ic = layout_.address_icon;
        if (!rect_empty(ic))
            draw_pc_icon(c, ic.left, ic.top, rect_w(ic));
        for (size_t i = 0; i < layout_.crumbs.size(); ++i) {
            const Crumb& cr = layout_.crumbs[i];
            if (cr.chevron_before) {
                const int cs = S(12);
                const int ccx = cr.rect.left - S(10);
                draw_icon(c, IconId::AddressChevron, ccx - cs / 2, cy - cs / 2, cs, theme_.breadcrumb_chevron,
                          theme_.breadcrumb_chevron, &fonts_);
            }
            const bool hovered = !cr.is_ellipsis && hover_.kind == Hit::Kind::Crumb && hover_.index == static_cast<int>(i);
            if (hovered)
                c.round_fill(cr.rect.left, cr.rect.top, cr.rect.right, cr.rect.bottom, S(4), theme_.cmd_hover);
            const std::wstring label = cr.is_ellipsis ? std::wstring(L"\u2026") : cr.label;
            c.text(fonts_.breadcrumb, label, cr.rect, DT_LEFT | DT_END_ELLIPSIS, theme_.breadcrumb_text);
        }
        // Trailing chevron after the last segment.
        if (!layout_.crumbs.empty()) {
            const RECT lr = layout_.crumbs.back().rect;
            const int cs = S(12);
            const int ccx = lr.right + S(6);
            if (ccx + cs / 2 < addr.right - S(6))
                draw_icon(c, IconId::AddressChevron, ccx - cs / 2, cy - cs / 2, cs, theme_.breadcrumb_chevron,
                          theme_.breadcrumb_chevron, &fonts_);
        }
    }

    // Search box.
    draw_field(c, layout_.search, search_focus_);
    const RECT sr = layout_.search;
    const int text_l = sr.left + S(12);
    const bool has_query = !t.search.empty();
    const int text_r = has_query ? layout_.search_clear.left - S(2) : sr.right - S(30);
    if (!has_query) {
        const std::wstring placeholder = L"Search " + folder_title();
        c.text(fonts_.breadcrumb, placeholder, RECT{ text_l, sr.top, text_r, sr.bottom },
               DT_LEFT | DT_END_ELLIPSIS, theme_.search_placeholder);
        if (search_focus_)
            c.fill_rect(text_l, sr.top + S(7), text_l + std::max(1, S(1)), sr.bottom - S(9), theme_.text);
        const int ms = S(16);
        draw_icon(c, IconId::Magnifier, sr.right - S(28), cy - ms / 2, ms, theme_.breadcrumb_chevron,
                  theme_.breadcrumb_chevron, &fonts_);
    } else {
        c.text(fonts_.breadcrumb, t.search, RECT{ text_l, sr.top, text_r, sr.bottom },
               DT_LEFT | DT_END_ELLIPSIS, theme_.text);
        if (search_focus_) {
            const int tw = static_cast<int>(text_measure(fonts_.breadcrumb, t.search).cx);
            const int caret_x = std::min(text_r - S(1), text_l + tw + S(1));
            c.fill_rect(caret_x, sr.top + S(7), caret_x + std::max(1, S(1)), sr.bottom - S(9), theme_.text);
        }
        const RECT clr = layout_.search_clear;
        if (hover_.kind == Hit::Kind::SearchClear)
            c.round_fill(clr.left + S(2), clr.top + S(2), clr.right - S(2), clr.bottom - S(2), S(4), theme_.cmd_hover);
        const int cs = S(12);
        draw_icon(c, IconId::CloseIcon, (clr.left + clr.right) / 2 - cs / 2, cy - cs / 2, cs, theme_.text_secondary,
                  theme_.text_secondary, &fonts_);
    }
}

void ExplorerApp::paint_command_bar(Canvas& c)
{
    if (tabs_.empty() || rect_empty(layout_.btn_new))
        return;
    const RECT nb = layout_.btn_new;
    const int cy = (nb.top + nb.bottom) / 2;
    const bool this_pc = core::is_this_pc(tab().path);
    const size_t sel = core::selected_count(tab().selected);
    const bool has_sel = sel > 0 && !this_pc;
    const int isz = S(16);
    auto pill_bg = [&](const RECT& r, bool active) {
        if (active)
            c.round_fill(r.left, r.top, r.right, r.bottom, S(4), theme_.cmd_hover);
    };
    auto icon_only = [&](Hit::Kind kind, const RECT& r, IconId icon, bool enabled) {
        if (enabled && hover_.kind == kind && !rect_empty(r))
            pill_bg(r, true);
        draw_icon(c, icon, (r.left + r.right) / 2 - isz / 2, cy - isz / 2, isz,
                  enabled ? theme_.cmd_icon : theme_.cmd_disabled_icon,
                  enabled ? theme_.accent : theme_.cmd_disabled_icon, &fonts_);
    };
    // Real Explorer toolbar glyphs (Segoe Fluent Icons) for Copy / Rename / Share.
    auto glyph_only = [&](Hit::Kind kind, const RECT& r, wchar_t code, bool enabled) {
        if (enabled && hover_.kind == kind && !rect_empty(r))
            pill_bg(r, true);
        const int gs = S(16);
        const int cx_btn = static_cast<int>((r.left + r.right) / 2);
        const RECT gr{ cx_btn - gs / 2, cy - gs / 2, cx_btn + gs / 2, cy + gs / 2 };
        draw_glyph(c, fonts_.glyph, code, gr, enabled ? theme_.cmd_icon : theme_.cmd_disabled_icon);
    };
    auto text_pill = [&](Hit::Kind kind, const RECT& r, IconId icon, const wchar_t* label, bool enabled,
                         bool show_chevron, bool compact_icon_only) {
        if (rect_empty(r))
            return;
        if (enabled && hover_.kind == kind)
            pill_bg(r, true);
        const int ix = compact_icon_only ? (r.left + r.right) / 2 - isz / 2 : r.left + S(kCmdPadX);
        draw_icon(c, icon, ix, cy - isz / 2, isz, enabled ? theme_.cmd_icon : theme_.cmd_disabled_icon,
                  enabled ? theme_.accent : theme_.cmd_disabled_icon, &fonts_);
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
                       RECT{ cl, cy - cs / 2, cl + cs, cy + cs / 2 }, theme_.cmd_icon);
        }
    };

    // New (+ circle, accent; disabled on This PC).
    const bool new_enabled = !this_pc;
    const bool new_active = (!menus_.empty() && menus_[0].kind == MenuKind::New) ||
                            (hover_.kind == Hit::Kind::CmdNew && new_enabled);
    if (new_active)
        pill_bg(nb, true);
    const int nix = nb.left + S(kCmdPadX);
    draw_icon(c, IconId::CmdNew, nix, cy - isz / 2, isz, new_enabled ? theme_.cmd_icon : theme_.cmd_disabled_icon,
              new_enabled ? theme_.accent : theme_.cmd_disabled_icon, &fonts_);
    const int nlx = nix + isz + S(5);
    const int nlw = static_cast<int>(text_measure(fonts_.cmd, L"New").cx);
    c.text(fonts_.cmd, L"New", RECT{ nlx, nb.top, nlx + nlw + S(2), nb.bottom }, DT_LEFT | DT_END_ELLIPSIS,
           new_enabled ? theme_.cmd_text : theme_.text_disabled);
    {
        const int cs = S(kCmdChevronSize);
        const int cl = nlx + nlw + S(kCmdChevronGap);
        draw_glyph(c, fonts_.glyph_small, glyph::ChevronDown,
                   RECT{ cl, cy - cs / 2, cl + cs, cy + cs / 2 }, theme_.cmd_icon);
    }

    icon_only(Hit::Kind::CmdCut, layout_.btn_cut, IconId::CmdCut, has_sel);
    glyph_only(Hit::Kind::CmdCopy, layout_.btn_copy, glyph::Copy, has_sel);
    icon_only(Hit::Kind::CmdPaste, layout_.btn_paste, IconId::CmdPaste, !this_pc);
    glyph_only(Hit::Kind::CmdRename, layout_.btn_rename, glyph::Rename, has_sel && sel == 1);
    glyph_only(Hit::Kind::CmdShare, layout_.btn_share, glyph::Share, has_sel);
    icon_only(Hit::Kind::CmdDelete, layout_.btn_delete, IconId::CmdDelete, has_sel);

    const int sep_top = nb.top + S(2);
    const int sep_bottom = nb.bottom - S(2);
    draw_separator_v(c, (nb.right + layout_.btn_cut.left) / 2 - S(1), sep_top, sep_bottom);

    if (layout_.show_image_actions) {
        text_pill(Hit::Kind::CmdSetBg, layout_.btn_set_bg, IconId::CmdSetBackground, L"Set as background", true,
                  false, false);
        text_pill(Hit::Kind::CmdRotateLeft, layout_.btn_rotate_left, IconId::CmdRotateLeft, L"Rotate left", true,
                  false, false);
        text_pill(Hit::Kind::CmdRotateRight, layout_.btn_rotate_right, IconId::CmdRotateRight, L"Rotate right", true,
                  false, false);
        draw_separator_v(c, (layout_.btn_rotate_right.right + layout_.btn_more.left) / 2 - S(1), sep_top, sep_bottom);
    } else if (layout_.show_zip_actions) {
        text_pill(Hit::Kind::CmdExtractAll, layout_.btn_extract_all, IconId::CmdExtractAll, L"Extract all", true,
                  false, false);
        draw_separator_v(c, (layout_.btn_extract_all.right + layout_.btn_more.left) / 2 - S(1), sep_top, sep_bottom);
    } else if (!rect_empty(layout_.btn_sort)) {
        draw_separator_v(c, (layout_.btn_delete.right + layout_.btn_sort.left) / 2 - S(1), sep_top, sep_bottom);
        const bool sort_active = (!menus_.empty() && menus_[0].kind == MenuKind::Sort);
        const bool view_active = (!menus_.empty() && menus_[0].kind == MenuKind::View);
        if (sort_active)
            pill_bg(layout_.btn_sort, true);
        if (view_active)
            pill_bg(layout_.btn_view, true);
        text_pill(Hit::Kind::CmdSort, layout_.btn_sort, IconId::CmdSort, L"Sort", true, true,
                  layout_.cmd_compact_pills);
        text_pill(Hit::Kind::CmdView, layout_.btn_view, IconId::CmdView, L"View", true, true,
                  layout_.cmd_compact_pills);
        draw_separator_v(c, (layout_.btn_view.right + layout_.btn_more.left) / 2 - S(1), sep_top, sep_bottom);
    }

    // More "..." button: three larger, clearly spaced Win11 dots centered in the button.
    {
        const RECT r = layout_.btn_more;
        const bool active = (!menus_.empty() && menus_[0].kind == MenuKind::More) || hover_.kind == Hit::Kind::CmdMore;
        if (active)
            pill_bg(r, true);
        const double scale = dpi_ / 96.0;
        const double cx = (r.left + r.right) / 2.0;
        const double dot_cy = (r.top + r.bottom) / 2.0;
        const double radius = kMoreDotDia * scale / 2.0;
        const double pitch = kMoreDotPitch * scale;
        for (int i = -1; i <= 1; ++i)
            c.fill_disc(cx + i * pitch, dot_cy, radius, theme_.cmd_icon);
    }

    // Preview toggle (right aligned).
    {
        const RECT r = layout_.btn_preview;
        const bool active = preview_pane_;
        const bool hovered = hover_.kind == Hit::Kind::CmdPreview;
        if (active)
            pill_bg(r, true);
        else if (hovered)
            pill_bg(r, true);
        const int ix = r.left + S(kCmdPadX);
        draw_icon(c, IconId::CmdPreview, ix, cy - isz / 2, isz, active ? theme_.cmd_icon : theme_.cmd_icon,
                  active ? theme_.accent : theme_.cmd_icon, &fonts_);
        const int lx = ix + isz + S(5);
        c.text(fonts_.cmd, L"Preview", RECT{ lx, r.top, r.right - S(4), r.bottom }, DT_LEFT | DT_END_ELLIPSIS,
               theme_.cmd_text);
    }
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
        // Disclosure chevron (8 px).
        if (row.show_chevron) {
            const int gs = S(12);
            const wchar_t code = (row.kind == NavRow::Kind::ThisPc && this_pc_expanded_) ? glyph::ChevronDown
                                                                                         : glyph::ChevronRight;
            draw_glyph(c, fonts_.glyph_small, code,
                       RECT{ S(10), cy - gs / 2, S(10) + gs, cy + gs / 2 }, theme_.nav_chevron);
        }
        int text_x = S(55);
        int text_r = pane_r - S(8);
        const int isz = S(16);
        switch (row.kind) {
        case NavRow::Kind::Quick:
            draw_quick_access_icon(c, row.folder_kind, S(34), cy - isz / 2, isz);
            text_r = pane_r - S(28);
            draw_icon(c, IconId::PinIcon, pane_r - S(26), cy - S(5), S(11), theme_.nav_pin, theme_.nav_pin,
                      &fonts_);
            break;
        case NavRow::Kind::Home:
            draw_user_icon(c, S(34), cy - isz / 2, isz, theme_.nav_text, theme_.accent);
            break;
        case NavRow::Kind::ThisPc:
            draw_pc_icon(c, S(34), cy - isz / 2, isz);
            break;
        case NavRow::Kind::Drive: {
            const bool is_c = !row.path.empty() && (row.path[0] == L'C' || row.path[0] == L'c');
            const int dw = S(15), dh = S(10);
            draw_drive_icon(c, S(42), cy - dh / 2 + S(1), dw, dh, is_c, theme_.drive_led);
            text_x = S(63);
            break;
        }
        case NavRow::Kind::Network: {
            draw_pc_icon(c, S(34), cy - isz / 2, isz);
            c.fill_circle(S(36), cy - S(1), S(5), theme_.accent);
            c.fill_circle(S(36), cy - S(1), S(2), theme_.chrome);
            break;
        }
        case NavRow::Kind::Recycle:
            draw_icon(c, IconId::CmdDelete, S(34), cy - isz / 2, isz, theme_.nav_text, theme_.accent, &fonts_);
            break;
        }
        if (text_r > text_x)
            c.text(fonts_.nav, row.label, RECT{ text_x, row.rect.top, text_r, row.rect.bottom },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.nav_text);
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
    } else if (v.item == 0 && sel_count == 0 && !focus_hidden && !inactive) {
        has_border = true;
        border = theme_.focus_border;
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
    c.text(fonts_.drive_title, entry.name, RECT{ tx, card.top + S(3), tr, card.top + S(19) },
           DT_LEFT | DT_END_ELLIPSIS, theme_.drive_title);

    // Capacity bar: 13 px tall at cardT+19..32 with 1 px outline, 11 px used/free fill.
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
    const int name_top = r.top + S(spec.name_top);
    c.text(fonts_.item, name, RECT{ r.left + S(6), name_top, r.right - S(6), name_top + S(spec.name_h) },
           DT_CENTER | DT_END_ELLIPSIS, theme_.item_text);
    if (spec.secondary_h > 0 && !entry.is_dir) {
        std::wstring sec = entry.type_name;
        if (sec == L"File")
            sec = core::format_size(entry.size);
        const int sec_top = r.top + S(spec.secondary_top);
        c.text(fonts_.sub, sec,
               RECT{ r.left + S(6), sec_top, r.right - S(6), sec_top + S(spec.secondary_h) },
               DT_CENTER | DT_END_ELLIPSIS, theme_.item_sub);
    }
    if (item_check_boxes_)
        draw_checkbox(c, theme_, fonts_, RECT{ r.left + S(4), r.top + S(4), r.left + S(20), r.top + S(20) },
                      selected);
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
    const int shift = item_check_boxes_ ? S(18) : 0;
    if (item_check_boxes_)
        draw_checkbox(c, theme_, fonts_,
                      RECT{ r.left + S(2), r.top + (rect_h(r) - S(14)) / 2, r.left + S(16),
                            r.top + (rect_h(r) - S(14)) / 2 + S(14) },
                      selected);
    if (list_mode) {
        const int ix = r.left + S(6) + shift;
        const int iy = r.top + (rect_h(r) - isz) / 2;
        draw_thumb_or_icon(c, entry, RECT{ ix, iy, ix + isz, iy + isz }, isz, true);
        c.text(fonts_.item, core::display_name(entry.name, entry.is_dir, show_extensions_),
               RECT{ r.left + S(30) + shift, r.top, r.right - S(8), r.bottom }, DT_LEFT | DT_END_ELLIPSIS,
               theme_.item_text);
        return;
    }

    const RECT vp = layout_.content_viewport;
    for (size_t i = 0; i < layout_.detail_cols.size(); ++i) {
        const DetailCol& col = layout_.detail_cols[i];
        const int col_x = r.left + (col.rect.left - vp.left);
        const int col_w = rect_w(col.rect);
        if (i == 0) {
            const int ix = col_x + S(8) + shift;
            const int iy = r.top + (rect_h(r) - isz) / 2;
            draw_thumb_or_icon(c, entry, RECT{ ix, iy, ix + isz, iy + isz }, isz, true);
            c.text(fonts_.item, core::display_name(entry.name, entry.is_dir, show_extensions_),
                   RECT{ col_x + S(28) + shift, r.top, col_x + col_w - S(6), r.bottom },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
            continue;
        }
        std::wstring value;
        switch (col.field) {
        case core::SortField::DateModified:
            value = core::format_filetime(entry.mtime);
            break;
        case core::SortField::Type:
            value = entry.type_name;
            break;
        case core::SortField::Size:
            value = entry.is_dir ? std::wstring() : core::format_size(entry.size);
            break;
        default:
            break;
        }
        if (value.empty())
            continue;
        const RECT cell{ col_x + (col.right_align ? S(4) : S(8)), r.top,
                         col_x + col_w - (col.right_align ? S(10) : S(6)), r.bottom };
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

    if (!content_mode) {
        // Reference Tiles cell: 250x52, 48 px icon slot at cellL+4, text x=cellL+57.
        const RECT sel{ r.left, r.top, r.right, r.bottom };
        draw_selection(c, theme_, sel, selected, hovered, multi, inactive, focus_hidden, S(2));
        const RECT icon_box{ r.left + S(4), r.top + S(2), r.left + S(4) + S(48), r.top + S(2) + S(48) };
        draw_thumb_or_icon(c, entry, icon_box, S(48), true);
        const int tx = r.left + S(kTileTextX);
        const int tr = r.right - S(4);
        const std::wstring name = core::display_name(entry.name, entry.is_dir, show_extensions_);
        if (entry.is_dir) {
            c.text(fonts_.item, name, RECT{ tx, r.top, tr, r.bottom }, DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
        } else {
            c.text(fonts_.item, name, RECT{ tx, r.top + S(5), tr, r.top + S(21) }, DT_LEFT | DT_END_ELLIPSIS,
                   theme_.item_text);
            c.text(fonts_.sub, entry.type_name, RECT{ tx, r.top + S(21), tr, r.top + S(35) },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.item_sub);
            c.text(fonts_.sub, core::format_size(entry.size), RECT{ tx, r.top + S(35), tr, r.top + S(49) },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.item_sub);
        }
        if (item_check_boxes_)
            draw_checkbox(c, theme_, fonts_, RECT{ r.left + S(4), r.top + S(4), r.left + S(20), r.top + S(20) },
                          selected);
        return;
    }

    // Content view (not captured in the reference; keeps the 48 px icon + 2-line layout).
    const RECT sel{ r.left, r.top + S(1), r.right, r.bottom - S(1) };
    draw_selection(c, theme_, sel, selected, hovered, multi, inactive, focus_hidden, S(3));
    const int isz = S(48);
    const int ix = r.left + S(10);
    const int iy = r.top + (rect_h(r) - isz) / 2;
    draw_thumb_or_icon(c, entry, RECT{ ix, iy, ix + isz, iy + isz }, isz, true);
    (void)t;
    const int tx = ix + isz + S(10);
    const int tr = r.right - S(10);
    c.text(fonts_.item, core::display_name(entry.name, entry.is_dir, show_extensions_),
           RECT{ tx, r.top + S(10), tr, r.top + S(30) }, DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
    std::wstring sub = entry.type_name;
    if (!entry.is_dir)
        sub += L" \u00B7 " + core::format_size(entry.size);
    c.text(fonts_.sub, sub, RECT{ tx, r.top + S(32), tr, r.top + S(50) }, DT_LEFT | DT_END_ELLIPSIS,
           theme_.item_sub);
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
    for (size_t i = 0; i < layout_.detail_cols.size(); ++i) {
        const DetailCol& col = layout_.detail_cols[i];
        if (hover_.kind == Hit::Kind::DetailHeader && hover_.index == static_cast<int>(i))
            c.round_fill(col.rect.left + S(2), col.rect.top + S(4), col.rect.right - S(2), col.rect.bottom - S(5),
                         S(4), theme_.hover_strong);
        const int tw = static_cast<int>(text_measure(fonts_.sub, col.label).cx);
        const int pad_l = S(8);
        const int pad_r = col.right_align ? S(10) : S(6);
        if (col.right_align) {
            c.text(fonts_.sub, col.label,
                   RECT{ col.rect.left + pad_l, col.rect.top, col.rect.right - pad_r, col.rect.bottom },
                   DT_RIGHT | DT_END_ELLIPSIS, theme_.text_secondary);
            if (t.sort == col.field) {
                const int cx = col.rect.right - pad_r - tw - S(18);
                draw_glyph(c, fonts_.glyph_small,
                           t.dir == core::SortDirection::Ascending ? glyph::ChevronUp : glyph::ChevronDown,
                           RECT{ cx, col.rect.top, cx + S(14), col.rect.bottom }, theme_.text_secondary);
            }
        } else {
            c.text(fonts_.sub, col.label,
                   RECT{ col.rect.left + pad_l, col.rect.top, col.rect.right - pad_r, col.rect.bottom },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.text_secondary);
            if (t.sort == col.field) {
                const int cx = col.rect.left + pad_l + tw + S(4);
                draw_glyph(c, fonts_.glyph_small,
                           t.dir == core::SortDirection::Ascending ? glyph::ChevronUp : glyph::ChevronDown,
                           RECT{ cx, col.rect.top, cx + S(14), col.rect.bottom }, theme_.text_secondary);
            }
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
    const bool grid = is_grid_view(t.view);
    const bool tiles = t.view == core::ViewMode::Tiles;
    const bool content_mode = t.view == core::ViewMode::Content;
    const int header_h = S(kDetailsHeaderH);

    // Content + pane background (white in light theme, dark gray in dark theme).
    c.fill_rect(layout_.content.left, layout_.content.top, layout_.content.right, layout_.content.bottom,
                theme_.content);

    for (const auto& local : visuals_) {
        Visual v = local;
        v.rect = { vp.left + local.rect.left, vp.top + local.rect.top - t.scroll_y,
                   vp.left + local.rect.right, vp.top + local.rect.bottom - t.scroll_y };
        int vis_top = vp.top;
        if (details)
            vis_top = vp.top + header_h;
        if (v.rect.bottom <= vis_top || v.rect.top >= vp.bottom)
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
        if (this_pc)
            paint_this_pc(c, t, v, e, selected, hovered);
        else if (grid)
            paint_grid_item(c, t, v, e, selected, hovered);
        else if (details || list)
            paint_row_item(c, t, v, e, selected, hovered, list);
        else if (tiles || content_mode)
            paint_tile_item(c, t, v, e, selected, hovered, content_mode);
    }

    // "Devices and drives" group header (steel blue, 15 px regular) with chevron.
    if (this_pc && t.search.empty()) {
        const int cs = S(12);
        draw_glyph(c, fonts_.glyph_small, glyph::ChevronDown,
                   RECT{ vp.left - S(10), vp.top + S(2), vp.left - S(10) + cs, vp.top + S(2) + cs },
                   theme_.text_secondary);
        c.text(fonts_.group, L"Devices and drives",
               RECT{ vp.left + S(16), vp.top, vp.right - S(8), vp.top + S(24) },
               DT_LEFT | DT_END_ELLIPSIS, theme_.group_header);
    }
    if (details)
        paint_details_header(c);

    const bool empty = !t.loading && t.arrangement.items.empty();
    if (empty || t.loading) {
        std::wstring msg;
        if (t.loading) {
            msg = L"Loading\u2026";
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
        const bool hot = pt_in(layout_.scrollbar_track, mouse_.x, mouse_.y);
        c.round_fill(layout_.scrollbar_thumb.left, layout_.scrollbar_thumb.top, layout_.scrollbar_thumb.right,
                     layout_.scrollbar_thumb.bottom, S(3), hot ? theme_.scrollbar_hover : theme_.scrollbar);
    }

    if (preview_pane_ || details_pane_)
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
    c.fill_rect(pane.left - S(1), pane.top, pane.left, pane.bottom, theme_.pane_divider);
    const RECT area{ pane.left + S(16), pane.top + S(16), pane.right - S(16), pane.bottom - S(14) };
    if (preview_pane_)
        paint_preview(c, area);
    else
        paint_details_pane(c, area);
}

void ExplorerApp::paint_preview(Canvas& c, const RECT& area)
{
    const auto entries = selected_entries();
    const RECT pane = layout_.pane;
    RECT center_rect{ pane.left + S(12), pane.top + rect_h(pane) / 2 - S(10), pane.right - S(12),
                      pane.top + rect_h(pane) / 2 + S(10) };
    auto centered_msg = [&](const wchar_t* text) {
        c.text(fonts_.sub, text, center_rect, DT_CENTER | DT_END_ELLIPSIS, theme_.text_secondary);
    };

    if (entries.empty()) {
        centered_msg(L"Select a file to preview.");
        return;
    }
    if (entries.size() > 1) {
        centered_msg(L"No preview available.");
        return;
    }
    const core::FileEntry& e = *entries[0];
    if (e.is_image && !e.is_dir) {
        const int aw = rect_w(area);
        const int ah = rect_h(area);
        const int px = std::min(aw, ah);
        if (const core::ThumbResult* th = thumb_for(e, px)) {
            const int tw = std::min(th->w, aw);
            const int thh = std::min(th->h, ah);
            if (tw > 0 && thh > 0) {
                const int x = area.left + (aw - tw) / 2;
                const int y = area.top + (ah - thh) / 2 - S(14);
                c.blend_premul(x, std::max(static_cast<int>(area.top), y), tw, thh, th->bgra.data(), th->w * 4);
                return;
            }
        }
        centered_msg(L"Loading preview\u2026");
        return;
    }
    if (core::is_audio_file(e.name) && !e.is_dir) {
        const int aw = rect_w(area);
        const int ah = rect_h(area);
        const int px = std::min(aw, ah);
        if (const core::ThumbResult* th = thumb_for(e, px)) {
            const int tw = std::min(th->w, aw);
            const int thh = std::min(th->h, ah);
            if (tw > 0 && thh > 0) {
                const int x = area.left + (aw - tw) / 2;
                const int y = area.top + (ah - thh) / 2 - S(14);
                const int rad = std::min({ S(4), tw / 4, thh / 4 });
                if (rad > 0)
                    c.blend_premul_rounded(x, std::max(static_cast<int>(area.top), y), tw, thh, th->bgra.data(),
                                           th->w * 4, rad);
                else
                    c.blend_premul(x, std::max(static_cast<int>(area.top), y), tw, thh, th->bgra.data(), th->w * 4);
                return;
            }
        }
        const bool resolved = thumb_cache_.count(core::thumb_cache_key(e.path, e.mtime, px)) != 0;
        centered_msg(resolved ? L"No preview available." : L"Loading preview\u2026");
        return;
    }
    if (e.is_text && !e.is_dir) {
        c.text(fonts_.display, core::display_name(e.name, false, show_extensions_),
               RECT{ area.left, area.top, area.right, area.top + S(24) }, DT_LEFT | DT_END_ELLIPSIS, theme_.item_text);
        std::wstring meta = e.type_name;
        if (e.size > 0)
            meta += L" \u00B7 " + core::format_size(e.size);
        c.text(fonts_.sub, meta, RECT{ area.left, area.top + S(24), area.right, area.top + S(42) },
               DT_LEFT | DT_END_ELLIPSIS, theme_.item_sub);
        const int line_h = S(18);
        const int y0 = area.top + S(54);
        const int max_lines = std::max(1, rect_h(area) - (y0 - static_cast<int>(area.top))) / std::max(1, line_h);
        const std::wstring& body_text = tab().preview_text;
        if (body_text.empty()) {
            c.text(fonts_.body, L"(Empty file)", RECT{ area.left, y0, area.right, y0 + line_h },
                   DT_LEFT | DT_END_ELLIPSIS, theme_.text_tertiary);
            return;
        }
        const auto lines = wrap_text(c, fonts_.body, body_text, rect_w(area), max_lines);
        int y = y0;
        for (const auto& line : lines) {
            c.text(fonts_.body, line, RECT{ area.left, y, area.right, y + line_h }, DT_LEFT | DT_END_ELLIPSIS,
                   theme_.text);
            y += line_h;
        }
        return;
    }
    centered_msg(L"No preview available.");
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

    // Right view toggles: details/summary list mode + Preview pane toggle (pressed when open).
    auto toggle = [&](const RECT& r, IconId icon, bool active, bool hovered) {
        if (active || hovered)
            c.round_fill(r.left + S(2), r.top + S(2), r.right - S(2), r.bottom - S(2), S(4), theme_.cmd_hover);
        const int isz = S(16);
        draw_icon(c, icon, (r.left + r.right) / 2 - isz / 2, (r.top + r.bottom) / 2 - isz / 2, isz,
                  active ? theme_.text : theme_.cmd_icon, active ? theme_.accent : theme_.cmd_icon, &fonts_);
    };
    toggle(layout_.status_details_toggle, IconId::StatusList, tab().view == core::ViewMode::Details,
           hover_.kind == Hit::Kind::StatusDetails);
    toggle(layout_.status_preview_toggle, IconId::StatusPreview, preview_pane_,
           hover_.kind == Hit::Kind::StatusPreview);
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
    c.text(fonts_.item, rename_text_, tr, DT_LEFT | DT_END_ELLIPSIS, theme_.text);
    const int tw = static_cast<int>(text_measure(fonts_.item, rename_text_).cx);
    const int avail = rect_w(tr);
    const int caret_x = tr.left + std::min(std::max(0, tw + S(1)), std::max(0, avail - S(1)));
    if (rename_text_.empty() || tw <= avail)
        c.fill_rect(caret_x, edit.top + S(5), caret_x + std::max(1, S(1)), edit.bottom - S(5), theme_.text);
}

void ExplorerApp::draw_menu(Canvas& c, const Menu& menu, bool submenu)
{
    const double e = menu_open_progress(menu);
    if (e >= 0.999) {
        draw_menu_content(c, menu, submenu);
        return;
    }
    // Render the settled popup into a layer, pre-filled with the destination backdrop, then
    // alpha-blend/scale/slide it for this frame (no flicker, no opaque corner ghosting).
    const RECT r = menu.rect;
    const int pad = S(9);
    const int layer_l = r.left - pad;
    const int layer_t = r.top - pad;
    const int layer_w = rect_w(r) + pad * 2;
    const int layer_h = rect_h(r) + pad * 2;
    if (layer_w <= 0 || layer_h <= 0)
        return;
    Canvas layer;
    if (!layer.begin(c.dc(), layer_w, layer_h, theme_.menu_bg, dpi_, layer_l, layer_t)) {
        draw_menu_content(c, menu, submenu);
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
    draw_menu_content(layer, menu, submenu);
    const int alpha = std::clamp(static_cast<int>(std::lround(e * 255.0)), 0, 255);
    layer.blend_over(c, dst_l, dst_t, dst_w, dst_h, alpha);
}

void ExplorerApp::draw_menu_content(Canvas& c, const Menu& menu, bool submenu)
{
    const RECT r = menu.rect;
    const MenuStyle st = menu_style(menu.kind);
    const int radius = S(kMenuRadius);
    const int border = std::max(1, S(1));  // 1 px logical hairline outline (native Win11 flyout)
    // Soft subtle elevation shadow (small 3-step halo, no heavy double ring).
    c.round_fill(r.left - S(4), r.top - S(1), r.right + S(4), r.bottom + S(5), S(kMenuRadius + 3),
                 theme_.menu_shadow_far);
    c.round_fill(r.left - S(2), r.top, r.right + S(2), r.bottom + S(3), S(kMenuRadius + 2),
                 theme_.menu_shadow_outer);
    c.round_fill(r.left - S(1), r.top + S(1), r.right + S(1), r.bottom + S(2), S(kMenuRadius + 1),
                 theme_.menu_shadow_inner);
    // Hairline subtle border + flat near-white (light) / dark native surface.
    c.round_fill(r.left, r.top, r.right, r.bottom, radius, theme_.menu_border);
    c.round_fill_vertical(r.left + border, r.top + border, r.right - border, r.bottom - border,
                          std::max(0, radius - border), theme_.menu_bg_top, theme_.menu_bg_bottom);

    // Rows are clipped to the panel; when the menu is taller than the usable area it scrolls
    // and shows small chevrons at the clipped edge.
    const RECT clip{ r.left, r.top + border, r.right, r.bottom - border };
    if (menu.scrollable) {
        const int arrow_w = S(24);
        const int ax = (r.left + r.right) / 2 - arrow_w / 2;
        if (menu.scroll > 0) {
            const RECT up{ ax, r.top + border + S(1), ax + arrow_w, r.top + border + S(17) };
            draw_glyph(c, fonts_.glyph_small, glyph::ChevronUp, up, theme_.menu_chevron);
        }
        if (menu.scroll + rect_h(r) < menu.content_h) {
            const RECT down{ ax, r.bottom - border - S(17), ax + arrow_w, r.bottom - border - S(1) };
            draw_glyph(c, fonts_.glyph_small, glyph::ChevronDown, down, theme_.menu_chevron);
        }
    }

    for (size_t i = 0; i < menu.items.size(); ++i) {
        const MenuItem& it = menu.items[i];
        if (it.rect.top < clip.top || it.rect.bottom > clip.bottom)
            continue;  // partially scrolled-out rows are not painted
        if (it.kind == MenuItem::Kind::Separator) {
            const int mid = (it.rect.top + it.rect.bottom) / 2;
            const int inset = st.full_sep ? S(4) : S(st.sep_inset);
            c.fill_rect(it.rect.left + inset, mid, it.rect.right - inset, mid + std::max(1, S(1)), theme_.menu_sep);
            continue;
        }
        const bool current = ((submenu && hover_.kind == Hit::Kind::SubMenuItem) ||
                              (!submenu && hover_.kind == Hit::Kind::MenuItem)) &&
                             hover_.index == static_cast<int>(i);
        // The parent row that owns the open submenu stays highlighted while the submenu is up.
        const bool parent_active = !submenu && menus_.size() > 1 && menus_[1].parent_row == static_cast<int>(i);
        const bool hovered = it.enabled && (current || parent_active);
        const int hy = S(st.row_h >= 30 ? 3 : 2);
        if (hovered)
            c.round_fill(it.rect.left + S(4), it.rect.top + hy, it.rect.right - S(4), it.rect.bottom - hy, S(4),
                         theme_.menu_hover);
        const int cy = (it.rect.top + it.rect.bottom) / 2;
        const COLORREF text_col = it.enabled ? theme_.menu_text : theme_.menu_disabled;
        const COLORREF accent_col = it.enabled ? theme_.accent : theme_.menu_disabled;

        if (st.mark_x > 0 && it.checked) {
            const int cx = it.rect.left + S(st.mark_x);
            if (it.radio) {
                c.fill_circle(cx, cy, std::max(2, S(3)), it.enabled ? theme_.menu_bullet : theme_.menu_disabled);
            } else {
                const int cs = S(12);
                draw_icon(c, IconId::CheckMark, cx - cs / 2, cy - cs / 2, cs,
                          it.enabled ? theme_.menu_check : theme_.menu_disabled, accent_col, &fonts_);
            }
        }
        if (st.icons && it.icon != IconId::None) {
            const int isz = S(st.icon_size);
            const int ix = it.rect.left + S(st.icon_x) - isz / 2;
            draw_icon(c, it.icon, ix, cy - isz / 2, isz, text_col, accent_col, &fonts_);
        }
        const int label_l = it.rect.left + S(st.text_x);
        const int short_r = it.rect.right - S(it.submenu != MenuKind::None ? st.chevron_right + 10 : 12);
        int label_r = short_r;
        if (!it.shortcut.empty()) {
            const int sw = static_cast<int>(text_measure(fonts_.menu, it.shortcut).cx);
            c.text(fonts_.menu, it.shortcut, RECT{ label_l, it.rect.top, short_r, it.rect.bottom },
                   DT_RIGHT | DT_END_ELLIPSIS, theme_.menu_shortcut);
            label_r = std::max(label_l, short_r - sw - S(16));
        }
        UiFont f = fonts_.menu;
        if (it.bold)
            f.weight = 600;
        c.text(f, it.label, RECT{ label_l, it.rect.top, label_r, it.rect.bottom }, DT_LEFT | DT_END_ELLIPSIS, text_col);
        if (it.submenu != MenuKind::None) {
            // Win11 submenu chevron: context flyouts use a thin ~8 px accent-colored stroke
            // 18 px from the right edge; classic menus keep the ~10 px neutral chevron.
            const int ccx = it.rect.right - S(st.chevron_right);
            const int half_h = S(st.accent_chevron ? 4 : 5);
            const int half_w = S(2);
            const int stroke = st.accent_chevron
                                   ? std::max(1, S(1))
                                   : std::max(1, static_cast<int>(std::lround(1.5 * dpi_ / 96.0)));
            const COLORREF chev_col = !it.enabled ? theme_.menu_disabled
                                                  : (st.accent_chevron ? theme_.accent : theme_.menu_chevron);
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
        draw_menu(c, m, i > 0);
    }
}

void ExplorerApp::paint_dialog(Canvas& c)
{
    if (!confirm_active_)
        return;
    const RECT r = layout_.dialog_rect;
    if (rect_empty(r))
        return;
    const int radius = S(kDialogRadius);
    // Soft Win11 task-dialog elevation + rounded surface with hairline border.
    c.round_fill(r.left - S(4), r.top + S(1), r.right + S(4), r.bottom + S(8), S(radius + 4), theme_.menu_shadow_outer);
    c.round_fill(r.left - S(2), r.top + S(1), r.right + S(2), r.bottom + S(4), S(radius + 2), theme_.menu_shadow_inner);
    c.boxed(r.left, r.top, r.right, r.bottom, radius, theme_.dialog_bg, theme_.dialog_border);

    // Title row: "Delete File" / "Delete Folder" / "Delete Multiple Items" + close X.
    const RECT title_r{ r.left + S(20), r.top + S(10), layout_.dialog_close.left - S(8), r.top + S(40) };
    c.text(fonts_.body_strong, confirm_title_, title_r, DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
    if (!rect_empty(layout_.dialog_close)) {
        if (hover_.kind == Hit::Kind::DialogClose)
            c.round_fill(layout_.dialog_close.left, layout_.dialog_close.top, layout_.dialog_close.right,
                         layout_.dialog_close.bottom, S(4), theme_.cmd_hover);
        draw_glyph(c, fonts_.glyph_small, glyph::Cancel, layout_.dialog_close, theme_.menu_text);
    }

    // Question row: 32 px Recycle Bin (or warning) icon + are-you-sure message.
    const int pad = S(kDialogPad);
    const int top_icon = S(32);
    const int icon_x = r.left + pad;
    const int icon_y = r.top + S(50);
    draw_icon(c, confirm_permanent_ ? IconId::DialogWarning : IconId::DialogRecycle, icon_x, icon_y, top_icon,
              theme_.menu_text, theme_.accent, &fonts_);
    const int msg_x = icon_x + top_icon + S(14);
    const int msg_w = std::max(S(120), static_cast<int>(r.right - S(pad) - msg_x));
    const auto msg_lines = wrap_text(c, fonts_.item, confirm_message_, msg_w, 3);
    const int msg_line_h = S(20);
    int msg_y = r.top + S(52);
    for (const auto& line : msg_lines) {
        c.text(fonts_.item, line, RECT{ msg_x, msg_y, r.right - pad, msg_y + msg_line_h },
               DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
        msg_y += msg_line_h;
    }
    const int top_bottom = std::max(icon_y + top_icon, msg_y);

    // Item body: 48 px icon + name (up to two ellipsized lines) + type/size metadata lines.
    const int body_top = top_bottom + S(14);
    const int body_icon = S(48);
    const int body_icon_x = r.left + pad + S(2);
    if (confirm_has_entry_)
        draw_item_icon(c, confirm_icon_entry_, body_icon_x, body_top, body_icon);
    const int name_x = body_icon_x + body_icon + S(14);
    const int name_w = std::max(S(100), static_cast<int>(r.right - S(pad) - name_x));
    const auto name_lines = wrap_text(c, fonts_.body_strong, confirm_name_, name_w, 2);
    const int name_line_h = S(18);
    int name_y = body_top - S(2);
    for (const auto& line : name_lines) {
        c.text(fonts_.body_strong, line, RECT{ name_x, name_y, r.right - pad, name_y + name_line_h },
               DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
        name_y += name_line_h;
    }
    int detail_y = std::max(name_y, body_top + S(20));
    const int detail_line_h = S(18);
    if (!confirm_type_line_.empty()) {
        c.text(fonts_.sub, confirm_type_line_, RECT{ name_x, detail_y, r.right - pad, detail_y + detail_line_h },
               DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_secondary);
        detail_y += detail_line_h;
    }
    if (!confirm_size_line_.empty()) {
        c.text(fonts_.sub, confirm_size_line_, RECT{ name_x, detail_y, r.right - pad, detail_y + detail_line_h },
               DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_secondary);
    }

    // Win11 bottom-right buttons: Yes (default, accent outline, left) and No (right).
    auto draw_button = [&](const RECT& b, const wchar_t* label, bool focused, bool default_btn, bool hovered) {
        if (rect_empty(b))
            return;
        COLORREF fill = theme_.dialog_bg;
        if (default_btn)
            fill = blend_color(theme_.accent, theme_.dialog_bg, focused ? 0.86 : 0.93);
        if (hovered)
            fill = default_btn ? blend_color(theme_.accent, theme_.dialog_bg, 0.80) : theme_.cmd_hover;
        const COLORREF edge = default_btn ? theme_.accent : theme_.dialog_border;
        c.boxed(b.left, b.top, b.right, b.bottom, S(6), fill, edge);
        if (focused) {
            const int th = std::max(1, S(2));
            c.ring(b.left, b.top, b.right, b.bottom, S(6), th, theme_.accent, fill);
        }
        c.text(fonts_.body_strong, label, b, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX,
               theme_.menu_text);
    };
    draw_button(layout_.dialog_delete, L"Yes", dialog_focus_ == 0, true, hover_.kind == Hit::Kind::DialogDelete);
    draw_button(layout_.dialog_cancel, L"No", dialog_focus_ == 1, false, hover_.kind == Hit::Kind::DialogCancel);
}

void ExplorerApp::paint_settings(Canvas& c)
{
    if (!settings_active_)
        return;
    const RECT r = layout_.settings_rect;
    if (rect_empty(r))
        return;
    // Soft shadow + Win11 dialog surface (same local treatment as the delete dialog).
    c.round_fill(r.left - S(4), r.top, r.right + S(4), r.bottom + S(8), S(13), theme_.menu_shadow_outer);
    c.round_fill(r.left - S(2), r.top + S(1), r.right + S(2), r.bottom + S(5), S(11), theme_.menu_shadow_inner);
    c.boxed(r.left, r.top, r.right, r.bottom, S(kSettingsRadius), theme_.dialog_bg, theme_.dialog_border);

    const int l = r.left;
    const int t = r.top;

    // Header: title + close button.
    c.text(fonts_.heading, L"Settings",
           RECT{ l + S(kSettingsPad), t + S(14), layout_.settings_close.left - S(8), t + S(48) },
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
    if (!rect_empty(layout_.settings_close)) {
        if (hover_.kind == Hit::Kind::SettingsClose)
            c.round_fill(layout_.settings_close.left, layout_.settings_close.top, layout_.settings_close.right,
                         layout_.settings_close.bottom, S(4), theme_.cmd_hover);
        draw_glyph(c, fonts_.glyph_small, glyph::Cancel, layout_.settings_close, theme_.menu_text);
    }

    // App identity: folder tile + name/version/tagline.
    const RECT tile{ l + S(kSettingsPad), t + S(58), l + S(kSettingsPad) + S(40), t + S(58) + S(40) };
    c.round_fill(tile.left, tile.top, tile.right, tile.bottom, S(8),
                 blend_color(theme_.accent, theme_.dialog_bg, 0.82));
    draw_icon(c, IconId::NewFolder, tile.left + S(9), tile.top + S(9), S(22), theme_.accent, theme_.accent,
              &fonts_);
    const int text_l = tile.right + S(12);
    c.text(fonts_.display, L"LightExplorer", RECT{ text_l, t + S(54), r.right - S(kSettingsPad), t + S(76) },
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
    c.text(fonts_.small, L"Version " LIGHTEXPLORER_VERSION_WIDE,
           RECT{ text_l, t + S(78), r.right - S(kSettingsPad), t + S(94) },
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_secondary);
    c.text(fonts_.small, L"Native Windows 11 file manager",
           RECT{ text_l, t + S(94), r.right - S(kSettingsPad), t + S(110) },
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_secondary);

    // GitHub link (clickable/focusable).
    const RECT link = layout_.settings_link;
    const bool link_hot = hover_.kind == Hit::Kind::SettingsLink || settings_focus_ == 1;
    if (hover_.kind == Hit::Kind::SettingsLink && !rect_empty(link))
        c.round_fill(link.left - S(4), link.top, link.right + S(4), link.bottom, S(4),
                     blend_color(theme_.accent, theme_.dialog_bg, 0.9));
    c.text(fonts_.body, L"github.com/LightSuite/LightExplorer", link,
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.accent);
    if (link_hot && !rect_empty(link)) {
        const int tw = static_cast<int>(text_measure(fonts_.body, L"github.com/LightSuite/LightExplorer").cx);
        c.fill_rect(link.left, link.bottom - S(6), std::min(static_cast<int>(link.right), static_cast<int>(link.left) + tw),
                    link.bottom - S(5), theme_.accent);
    }
    if (settings_focus_ == 1 && !rect_empty(link))
        stroke_rect(c, RECT{ link.left - S(3), link.top - S(1), link.right + S(3), link.bottom + S(1) },
                    std::max(1, S(1)), theme_.focus_border);

    // Updates card.
    const RECT card = layout_.settings_card;
    if (rect_empty(card))
        return;
    c.boxed(card.left, card.top, card.right, card.bottom, S(6), theme_.card, theme_.card_border);
    const int inner_l = card.left + S(kSettingsCardPad);
    const int inner_r = card.right - S(kSettingsCardPad);
    c.text(fonts_.body_strong, L"Updates", RECT{ inner_l, card.top + S(12), inner_r, card.top + S(34) },
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, theme_.menu_text);
    std::wstring status = update_status_;
    if (status.empty())
        status = platform_.is_dev()
                     ? L"Updates are disabled in DEV sandbox."
                     : L"Current version v" LIGHTEXPLORER_VERSION_WIDE
                       L". Check GitHub for the latest release.";
    const COLORREF status_color =
        update_state_ == UpdateUiState::Error ? theme_.caption_close_hover : theme_.text_secondary;
    const auto lines = wrap_text(c, fonts_.body, status, std::max(S(80), inner_r - inner_l), 2);
    int sy = card.top + S(36);
    for (const auto& line : lines) {
        c.text(fonts_.body, line, RECT{ inner_l, sy, inner_r, sy + S(20) },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, status_color);
        sy += S(20);
    }
    const bool show_progress = update_state_ == UpdateUiState::Downloading ||
                               update_state_ == UpdateUiState::Installing ||
                               update_state_ == UpdateUiState::Installed;
    const RECT track = layout_.settings_progress;
    if (show_progress && !rect_empty(track)) {
        c.round_fill(track.left, track.top, track.right, track.bottom, S(3), theme_.drive_track);
        const int pct = update_state_ == UpdateUiState::Downloading ? std::clamp(update_progress_, 0, 100) : 100;
        const int full = static_cast<int>(track.right - track.left);
        const int fill_w = static_cast<int>(static_cast<long long>(full) * pct / 100);
        if (fill_w > 0)
            c.round_fill(track.left, track.top, track.left + std::max(S(6), fill_w), track.bottom, S(3),
                         theme_.accent);
    }
    const std::wstring note =
        L"Updates come from GitHub Releases, are verified with SHA-256 and installed per user without "
        L"administrator rights. LightExplorer restarts after installing. No telemetry; updates are only "
        L"fetched when you ask.";
    const auto note_lines = wrap_text(c, fonts_.small, note, std::max(S(80), inner_r - inner_l), 3);
    int ny = card.top + S(104);
    for (const auto& line : note_lines) {
        c.text(fonts_.small, line, RECT{ inner_l, ny, inner_r, ny + S(18) },
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_secondary);
        ny += S(18);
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
            c.text(fonts_.body_strong, label, btn,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.on_accent);
        } else {
            c.boxed(btn.left, btn.top, btn.right, btn.bottom, S(4), theme_.field_fill, theme_.card_border);
            c.text(fonts_.body_strong, label, btn,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.text_disabled);
        }
        if (settings_focus_ == 0 && enabled) {
            stroke_rect(c, RECT{ btn.left - S(3), btn.top - S(3), btn.right + S(3), btn.bottom + S(3) },
                        std::max(1, S(2)), theme_.focus_border);
        }
    }
    if (settings_cancel_visible()) {
        const RECT cb = layout_.settings_cancel;
        if (!rect_empty(cb)) {
            const COLORREF fill = hover_.kind == Hit::Kind::SettingsCancel ? theme_.cmd_hover : theme_.card;
            c.boxed(cb.left, cb.top, cb.right, cb.bottom, S(4), fill, theme_.dialog_border);
            c.text(fonts_.body_strong, L"Cancel", cb,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX, theme_.menu_text);
            if (settings_focus_ == 2)
                stroke_rect(c, RECT{ cb.left - S(3), cb.top - S(3), cb.right + S(3), cb.bottom + S(3) },
                            std::max(1, S(2)), theme_.focus_border);
        }
    }
}

}  // namespace ui
