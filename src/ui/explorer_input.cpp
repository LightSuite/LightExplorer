#include "explorer_app.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cwctype>

#include "core/update.h"
#include "metrics.h"

namespace ui {

using namespace metrics;

namespace {

bool pt_in(const RECT& r, int x, int y)
{
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

bool rect_has_area(const RECT& r)
{
    return r.right > r.left && r.bottom > r.top;
}

bool same_hit(const Hit& a, const Hit& b)
{
    return a.kind == b.kind && a.index == b.index && a.level == b.level;
}

}  // namespace

RECT ExplorerApp::rename_edit_rect() const
{
    const Visual* v = visual_for(rename_target_index());
    if (!v || tabs_.empty())
        return RECT{};
    const TabState& t = tab();
    const RECT vp = layout_.content_viewport;
    RECT abs{ static_cast<int>(vp.left + v->rect.left), static_cast<int>(vp.top + v->rect.top) - t.scroll_y,
              static_cast<int>(vp.left + v->rect.right), static_cast<int>(vp.top + v->rect.bottom) - t.scroll_y };
    if (t.view == core::ViewMode::Content) {
        const int shift = item_check_boxes_ ? S(kItemCheckboxShift) : 0;
        const int l = abs.left + S(kContentSeparatorInset) + S(kContentIcon) + S(12) + shift;
        const int r = std::max(l + S(80), static_cast<int>(abs.right) - S(12));
        const int top = abs.top + S(6);
        return RECT{ l, top, r, top + S(26) };
    }
    const bool this_pc = core::is_this_pc(t.path);
    if (this_pc || t.view == core::ViewMode::Details || t.view == core::ViewMode::List) {
        const int l = abs.left + S(30);
        const int r = std::min(static_cast<int>(abs.right) - S(6), l + S(340));
        const int mid = (abs.top + abs.bottom) / 2;
        const int h = S(24);
        return RECT{ l, mid - h / 2, std::max(l + S(80), r), mid + (h - h / 2) };
    }
    if (t.view == core::ViewMode::Tiles) {
        const int l = abs.left + S(kTileTextX);
        const int r = std::max(l + S(80), static_cast<int>(abs.right) - S(4));
        return RECT{ l, abs.top + S(2), r, abs.top + S(24) };
    }
    if (is_grid_view(t.view)) {
        const GridSpec spec = grid_spec(t.view);
        const int l = abs.left + S(4);
        const int r = static_cast<int>(abs.right) - S(4);
        const int top = abs.top + S(spec.name_top) - S(2);
        return RECT{ l, top, std::max(l + S(60), r), top + S(24) };
    }
    const int l = abs.left + S(64);
    const int r = std::max(l + S(80), static_cast<int>(abs.right) - S(8));
    const int mid = abs.top + S(28);
    return RECT{ l, mid - S(13), r, mid + S(13) };
}

Hit ExplorerApp::hit_test(int x, int y) const
{
    // Caption buttons are real window chrome: always reachable even over in-window overlays
    // (settings/columns dialogs, picker modals, open menus). Missing this made X/min/max
    // intermittently look dead while a popup or dialog was open.
    if (x >= 0 && y >= 0 && x < client_w_ && y < client_h_) {
        if (pt_in(layout_.caption_close, x, y)) return Hit{ Hit::Kind::CaptionClose, -1 };
        if (pt_in(layout_.caption_max, x, y)) return Hit{ Hit::Kind::CaptionMax, -1 };
        if (pt_in(layout_.caption_min, x, y)) return Hit{ Hit::Kind::CaptionMin, -1 };
    }
    if (picker_mode_ != 0 && picker_overwrite_active_) {
        if (pt_in(layout_.picker_overwrite_yes, x, y))
            return Hit{ Hit::Kind::PickerOverwriteYes, -1 };
        if (pt_in(layout_.picker_overwrite_no, x, y))
            return Hit{ Hit::Kind::PickerOverwriteNo, -1 };
        return Hit{};
    }
    if (picker_mode_ != 0 && picker_help_active_) {
        if (pt_in(layout_.picker_help_close, x, y))
            return Hit{ Hit::Kind::PickerHelpClose, -1 };
        return Hit{};
    }
    if (folder_options_active_) {
        if (pt_in(layout_.fo_tab_general, x, y))
            return Hit{ Hit::Kind::FolderOptionsTab, 0 };
        if (pt_in(layout_.fo_tab_view, x, y))
            return Hit{ Hit::Kind::FolderOptionsTab, 1 };
        auto option_at = [&](FolderOption id) {
            const RECT& r = layout_.fo_option_rects[static_cast<size_t>(id)];
            return pt_in(r, x, y) ? true : false;
        };
        if (folder_options_tab_ == 0) {
            if (option_at(FolderOption::OpenSameWindow))
                return Hit{ Hit::Kind::FolderOptionsRow, static_cast<int>(FolderOption::OpenSameWindow) };
            if (option_at(FolderOption::OpenNewWindow))
                return Hit{ Hit::Kind::FolderOptionsRow, static_cast<int>(FolderOption::OpenNewWindow) };
            if (option_at(FolderOption::SingleClick))
                return Hit{ Hit::Kind::FolderOptionsRow, static_cast<int>(FolderOption::SingleClick) };
            if (option_at(FolderOption::DoubleClick))
                return Hit{ Hit::Kind::FolderOptionsRow, static_cast<int>(FolderOption::DoubleClick) };
        } else {
            static const FolderOption kViewOptions[] = {
                FolderOption::AlwaysShowIcons, FolderOption::CompactView,  FolderOption::ShowHidden,
                FolderOption::DontShowHidden,  FolderOption::HideExtensions, FolderOption::HideOsFiles,
                FolderOption::ItemCheckBoxes,  FolderOption::FullPathTitle,
            };
            for (FolderOption id : kViewOptions)
                if (option_at(id))
                    return Hit{ Hit::Kind::FolderOptionsRow, static_cast<int>(id) };
        }
        if (folder_options_tab_ == 0 && rect_has_area(layout_.fo_import_pins) &&
            pt_in(layout_.fo_import_pins, x, y))
            return Hit{ Hit::Kind::FolderOptionsImportPins, -1 };
        if (folder_options_tab_ == 0 && rect_has_area(layout_.fo_restore_quick) &&
            pt_in(layout_.fo_restore_quick, x, y))
            return Hit{ Hit::Kind::FolderOptionsRestoreQuick, -1 };
        if (pt_in(layout_.fo_restore, x, y))
            return Hit{ Hit::Kind::FolderOptionsRestore, -1 };
        if (pt_in(layout_.fo_ok, x, y))
            return Hit{ Hit::Kind::FolderOptionsOk, -1 };
        if (folder_options_dirty() && pt_in(layout_.fo_apply, x, y))
            return Hit{ Hit::Kind::FolderOptionsApply, -1 };
        if (pt_in(layout_.fo_cancel, x, y))
            return Hit{ Hit::Kind::FolderOptionsCancel, -1 };
        return Hit{};
    }
    if (settings_active_) {
        if (pt_in(layout_.settings_close, x, y))
            return Hit{ Hit::Kind::SettingsClose, -1 };
        if (update_state_ == UpdateUiState::Downloading && pt_in(layout_.settings_cancel, x, y))
            return Hit{ Hit::Kind::SettingsCancel, -1 };
        if (settings_update_enabled() && pt_in(layout_.settings_update, x, y))
            return Hit{ Hit::Kind::SettingsUpdate, -1 };
        if (pt_in(layout_.settings_link, x, y))
            return Hit{ Hit::Kind::SettingsLink, -1 };
        for (int i = 0; i < 3; ++i) {
            if (settings_toggle_enabled(i) && pt_in(layout_.settings_toggle_rows[i], x, y))
                return Hit{ Hit::Kind::SettingsToggle, i };
        }
        for (int i = 0; i < 4; ++i) {
            if (pt_in(layout_.settings_font_buttons[i], x, y))
                return Hit{ Hit::Kind::SettingsFontSize, i };
        }
        return Hit{};
    }
    if (columns_dialog_active_) {
        if (pt_in(layout_.col_dialog_ok, x, y))
            return Hit{ Hit::Kind::ColumnDialogOk, -1 };
        if (pt_in(layout_.col_dialog_cancel, x, y))
            return Hit{ Hit::Kind::ColumnDialogCancel, -1 };
        for (size_t i = 0; i < layout_.col_dialog_rows.size(); ++i)
            if (pt_in(layout_.col_dialog_rows[i], x, y))
                return Hit{ Hit::Kind::ColumnDialogRow, static_cast<int>(i) };
        return Hit{};
    }
    if (!menus_.empty()) {
        auto row_visible = [](const Menu& m, const MenuItem& it) {
            return it.rect.top >= m.rect.top && it.rect.bottom <= m.rect.bottom;
        };
        // Deepest menu first so overlapping child panels win over their parent.
        for (size_t mi = menus_.size(); mi-- > 0;) {
            const Menu& m = menus_[mi];
            if (!pt_in(m.rect, x, y))
                continue;
            if (m.command_bar && pt_in(m.command_bar_rect, x, y)) {
                for (int bi = 0; bi < 5; ++bi) {
                    if (pt_in(m.command_buttons[bi], x, y) && modern_context_bar_enabled(bi))
                        return Hit{ Hit::Kind::MenuCmdBar, bi, static_cast<int>(mi) };
                }
                return Hit{};
            }
            for (size_t i = 0; i < m.items.size(); ++i) {
                const MenuItem& it = m.items[i];
                if (it.kind == MenuItem::Kind::Item && pt_in(it.rect, x, y) && row_visible(m, it))
                    return Hit{ mi == 0 ? Hit::Kind::MenuItem : Hit::Kind::SubMenuItem,
                                static_cast<int>(i), static_cast<int>(mi) };
            }
            return Hit{};
        }
        return Hit{};
    }
    if (picker_mode_ != 0) {
        if (rect_has_area(layout_.picker_field) && pt_in(layout_.picker_field, x, y))
            return Hit{ Hit::Kind::PickerField, -1 };
        if (rect_has_area(layout_.picker_filter) && pt_in(layout_.picker_filter, x, y))
            return Hit{ Hit::Kind::PickerFilter, -1 };
        if (rect_has_area(layout_.picker_organize) && pt_in(layout_.picker_organize, x, y))
            return Hit{ Hit::Kind::PickerOrganize, -1 };
        if (rect_has_area(layout_.picker_new_folder) && pt_in(layout_.picker_new_folder, x, y))
            return Hit{ Hit::Kind::PickerNewFolder, -1 };
        if (rect_has_area(layout_.picker_view) && pt_in(layout_.picker_view, x, y))
            return Hit{ Hit::Kind::PickerView, -1 };
        if (rect_has_area(layout_.picker_help) && pt_in(layout_.picker_help, x, y))
            return Hit{ Hit::Kind::PickerHelp, -1 };
        if (rect_has_area(layout_.picker_select) && pt_in(layout_.picker_select, x, y))
            return Hit{ Hit::Kind::PickerSelect, -1 };
        if (rect_has_area(layout_.picker_cancel) && pt_in(layout_.picker_cancel, x, y))
            return Hit{ Hit::Kind::PickerCancel, -1 };
    }
    if (tabs_.empty() || x < 0 || y < 0 || x >= client_w_ || y >= client_h_)
        return Hit{};

    // This PC bottom disk-usage drawer sits above the status bar and consumes its own hits.
    // Cells are purely visual (not clickable); only header controls and the resize strip act.
    if (usage_visible_ && rect_has_area(layout_.usage_drawer)) {
        if (pt_in(layout_.usage_toggle, x, y))
            return Hit{ Hit::Kind::UsageToggle, -1 };
        if (usage_open_) {
            if (pt_in(layout_.usage_legend_toggle, x, y))
                return Hit{ Hit::Kind::UsageLegendToggle, -1 };
            if (pt_in(layout_.usage_drive, x, y))
                return Hit{ Hit::Kind::UsageDrive, -1 };
            if (pt_in(layout_.usage_rescan, x, y))
                return Hit{ Hit::Kind::UsageRescan, -1 };
            if (usage_legend_open_ && pt_in(layout_.usage_legend_header, x, y))
                return Hit{ Hit::Kind::UsageLegendMode, -1 };
            if (pt_in(layout_.usage_header, x, y))
                return Hit{ Hit::Kind::UsageHandle, -1 };
            if (usage_has_result() && !layout_.usage_cell_rects.empty()) {
                // Linear reverse scan over <=240 precomputed rects: only runs while the pointer
                // is already inside the disk-usage drawer, never during paint or idle.
                for (size_t i = layout_.usage_cell_rects.size(); i-- > 0;) {
                    if (pt_in(layout_.usage_cell_rects[i], x, y))
                        return Hit{ Hit::Kind::UsageCell, static_cast<int>(i) };
                }
            }
            if (pt_in(layout_.usage_drawer, x, y))
                return Hit{};
        }
    }

    // Window chrome. (Caption buttons were already matched at the top of hit_test.)
    if (pt_in(layout_.new_tab, x, y)) return Hit{ Hit::Kind::NewTab, -1 };
    for (size_t i = 0; i < layout_.tab_rects.size(); ++i) {
        if (pt_in(layout_.tab_close_rects[i], x, y))
            return Hit{ Hit::Kind::TabClose, static_cast<int>(i) };
        if (pt_in(layout_.tab_rects[i], x, y))
            return Hit{ Hit::Kind::Tab, static_cast<int>(i) };
    }

    // Navigation row.
    if (pt_in(layout_.back, x, y)) return Hit{ Hit::Kind::Back, -1 };
    if (pt_in(layout_.forward, x, y)) return Hit{ Hit::Kind::Forward, -1 };
    if (pt_in(layout_.up, x, y)) return Hit{ Hit::Kind::Up, -1 };
    if (pt_in(layout_.refresh, x, y)) return Hit{ Hit::Kind::Refresh, -1 };
    if (!path_edit_active_ && pt_in(layout_.search_go, x, y))
        return Hit{ Hit::Kind::SearchGo, -1 };
    if (!path_edit_active_ && !tab().search.empty() && pt_in(layout_.search_clear, x, y))
        return Hit{ Hit::Kind::SearchClear, -1 };
    if (pt_in(layout_.search, x, y)) return Hit{ Hit::Kind::Search, -1 };
    if (!path_edit_active_ && pt_in(layout_.address_icon, x, y))
        return Hit{ Hit::Kind::Crumb, -1 };
    for (size_t i = 0; i < layout_.crumbs.size(); ++i) {
        const Crumb& c = layout_.crumbs[i];
        if (c.has_chevron && pt_in(c.chevron, x, y))
            return Hit{ Hit::Kind::CrumbChevron, static_cast<int>(i) };
        if (!c.is_ellipsis && !c.path.empty() && pt_in(c.rect, x, y))
            return Hit{ Hit::Kind::Crumb, static_cast<int>(i) };
    }
    if (pt_in(layout_.crumb_trailing_chevron, x, y))
        return Hit{ Hit::Kind::CrumbChevron, static_cast<int>(layout_.crumbs.size()) };
    if (pt_in(layout_.address, x, y)) return Hit{ Hit::Kind::Address, -1 };

    // Command bar (disabled actions are not hit-testable: no hover/pressed highlight).
    if (cmd_new_enabled() && pt_in(layout_.btn_new, x, y)) return Hit{ Hit::Kind::CmdNew, -1 };
    if (cmd_selection_enabled()) {
        if (pt_in(layout_.btn_cut, x, y)) return Hit{ Hit::Kind::CmdCut, -1 };
        if (pt_in(layout_.btn_copy, x, y)) return Hit{ Hit::Kind::CmdCopy, -1 };
        if (pt_in(layout_.btn_share, x, y)) return Hit{ Hit::Kind::CmdShare, -1 };
        if (pt_in(layout_.btn_delete, x, y)) return Hit{ Hit::Kind::CmdDelete, -1 };
    }
    if (cmd_paste_enabled() && pt_in(layout_.btn_paste, x, y)) return Hit{ Hit::Kind::CmdPaste, -1 };
    if (cmd_rename_enabled() && pt_in(layout_.btn_rename, x, y)) return Hit{ Hit::Kind::CmdRename, -1 };
    if (layout_.show_image_actions) {
        if (pt_in(layout_.btn_set_bg, x, y)) return Hit{ Hit::Kind::CmdSetBg, -1 };
        if (pt_in(layout_.btn_rotate_left, x, y)) return Hit{ Hit::Kind::CmdRotateLeft, -1 };
        if (pt_in(layout_.btn_rotate_right, x, y)) return Hit{ Hit::Kind::CmdRotateRight, -1 };
    }
    if (layout_.show_zip_actions && pt_in(layout_.btn_extract_all, x, y))
        return Hit{ Hit::Kind::CmdExtractAll, -1 };
    if (rect_has_area(layout_.btn_sort) && pt_in(layout_.btn_sort, x, y))
        return Hit{ Hit::Kind::CmdSort, -1 };
    if (rect_has_area(layout_.btn_view) && pt_in(layout_.btn_view, x, y))
        return Hit{ Hit::Kind::CmdView, -1 };
    if (cmd_empty_bin_enabled() && pt_in(layout_.btn_empty_bin, x, y))
        return Hit{ Hit::Kind::CmdEmptyBin, -1 };
    if (cmd_restore_all_enabled() && pt_in(layout_.btn_restore_all, x, y))
        return Hit{ Hit::Kind::CmdRestoreAll, -1 };
    if (pt_in(layout_.btn_more, x, y)) return Hit{ Hit::Kind::CmdMore, -1 };
    if (rect_has_area(layout_.btn_terminal) && pt_in(layout_.btn_terminal, x, y))
        return Hit{ Hit::Kind::CmdTerminal, -1 };
    if (pt_in(layout_.btn_preview, x, y)) return Hit{ Hit::Kind::CmdPreview, -1 };

    // Navigation pane (divider hot zone wins over the row edge/content beside it).
    if (show_nav_pane_ && pt_in(layout_.nav_divider, x, y))
        return Hit{ Hit::Kind::NavDivider, -1 };
    if (show_nav_pane_ && pt_in(layout_.nav_pane, x, y)) {
        for (size_t i = 0; i < layout_.nav_rows.size(); ++i) {
            const NavRow& row = layout_.nav_rows[i];
            if (nav_hover_ && row.has_chevron && pt_in(row.chevron, x, y))
                return Hit{ Hit::Kind::NavChevron, static_cast<int>(i) };
            if (pt_in(row.rect, x, y))
                return Hit{ Hit::Kind::NavRow, static_cast<int>(i) };
        }
    }

    // Content/right pane divider (preview/details pane) wins over content/pane edges.
    if (rect_has_area(layout_.pane_divider) && pt_in(layout_.pane_divider, x, y))
        return Hit{ Hit::Kind::PaneDivider, -1 };
    if (preview_pane_ && rect_has_area(layout_.preview_header)) {
        if (pt_in(layout_.preview_prev, x, y)) return Hit{ Hit::Kind::PreviewPrev, -1 };
        if (pt_in(layout_.preview_next, x, y)) return Hit{ Hit::Kind::PreviewNext, -1 };
    }
    if (terminal_visible() && rect_has_area(layout_.terminal_header) &&
        pt_in(layout_.terminal_close, x, y))
        return Hit{ Hit::Kind::TerminalClose, -1 };

    // Content items (virtualized layout rects, local coordinates).
    if (rect_has_area(layout_.scrollbar_thumb) && pt_in(layout_.scrollbar_track, x, y))
        return Hit{ Hit::Kind::VScrollbar, -1 };
    if (rect_has_area(layout_.detail_hscroll_track) && pt_in(layout_.detail_hscroll_track, x, y))
        return Hit{ Hit::Kind::DetailHScroll, -1 };
    const RECT vp = layout_.content_viewport;
    if (pt_in(vp, x, y)) {
        const TabState& t = tab();
        if (t.view == core::ViewMode::Details && pt_in(layout_.details_header, x, y)) {
            if (layout_.details_select_all.right > layout_.details_select_all.left &&
                pt_in(layout_.details_select_all, x, y))
                return Hit{ Hit::Kind::DetailSelectAll, -1 };
            const int hot = S(4);
            for (size_t i = 0; i < layout_.detail_cols.size(); ++i) {
                const int edge = layout_.detail_cols[i].rect.right;
                if (edge >= layout_.details_header.left && edge <= layout_.details_header.right &&
                    x >= edge - hot && x <= edge + hot)
                    return Hit{ Hit::Kind::DetailDivider, static_cast<int>(i) };
            }
            for (size_t i = 0; i < layout_.detail_cols.size(); ++i) {
                if (pt_in(layout_.detail_cols[i].rect, x, y))
                    return Hit{ Hit::Kind::DetailHeader, static_cast<int>(i) };
            }
            return Hit{};
        }
        const int idx = item_at(x, y);
        return idx >= 0 ? Hit{ Hit::Kind::Item, idx } : Hit{};
    }

    // Right pane (terminal / preview) owns focus clicks; close X and arrows are matched above.
    if (terminal_visible() && pt_in(layout_.terminal_area, x, y))
        return Hit{ Hit::Kind::TerminalPane, -1 };
    if (preview_pane_ && pt_in(layout_.pane, x, y))
        return Hit{ Hit::Kind::PreviewPane, -1 };

    // Status bar view toggles (right side).
    if (pt_in(layout_.status_large_toggle, x, y)) return Hit{ Hit::Kind::StatusLarge, -1 };
    if (pt_in(layout_.status_details_toggle, x, y)) return Hit{ Hit::Kind::StatusDetails, -1 };
    return Hit{};
}

RECT ExplorerApp::marquee_content_rect() const
{
    if (!marquee_active_ || tabs_.empty())
        return RECT{};
    const RECT vp = layout_.content_viewport;
    const TabState& t = tab();
    // Anchor and current pointer are stored in content space (scroll-independent) so
    // autoscroll/wheel never deselects items that scrolled out of the viewport.
    const int ex = static_cast<int>(mouse_.x) - static_cast<int>(vp.left);
    const int ey = static_cast<int>(mouse_.y) - static_cast<int>(vp.top) + t.scroll_y;
    const int sx = static_cast<int>(marquee_start_.x);
    const int sy = static_cast<int>(marquee_start_.y);
    int x0 = std::min(sx, ex);
    int x1 = std::max(sx, ex);
    int y0 = std::min(sy, ey);
    int y1 = std::max(sy, ey);
    const int tx = std::max(1, MulDiv(GetSystemMetrics(SM_CXDRAG), dpi_, 96));
    const int ty = std::max(1, MulDiv(GetSystemMetrics(SM_CYDRAG), dpi_, 96));
    if (x1 - x0 < tx && y1 - y0 < ty)
        return RECT{};
    // Allow one-axis drags (a thin 1 px selection band still has to intersect items).
    x1 = std::max(x1, x0 + 1);
    y1 = std::max(y1, y0 + 1);
    return RECT{ x0, y0, x1, y1 };
}

RECT ExplorerApp::marquee_rect() const
{
    const RECT c = marquee_content_rect();
    if (c.right <= c.left || c.bottom <= c.top || tabs_.empty())
        return RECT{};
    const RECT vp = layout_.content_viewport;
    const TabState& t = tab();
    int x0 = static_cast<int>(c.left) + static_cast<int>(vp.left);
    int x1 = static_cast<int>(c.right) + static_cast<int>(vp.left);
    int y0 = static_cast<int>(c.top) + static_cast<int>(vp.top) - t.scroll_y;
    int y1 = static_cast<int>(c.bottom) + static_cast<int>(vp.top) - t.scroll_y;
    x0 = std::clamp(x0, static_cast<int>(vp.left), static_cast<int>(vp.right));
    x1 = std::clamp(x1, static_cast<int>(vp.left), static_cast<int>(vp.right));
    y0 = std::clamp(y0, static_cast<int>(vp.top), static_cast<int>(vp.bottom));
    y1 = std::clamp(y1, static_cast<int>(vp.top), static_cast<int>(vp.bottom));
    if (x1 <= x0 || y1 <= y0)
        return RECT{};
    return RECT{ x0, y0, x1, y1 };
}

void ExplorerApp::cancel_marquee()
{
    if (!marquee_active_)
        return;
    marquee_active_ = false;
    if (!tabs_.empty()) {
        TabState& t = tab();
        t.selected = marquee_base_;
        t.selected.resize(t.arrangement.items.size(), 0);
        t.anchor = core::first_selected(t.selected);
        update_preview_text();
        relayout();
    }
    marquee_base_.clear();
    marquee_additive_ = false;
    marquee_xor_ = false;
    marquee_right_ = false;
    item_drag_single_open_ = false;
    item_drag_right_ = false;
    item_drag_over_recycle_ = false;
    item_drag_paths_.clear();
    item_drag_base_selection_.clear();
    item_drag_item_ = -1;
    invalidate();
}

void ExplorerApp::mouse_capture_lost()
{
    if (usage_drag_active_) {
        usage_drag_active_ = false;
        persist_settings();
        hover_ = Hit{};
        relayout();
        invalidate();
        return;
    }
    if (nav_resize_active_) {
        nav_resize_active_ = false;
        hover_ = Hit{};
        invalidate();
        return;
    }
    if (pane_resize_active_) {
        pane_resize_active_ = false;
        hover_ = Hit{};
        invalidate();
        return;
    }
    if (column_resize_active_) {
        column_resize_active_ = false;
        hover_ = Hit{};
        persist_settings();
        invalidate();
        return;
    }
    if (header_press_active_) {
        header_press_active_ = false;
        header_drag_active_ = false;
        header_drop_index_ = -1;
        hover_ = Hit{};
        invalidate();
        return;
    }
    if (hscroll_drag_active_) {
        hscroll_drag_active_ = false;
        hover_ = Hit{};
        invalidate();
        return;
    }
    if (scroll_drag_active_) {
        scroll_drag_active_ = false;
        hover_ = Hit{};
        invalidate();
        return;
    }
    if (item_drag_pending_ || item_drag_active_) {
        cancel_item_drag();
        return;
    }
    if (nav_drag_pending_ || nav_drag_active_) {
        cancel_nav_drag();
        return;
    }
    if (columns_dialog_pressed_.kind != Hit::Kind::None) {
        columns_dialog_pressed_ = Hit{};
        invalidate();
        return;
    }
    if (marquee_active_) {
        cancel_marquee();
        return;
    }
    if (pressed_.kind != Hit::Kind::None) {
        pressed_ = Hit{};
        invalidate();
    }
    hover_select_armed_ = false;
    if (!tabs_.empty() && tab().hover_item != -1) {
        tab().hover_item = -1;
        invalidate();
    }
}

bool ExplorerApp::marquee_autoscroll_ready() const
{
    if (!marquee_active_ || tabs_.empty() || scroll_max_ <= 0)
        return false;
    const RECT vp = layout_.content_viewport;
    if (vp.bottom <= vp.top)
        return false;
    const int edge = S(22);
    if (mouse_.y < vp.top + edge)
        return tab().scroll_y > 0;
    if (mouse_.y > vp.bottom - edge)
        return tab().scroll_y < scroll_max_;
    return false;
}

void ExplorerApp::marquee_autoscroll_step()
{
    if (!marquee_autoscroll_ready())
        return;
    TabState& t = tab();
    const RECT vp = layout_.content_viewport;
    const int edge = S(22);
    // Faster when the pointer is dragged beyond the viewport, gentler inside the edge band.
    const bool outside = mouse_.y < vp.top || mouse_.y >= vp.bottom;
    const int step = S(outside ? 12 : 6);
    const int next = std::clamp(mouse_.y < vp.top + edge ? t.scroll_y - step : t.scroll_y + step, 0,
                                scroll_max_);
    if (next == t.scroll_y)
        return;
    t.scroll_y = next;
    relayout();
    update_marquee_selection();
    invalidate();
}

void ExplorerApp::update_marquee_selection()
{
    if (!marquee_active_ || tabs_.empty())
        return;
    TabState& t = tab();
    const size_t count = t.arrangement.items.size();
    // Replace selection for a plain marquee; Ctrl/Shift-additive keeps the captured base.
    // (marquee_base_ still holds the pre-marquee selection so Esc/capture-loss restores it.)
    std::vector<char> sel = marquee_additive_ ? marquee_base_ : std::vector<char>();
    sel.resize(count, 0);
    const RECT mr = marquee_content_rect();
    if (mr.right > mr.left && mr.bottom > mr.top) {
        for (const auto& v : visuals_) {
            if (v.header || v.item < 0 || static_cast<size_t>(v.item) >= count)
                continue;
            const RECT& vr = v.rect;  // content coordinates, same space as the marquee
            if (vr.left < mr.right && vr.right > mr.left && vr.top < mr.bottom && vr.bottom > mr.top) {
                const size_t idx = static_cast<size_t>(v.item);
                sel[idx] = marquee_xor_ ? (sel[idx] ? 0 : 1) : 1;
            }
        }
    }
    if (picker_single_select()) {
        const int first = core::first_selected(sel);
        std::fill(sel.begin(), sel.end(), 0);
        if (first >= 0 && static_cast<size_t>(first) < sel.size())
            sel[static_cast<size_t>(first)] = 1;
    }
    if (sel != t.selected) {
        t.selected = std::move(sel);
        const int first = core::first_selected(t.selected);
        if (first >= 0)
            t.anchor = first;
        else if (!marquee_additive_)
            t.anchor = -1;
        update_preview_text();
        relayout();
    }
}

void ExplorerApp::cancel_nav_drag()
{
    nav_drag_pending_ = false;
    nav_drag_active_ = false;
    nav_drag_path_.clear();
    nav_drop_index_ = -1;
    nav_drop_y_ = -1;
    hover_ = Hit{};
    invalidate();
}

void ExplorerApp::update_nav_drag_drop(int x, int y)
{
    if (!nav_drag_active_ || !show_nav_pane_ || picker_mode_ != 0) {
        nav_drop_index_ = -1;
        nav_drop_y_ = -1;
        return;
    }
    const RECT nav = layout_.nav_pane;
    // Auto-scroll near the pane edges while dragging a Quick access row.
    const int edge = S(28);
    if (layout_.nav_scroll_max > 0) {
        const int step = S(24);
        int delta = 0;
        if (y < nav.top + edge)
            delta = -step;
        else if (y > nav.bottom - edge)
            delta = step;
        if (delta != 0) {
            const int before = nav_scroll_;
            nav_scroll_ = std::clamp(nav_scroll_ + delta, 0, layout_.nav_scroll_max);
            if (nav_scroll_ != before) {
                relayout();
                invalidate();
            }
        }
    }
    if (x < nav.left || x >= nav.right + S(24) || y < nav.top - S(16) || y >= nav.bottom + S(16)) {
        nav_drop_index_ = -1;
        nav_drop_y_ = -1;
        return;
    }
    int line_y = -1;
    nav_drop_index_ = quick_drop_index_for_y(y, nav_drag_path_, &line_y);
    nav_drop_y_ = line_y;
}

void ExplorerApp::update_item_drag_drop(int x, int y)
{
    if (!item_drag_active_ || !item_drag_over_sidebar_ || item_drag_over_recycle_) {
        item_drop_index_ = -1;
        item_drop_y_ = -1;
        return;
    }
    // Only the Quick access insertion edges pin; hovering a row center highlights the folder
    // as a drop destination instead of drawing an insertion line.
    std::wstring folder;
    if (nav_drop_target_at(x, y, &folder) != NavDropMode::Pin) {
        item_drop_index_ = -1;
        item_drop_y_ = -1;
        return;
    }
    int line_y = -1;
    item_drop_index_ = quick_drop_index_for_y(y, std::wstring(), &line_y);
    item_drop_y_ = line_y;
}

void ExplorerApp::arm_item_drag(int x, int y, int hit_index, bool right, bool single_open,
                                bool deferred_collapse, bool deferred_toggle)
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    item_drag_pending_ = true;
    item_drag_active_ = false;
    item_drag_over_sidebar_ = false;
    item_drag_over_recycle_ = false;
    item_drag_start_ = { x, y };
    item_drag_pos_ = { x, y };
    item_drag_item_ = hit_index;
    item_drag_deferred_collapse_ = deferred_collapse;
    item_drag_deferred_toggle_ = deferred_toggle;
    item_drag_single_open_ = single_open;
    item_drag_right_ = right;
    item_drag_base_selection_ = t.selected;
    item_drag_base_anchor_ = t.anchor;
    item_drag_paths_.clear();
    for (const auto* e : selected_entries()) {
        if (e && !e->is_drive && !core::is_this_pc(e->path))
            item_drag_paths_.push_back(e->path);
    }
    if (item_drag_paths_.empty() && hit_index >= 0 &&
        static_cast<size_t>(hit_index) < t.arrangement.items.size()) {
        const int entry_index = t.arrangement.items[static_cast<size_t>(hit_index)].index;
        if (entry_index >= 0 && static_cast<size_t>(entry_index) < t.entries.size()) {
            const core::FileEntry& e = t.entries[static_cast<size_t>(entry_index)];
            if (!e.is_drive && !core::is_this_pc(e.path))
                item_drag_paths_.push_back(e.path);
        }
    }
    item_drop_index_ = -1;
    item_drop_y_ = -1;
}

void ExplorerApp::begin_item_drag(int x, int y)
{
    if (item_drag_paths_.empty()) {
        cancel_item_drag();
        return;
    }
    marquee_active_ = false;
    marquee_right_ = false;
    if (!tabs_.empty()) {
        TabState& t = tab();
        if (t.selected != item_drag_base_selection_) {
            t.selected = item_drag_base_selection_;
            t.selected.resize(t.arrangement.items.size(), 0);
            t.anchor = item_drag_base_anchor_;
            update_preview_text();
            relayout();
        }
    }
    marquee_base_.clear();
    marquee_additive_ = false;
    marquee_xor_ = false;
    item_drag_pending_ = false;
    item_drag_active_ = true;
    item_drag_single_open_ = false;
    item_drag_pos_ = { x, y };
    item_drag_over_sidebar_ = !tabs_.empty() && show_nav_pane_ && pt_in(layout_.nav_pane, x, y);
    item_drag_over_recycle_ = item_drag_over_sidebar_ && nav_recycle_row_at(x, y);
    update_item_drag_drop(x, y);
    hover_ = Hit{};
    if (!tabs_.empty())
        tab().hover_item = -1;
    hover_select_armed_ = false;
    invalidate();
}

void ExplorerApp::mouse_move(int x, int y, bool ctrl, bool shift, bool from_wheel)
{
    user_interacted_ = true;
    mouse_ = { x, y };
    const bool pointer_outside = x < 0 || y < 0 || x >= client_w_ || y >= client_h_;
    if (usage_drag_active_) {
        const int delta_logical =
            MulDiv(usage_drag_start_y_ - y, 96, std::max(1, dpi_));
        const int new_h = std::clamp(usage_drag_start_h_ + delta_logical, 140, 520);
        if (new_h != usage_height_) {
            usage_height_ = new_h;
            relayout();
        }
        invalidate();
        return;
    }
    if (usage_visible_ && rect_has_area(layout_.usage_drawer) &&
        pt_in(layout_.usage_drawer, x, y)) {
        const Hit h = hit_test(x, y);
        const bool hover_changed = !(hover_.kind == h.kind && hover_.index == h.index);
        hover_ = h;
        if (hover_changed)
            invalidate();
        return;
    }
    const int drag_tx = std::max(1, MulDiv(GetSystemMetrics(SM_CXDRAG), dpi_, 96));
    const int drag_ty = std::max(1, MulDiv(GetSystemMetrics(SM_CYDRAG), dpi_, 96));
    if (nav_drag_pending_ || nav_drag_active_) {
        if (nav_drag_pending_ && !from_wheel) {
            if (std::abs(x - nav_drag_start_.x) >= drag_tx ||
                std::abs(y - nav_drag_start_.y) >= drag_ty) {
                nav_drag_pending_ = false;
                nav_drag_active_ = true;
                pressed_ = Hit{};
                hover_ = Hit{};
            }
        }
        if (nav_drag_active_) {
            update_nav_drag_drop(x, y);
            invalidate();
            return;
        }
    }
    if (item_drag_pending_ || item_drag_active_) {
        item_drag_pos_ = { x, y };
        // Dragging an item out of the window starts a native OLE file drag (copy/move to
        // Explorer, Desktop, other apps) instead of leaving the marquee/pin gesture armed.
        if (!from_wheel && picker_mode_ == 0 && !item_drag_paths_.empty() && pointer_outside) {
            start_file_drag(x, y);
            return;
        }
        if (item_drag_pending_ && !from_wheel) {
            if (std::abs(x - item_drag_start_.x) >= drag_tx ||
                std::abs(y - item_drag_start_.y) >= drag_ty) {
                // Press-and-hold drag that started on an item is always a file drag (drag to
                // sidebar to pin, drag inside content to move/copy, drag out starts OLE), never
                // a marquee selection.
                begin_item_drag(x, y);
                return;
            }
        }
        if (item_drag_active_) {
            const bool over = !tabs_.empty() && show_nav_pane_ &&
                              pt_in(layout_.nav_pane, x, y);
            item_drag_over_sidebar_ = over;
            item_drag_over_recycle_ = over && nav_recycle_row_at(x, y);
            update_item_drag_drop(x, y);
            hover_ = Hit{};
            if (!tabs_.empty())
                tab().hover_item = -1;
            hover_select_armed_ = false;
            invalidate();
            return;
        }
        if (item_drag_pending_)
            return;
    }
    {
        // Disclosure chevrons in the nav pane show only while the pointer is over the pane.
        const bool nav_hot = !tabs_.empty() && show_nav_pane_ && menus_.empty() &&
                             !settings_active_ && !columns_dialog_active_ && !folder_options_active_ &&
                             pt_in(layout_.nav_pane, x, y);
        if (nav_hot != nav_hover_) {
            nav_hover_ = nav_hot;
            invalidate();
        }
    }
    if (settings_active_ || columns_dialog_active_ || folder_options_active_) {
        const Hit h = hit_test(x, y);
        if (h.kind != hover_.kind || h.index != hover_.index) {
            hover_ = h;
            invalidate();
        }
        return;
    }
    if (scroll_drag_active_) {
        if (tabs_.empty())
            return;
        const RECT tr = layout_.scrollbar_track;
        const RECT th = layout_.scrollbar_thumb;
        const int track_h = static_cast<int>(tr.bottom - tr.top);
        const int thumb_h = static_cast<int>(th.bottom - th.top);
        const int span = track_h - thumb_h;
        if (span > 0 && scroll_max_ > 0) {
            const int rel = std::clamp(y - scroll_drag_offset_ - static_cast<int>(tr.top), 0, span);
            const int want = static_cast<int>(static_cast<long long>(rel) * scroll_max_ / span);
            TabState& t = tab();
            if (t.scroll_y != want) {
                t.scroll_y = std::clamp(want, 0, scroll_max_);
                relayout();
                invalidate();
            }
        }
        return;
    }
    if (hscroll_drag_active_) {
        const RECT tr = layout_.detail_hscroll_track;
        const RECT th = layout_.detail_hscroll_thumb;
        const int track_w = static_cast<int>(tr.right - tr.left);
        const int thumb_w = static_cast<int>(th.right - th.left);
        const int span = track_w - thumb_w;
        if (span > 0 && layout_.detail_h_scroll_max > 0) {
            const int rel = std::clamp(x - hscroll_drag_offset_ - static_cast<int>(tr.left), 0, span);
            const int off_px = static_cast<int>(
                static_cast<long long>(rel) * layout_.detail_h_scroll_max / span);
            const int want_logic = static_cast<int>(std::lround(off_px * 96.0 / std::max(1, dpi_)));
            scroll_detail_horizontal(want_logic - detail_h_scroll_);
        }
        return;
    }
    if (column_resize_active_) {
        core::ColumnPref* pref = column_pref(column_resize_id_);
        if (pref) {
            const int delta = MulDiv(x - column_resize_start_x_, 96, dpi_);
            const int min_w = core::column_min_width(column_resize_id_);
            const int want = std::clamp(column_resize_start_width_ + delta, min_w, 1200);
            if (pref->width != want) {
                pref->width = want;
                relayout();
                invalidate();
            }
        }
        return;
    }
    if (header_press_active_) {
        if (!header_drag_active_ && std::abs(x - header_press_x_) >= S(4))
            header_drag_active_ = true;
        if (header_drag_active_) {
            const int drop = header_drop_index_for_x(x);
            if (drop != header_drop_index_) {
                header_drop_index_ = drop;
                invalidate();
            }
        }
        return;
    }
    if (pane_resize_active_) {
        const int delta = MulDiv(x - pane_resize_start_x_, 96, dpi_);
        const int max_logic = pane_max_width_logical();
        const int want = std::clamp(pane_resize_start_w_ - delta, kPaneMinW, max_logic);
        if (pane_resize_preview_) {
            if (preview_width_ != want) {
                preview_width_ = want;
                relayout();
                invalidate();
            }
        } else if (pane_width_ != want) {
            pane_width_ = want;
            relayout();
            invalidate();
        }
        return;
    }
    if (nav_resize_active_) {
        const int delta = MulDiv(x - nav_resize_start_x_, 96, dpi_);
        const int max_logic = std::max(kNavMinW, std::min(kNavMaxW, MulDiv(client_w_ / 2, 96, dpi_)));
        const int want = std::clamp(nav_resize_start_w_ + delta, kNavMinW, max_logic);
        if (want != nav_width_) {
            nav_width_ = want;
            relayout();
            invalidate();
        }
        return;
    }
    if (marquee_active_) {
        marquee_end_ = { x - static_cast<int>(layout_.content_viewport.left),
                         y - static_cast<int>(layout_.content_viewport.top) + tab().scroll_y };
        update_marquee_selection();
        invalidate();
        return;
    }
    Hit h = hit_test(x, y);
    if (!menus_.empty()) {
        // Leaving every popup panel keeps the open submenus; only moving inside a menu can
        // schedule a close, always after the grace window (never instantly).
        const int close_target = menu_close_target_at(x, y);
        if (close_target >= 0) {
            if (pending_close_level_ != close_target) {
                pending_close_level_ = close_target;
                pending_close_since_ = menu_clock_now();
            }
        } else {
            pending_close_level_ = -1;
        }
        if (h.kind == Hit::Kind::MenuItem || h.kind == Hit::Kind::SubMenuItem) {
            const int level = h.kind == Hit::Kind::MenuItem ? 0 : h.level;
            if (level >= 0 && static_cast<size_t>(level) < menus_.size() &&
                h.index >= 0 &&
                static_cast<size_t>(h.index) < menus_[static_cast<size_t>(level)].items.size()) {
                const MenuItem& it = menus_[static_cast<size_t>(level)].items[static_cast<size_t>(h.index)];
                if (it.enabled && it.submenu != MenuKind::None) {
                    const bool already =
                        menus_.size() > static_cast<size_t>(level + 1) &&
                        menus_[static_cast<size_t>(level + 1)].kind == it.submenu &&
                        menus_[static_cast<size_t>(level + 1)].parent_row == h.index;
                    if (already) {
                        pending_submenu_kind_ = MenuKind::None;
                    } else {
                        const uint64_t now = menu_clock_now();
                        if (pending_submenu_kind_ != it.submenu || pending_submenu_row_ != h.index ||
                            pending_submenu_level_ != level) {
                            pending_submenu_kind_ = it.submenu;
                            pending_submenu_row_ = h.index;
                            pending_submenu_level_ = level;
                            pending_submenu_since_ = now;
                            pending_submenu_delay_ms_ = menu_hover_delay_ms();
                        }
                    }
                } else {
                    pending_submenu_kind_ = MenuKind::None;
                }
            }
        } else {
            pending_submenu_kind_ = MenuKind::None;
        }
    }
    if (!tabs_.empty()) {
        TabState& t = tab();
        const bool hover_hit_changed =
            h.kind != hover_.kind || h.index != hover_.index || h.level != hover_.level;
        t.hover_item = (h.kind == Hit::Kind::Item) ? h.index : -1;
        // Only re-evaluate shell prefetch on a hover-target change (or when no key is cached),
        // so real per-pixel mouse-move storms do zero string/key work on the same row.
        if (!from_wheel && (hover_hit_changed || last_hover_prefetch_key_.empty()))
            schedule_hover_context_prefetch(h);
        if (from_wheel) {
            // Synthetic cursor sync from WM_MOUSEWHEEL only updates position/hover; it never
            // arms or runs single-click point-to-select (scrolling must not select items).
            hover_select_armed_ = false;
        } else {
            // Folder Options > "Single-click to open an item (point to select)": hovering an item
            // selects it (replacing the selection) without opening until the click. Hardened:
            // only a settled view, no button/overlay/edit, and one fresh move must have been
            // observed after the last navigation/view/selection-context change (so stale queued
            // mouse moves or hover events right after a sidebar click can never select an item).
            const bool overlay_or_edit = !menus_.empty() || rename_active_ || path_edit_active_ ||
                                         search_focus_ || settings_active_ || columns_dialog_active_ ||
                                         folder_options_active_ || picker_mode_ != 0;
            const bool button_down = pressed_.kind != Hit::Kind::None;
            const bool allowed =
                core::hover_select_allowed(single_click_, t.loading, t.entries_dirty, t.search_loading,
                                           marquee_active_, button_down, overlay_or_edit, true) &&
                !ctrl;
            if (h.kind == Hit::Kind::Item && allowed) {
                if (!hover_select_armed_) {
                    hover_select_armed_ = true;  // this move only arms point-to-select
                } else if (h.index >= 0 && static_cast<size_t>(h.index) < t.selected.size()) {
                    const bool already_only = t.selected[static_cast<size_t>(h.index)] != 0 &&
                                              core::selected_count(t.selected) == 1;
                    if (!already_only) {
                        select_arrangement_item(h.index, false, shift);
                        invalidate();
                    }
                }
            } else {
                hover_select_armed_ = false;
            }
        }
    }
    if (h.kind != hover_.kind || h.index != hover_.index || h.level != hover_.level) {
        const Hit old = hover_;
        hover_ = h;
        invalidate_hit_change(old, h);
    }
}

void ExplorerApp::mouse_leave()
{
    mouse_ = { -1, -1 };
    Hit empty;
    const Hit old = hover_;
    bool changed = hover_.kind != empty.kind || hover_.index != empty.index;
    hover_ = empty;
    if (!menus_.empty()) {
        // Pointer left the window: keep the open submenu stack untouched.
        pending_submenu_kind_ = MenuKind::None;
        pending_close_level_ = -1;
    }
    hover_select_armed_ = false;
    if (nav_hover_) {
        nav_hover_ = false;
        changed = true;
        invalidate_rect(layout_.nav_pane);
    }
    if (!tabs_.empty() && tab().hover_item != -1) {
        tab().hover_item = -1;
        changed = true;
    }
    if (!last_hover_prefetch_key_.empty()) {
        last_hover_prefetch_key_.clear();
        platform_.cancel_pending_shell_context_prefetch();
    }
    if (changed)
        invalidate_hit_change(old, empty);
}

void ExplorerApp::mouse_down(int x, int y, bool right, bool ctrl, bool shift, bool double_click,
                             bool alt)
{
    user_interacted_ = true;
    mouse_ = { x, y };
    // A second button pressed during an active gesture cancels and restores it instead of
    // restarting the gesture on top of the previous one (which overwrote the restore base).
    if (marquee_active_) {
        cancel_marquee();
        return;
    }
    if (item_drag_pending_ || item_drag_active_) {
        cancel_item_drag();
        return;
    }
    if (nav_drag_pending_ || nav_drag_active_) {
        cancel_nav_drag();
        return;
    }
    pressed_ = Hit{};
    hover_select_armed_ = false;
    if (!right) {
        const Hit cap = hit_test(x, y);
        if (cap.kind == Hit::Kind::CaptionMin || cap.kind == Hit::Kind::CaptionMax ||
            cap.kind == Hit::Kind::CaptionClose) {
            if (!menus_.empty())
                close_menus();
            pressed_ = cap;
            hover_ = cap;
            invalidate();
            return;
        }
    }
    if (folder_options_active_) {
        const Hit h = hit_test(x, y);
        folder_options_focus_visible_ = false;
        folder_options_focus_ = -1;
        if (!right)
            folder_options_click(h);
        return;
    }
    if (columns_dialog_active_) {
        const Hit h = hit_test(x, y);
        const int rows = static_cast<int>(core::extra_column_order().size());
        columns_dialog_focus_visible_ = false;
        if (h.kind == Hit::Kind::ColumnDialogRow)
            columns_dialog_focus_ = h.index;
        else if (h.kind == Hit::Kind::ColumnDialogOk)
            columns_dialog_focus_ = rows;
        else if (h.kind == Hit::Kind::ColumnDialogCancel)
            columns_dialog_focus_ = rows + 1;
        else
            columns_dialog_focus_ = -1;
        columns_dialog_pressed_ = (!right) ? h : Hit{};
        hover_ = h;
        invalidate();
        return;
    }
    if (picker_mode_ != 0 && picker_overwrite_active_) {
        const Hit h = hit_test(x, y);
        if (h.kind == Hit::Kind::PickerOverwriteYes) {
            picker_confirm();
        } else if (h.kind == Hit::Kind::PickerOverwriteNo) {
            picker_overwrite_active_ = false;
            picker_overwrite_path_.clear();
            relayout();
            invalidate();
        }
        return;
    }
    if (picker_mode_ != 0 && picker_help_active_) {
        const Hit h = hit_test(x, y);
        picker_help_active_ = false;
        relayout();
        invalidate();
        if (h.kind == Hit::Kind::PickerHelpClose)
            return;
        return;
    }
    if (settings_active_) {
        const Hit h = hit_test(x, y);
        settings_focus_visible_ = false;
        settings_pressed_toggle_ = -1;
        if (h.kind == Hit::Kind::SettingsClose) {
            close_settings();
        } else if (h.kind == Hit::Kind::SettingsUpdate) {
            settings_focus_ = 0;
            invalidate();
            settings_update_action();
        } else if (h.kind == Hit::Kind::SettingsCancel) {
            settings_focus_ = 2;
            invalidate();
            settings_cancel_download();
        } else if (h.kind == Hit::Kind::SettingsLink) {
            settings_focus_ = 1;
            invalidate();
            settings_open_link();
        } else if (h.kind == Hit::Kind::SettingsFontSize) {
            settings_focus_ = 6 + std::clamp(h.index, 0, 3);
            invalidate();
            settings_cycle_font(std::clamp(h.index, 0, 3));
        } else if (!right && h.kind == Hit::Kind::SettingsToggle) {
            settings_focus_ = 3 + h.index;
            settings_pressed_toggle_ = h.index;
            hover_ = h;
            invalidate();
        }
        return;
    }
    if (!right && usage_visible_) {
        const Hit h = hit_test(x, y);
        if (h.kind == Hit::Kind::UsageToggle) {
            toggle_usage_drawer();
            return;
        }
        if (h.kind == Hit::Kind::UsageLegendToggle) {
            toggle_usage_legend();
            return;
        }
        if (h.kind == Hit::Kind::UsageDrive) {
            cycle_usage_drive();
            return;
        }
        if (h.kind == Hit::Kind::UsageRescan) {
            rescan_usage();
            return;
        }
        if (h.kind == Hit::Kind::UsageLegendMode) {
            toggle_usage_legend_mode();
            return;
        }
        if (h.kind == Hit::Kind::UsageHandle) {
            usage_drag_active_ = true;
            usage_drag_start_y_ = y;
            usage_drag_start_h_ = usage_height_;
            return;
        }
        if (h.kind == Hit::Kind::UsageCell) {
            if (h.index >= 0 && static_cast<size_t>(h.index) < usage_cells_.size()) {
                const std::wstring target = usage_cells_[static_cast<size_t>(h.index)].path;
                if (!target.empty()) {
                    if (ctrl)
                        open_in_new_tab(target);
                    else
                        navigate(target);
                }
            }
            return;
        }
        if (pt_in(layout_.usage_drawer, x, y))
            return;
    }
    if (rename_active_) {
        const RECT edit = rename_edit_rect();
        if (pt_in(edit, x, y)) {
            if (right) {
                open_edit_context_menu(x, y);
                return;
            }
            const int text_left = static_cast<int>(edit.left) + S(6);
            const int tx = std::max(0, x - text_left);
            size_t best = 0;
            int best_dist = tx;
            for (size_t i = 1; i <= rename_text_.size(); ++i) {
                const int w = static_cast<int>(text_measure(fonts_.item, rename_text_.substr(0, i)).cx);
                const int dist = std::abs(w - tx);
                if (dist <= best_dist) {
                    best_dist = dist;
                    best = i;
                }
            }
            rename_cursor_ = best;
            rename_replace_ = false;
            rename_sel_len_ = 0;
            reset_caret_clock();
            invalidate_caret();
            return;
        }
        // Commit and continue the same click (Explorer: clicking another control/item while
        // renaming acts in one click instead of swallowing it to only dismiss the editor).
        // If the edit actually renamed something, the reload is async: remember the clicked
        // item so it becomes selected once the refreshed list lands (never a stray marquee).
        std::wstring clicked_path;
        if (!right && !tabs_.empty()) {
            const Hit ch = hit_test(x, y);
            if (ch.kind == Hit::Kind::Item && ch.index >= 0 &&
                static_cast<size_t>(ch.index) < tab().arrangement.items.size()) {
                const int ei = tab().arrangement.items[static_cast<size_t>(ch.index)].index;
                if (ei >= 0 && static_cast<size_t>(ei) < tab().entries.size())
                    clicked_path = tab().entries[static_cast<size_t>(ei)].path;
            }
        }
        const bool reloaded = commit_rename();
        if (reloaded) {
            if (!clicked_path.empty()) {
                pending_select_.clear();
                pending_select_.push_back(clicked_path);
            }
            invalidate();
            return;
        }
        if (tabs_.empty())
            return;
    }
    if (!menus_.empty()) {
        if (right) {
            bool inside_menu = false;
            for (const auto& m : menus_) {
                if (pt_in(m.rect, x, y)) {
                    inside_menu = true;
                    break;
                }
            }
            close_menus();
            if (inside_menu)
                return;
            // Right-click outside an open popup closes it and opens the context menu for the
            // item under the cursor; the click must never be swallowed.
        } else {
            const Hit h = hit_test(x, y);
            if (h.kind == Hit::Kind::MenuCmdBar && h.index >= 0) {
                if (!modern_context_bar_enabled(h.index))
                    return;
                pressed_ = h;
                hover_ = h;
                pending_submenu_kind_ = MenuKind::None;
                invalidate();
                return;
            }
            if ((h.kind == Hit::Kind::MenuItem || h.kind == Hit::Kind::SubMenuItem) && h.index >= 0) {
                const int level = h.kind == Hit::Kind::MenuItem ? 0 : h.level;
                if (level >= 0 && static_cast<size_t>(level) < menus_.size() &&
                    static_cast<size_t>(h.index) < menus_[static_cast<size_t>(level)].items.size()) {
                    const MenuItem item = menus_[static_cast<size_t>(level)].items[static_cast<size_t>(h.index)];
                    if (!item.enabled)
                        return;
                    // Menu items (leaf and submenu rows) activate on release over the same
                    // row so pressing and dragging off cancels (like native Windows menus).
                    pressed_ = h;
                    hover_ = h;
                    pending_submenu_kind_ = MenuKind::None;
                    invalidate();
                    return;
                }
            }
            close_menus();
            return;
        }
    }

    if (picker_mode_ != 0) {
        const Hit h = hit_test(x, y);
        if (h.kind != Hit::Kind::PickerField) {
            picker_field_focus_ = false;
            picker_field_replace_ = false;
        }
        if (h.kind == Hit::Kind::PickerSelect) {
            picker_confirm();
            return;
        }
        if (h.kind == Hit::Kind::PickerCancel) {
            picker_finish_cancel();
            return;
        }
        if (h.kind == Hit::Kind::PickerField) {
            if (search_focus_) {
                search_focus_ = false;
                search_replace_ = false;
            }
            if (right) {
                if (!picker_field_focus_)
                    picker_field_replace_ = !picker_field_text_.empty();
                picker_field_focus_ = true;
                picker_field_edited_ = false;
                reset_caret_clock();
                relayout();
                invalidate();
                open_edit_context_menu(x, y);
                return;
            }
            picker_field_focus_ = true;
            picker_field_replace_ = !picker_field_text_.empty();
            picker_field_edited_ = false;
            reset_caret_clock();
            relayout();
            invalidate();
            return;
        }
        if (h.kind == Hit::Kind::PickerFilter) {
            picker_field_focus_ = false;
            if (!menus_.empty() && menus_[0].kind == MenuKind::PickerFilter)
                close_menus();
            else
                open_anchored_menu(MenuKind::PickerFilter);
            return;
        }
        if (h.kind == Hit::Kind::PickerOrganize) {
            picker_field_focus_ = false;
            open_anchored_menu(MenuKind::PickerOrganize);
            return;
        }
        if (h.kind == Hit::Kind::PickerNewFolder) {
            picker_field_focus_ = false;
            cmd_new_folder();
            return;
        }
        if (h.kind == Hit::Kind::PickerView) {
            picker_field_focus_ = false;
            open_anchored_menu(MenuKind::View);
            return;
        }
        if (h.kind == Hit::Kind::PickerHelp) {
            picker_field_focus_ = false;
            close_menus();
            picker_help_active_ = !picker_help_active_;
            relayout();
            invalidate();
            return;
        }
        if (right) {
            // The compact picker uses Windows' own context conventions; no LightExplorer
            // shell context menu is exposed from picker mode.
            return;
        }
    }

    if (right) {
        if (tabs_.empty())
            return;
        const Hit edit_hit = hit_test(x, y);
        if (edit_hit.kind == Hit::Kind::Address) {
            if (!path_edit_active_)
                begin_path_edit();
            hover_ = edit_hit;
            open_edit_context_menu(x, y);
            return;
        }
        if (edit_hit.kind == Hit::Kind::Search) {
            if (!search_focus_)
                begin_search();
            hover_ = edit_hit;
            open_edit_context_menu(x, y);
            return;
        }
        if (path_edit_active_)
            cancel_path_edit();
        if (search_focus_) {
            search_focus_ = false;
            relayout();
        }
        const Hit h = hit_test(x, y);
        if (h.kind == Hit::Kind::CmdTerminal) {
            hover_ = h;
            open_anchored_menu(MenuKind::TerminalMenu);
            return;
        }
        if (h.kind == Hit::Kind::TerminalPane) {
            // Right-click inside the terminal focuses it and pastes clipboard text (Windows
            // Terminal convention); the header/close X keep their own hit targets.
            terminal_focus_ = true;
            preview_focus_ = false;
            reset_terminal_caret_clock();
            terminal_paste_clipboard();
            invalidate();
            return;
        }
        if (h.kind == Hit::Kind::TerminalClose) {
            hover_ = h;
            invalidate();
            return;
        }
        if (terminal_focus_) {
            terminal_focus_ = false;
            invalidate();
        }
        if ((h.kind == Hit::Kind::Tab || h.kind == Hit::Kind::TabClose) && h.index >= 0 &&
            static_cast<size_t>(h.index) < tabs_.size()) {
            if (h.index != active_)
                activate_tab(h.index);
            tab_context_index_ = h.index;
            open_menu(MenuKind::TabContext, POINT{ x, y }, true);
            return;
        }
        if (h.kind == Hit::Kind::NavRow && h.index >= 0 &&
            static_cast<size_t>(h.index) < layout_.nav_rows.size()) {
            const NavRow row = layout_.nav_rows[static_cast<size_t>(h.index)];
            if (!row.path.empty()) {
                nav_context_path_ = row.path;
                nav_context_is_quick_ = row.kind == NavRow::Kind::Quick;
                nav_context_is_file_ = row.is_file;
                nav_context_is_default_ = row.folder_kind >= 0;
                nav_focus_ = h.index;
                open_menu(MenuKind::NavContext, POINT{ x, y }, true);
            }
            return;
        }
        if ((h.kind == Hit::Kind::DetailHeader || h.kind == Hit::Kind::DetailDivider) &&
            !tabs_.empty() && tab().view == core::ViewMode::Details) {
            open_header_column_menu(h.index, POINT{ x, y });
            return;
        }
        // Right-click anywhere on the Details header bar (including the empty
        // area to the right of the last column) opens the column menu. Use the
        // nearest visible column as the command target.
        if (!tabs_.empty() && tab().view == core::ViewMode::Details &&
            pt_in(layout_.details_header, x, y) && !layout_.detail_cols.empty()) {
            int best = 0;
            int best_dist = 1 << 30;
            for (size_t i = 0; i < layout_.detail_cols.size(); ++i) {
                const RECT& cr = layout_.detail_cols[i].rect;
                const int mid = static_cast<int>((cr.left + cr.right) / 2);
                const int dist = std::abs(x - mid);
                if (dist < best_dist) {
                    best_dist = dist;
                    best = static_cast<int>(i);
                }
            }
            open_header_column_menu(best, POINT{ x, y });
            return;
        }
        if (h.kind == Hit::Kind::None && picker_mode_ == 0 && show_nav_pane_ &&
            pt_in(layout_.nav_pane, x, y)) {
            nav_context_path_.clear();
            nav_context_is_quick_ = false;
            nav_context_is_file_ = false;
            nav_context_is_default_ = false;
            open_menu(MenuKind::NavRestoreContext, POINT{ x, y }, true);
            return;
        }
        if (h.kind == Hit::Kind::Item && h.index >= 0) {
            TabState& t = tab();
            if (h.index >= static_cast<int>(t.selected.size()) ||
                t.selected[static_cast<size_t>(h.index)] == 0)
                select_arrangement_item(h.index, ctrl, false);
            // Right press on an item arms a right-drag / right-click gesture: the context menu
            // opens on release without threshold, or a right-drag starts after ~4 px.
            arm_item_drag(x, y, h.index, true, false, false);
            pressed_ = Hit{};
            hover_ = h;
            invalidate();
            return;
        }
        if (pt_in(layout_.content_viewport, x, y) && !pt_in(layout_.details_header, x, y)) {
            // Win11 behavior: holding the right button on empty content starts the same
            // marquee as left-drag (Ctrl additive); releasing it opens the context menu for
            // the resulting selection. A plain right click opens the background menu on
            // release with no drag. Esc cancels without opening any menu.
            TabState& t = tab();
            const RECT vp = layout_.content_viewport;
            marquee_active_ = true;
            marquee_right_ = true;
            marquee_start_ = { x - static_cast<int>(vp.left),
                               y - static_cast<int>(vp.top) + t.scroll_y };
            marquee_end_ = marquee_start_;
            marquee_xor_ = ctrl && !picker_single_select();
            marquee_additive_ = ctrl && !picker_single_select();
            marquee_base_ = t.selected;  // captured before clearing so Esc restores it
            if (!marquee_additive_) {
                std::fill(t.selected.begin(), t.selected.end(), 0);
                t.anchor = -1;
                update_preview_text();
                relayout();
            }
            hover_ = Hit{};
            t.hover_item = -1;
            invalidate();
            return;
        }
        return;
    }

    if (tabs_.empty())
        return;
    Hit h = hit_test(x, y);
    if (picker_mode_ != 0 && picker_field_focus_ && h.kind != Hit::Kind::PickerField) {
        picker_field_focus_ = false;
        picker_field_replace_ = false;
        h = hit_test(x, y);
    }
    if (path_edit_active_ && h.kind != Hit::Kind::Address) {
        cancel_path_edit();
        h = hit_test(x, y);
    }
    if (search_focus_ && h.kind != Hit::Kind::Search && h.kind != Hit::Kind::SearchClear &&
        h.kind != Hit::Kind::SearchGo) {
        search_focus_ = false;
        // Leaving the box commits any edited-but-unapplied query (Enter/magnifier also commit),
        // so the visible list never disagrees with the query text shown in the search box.
        if (search_pending_ && !tab().search.empty())
            apply_search_change();
        relayout();
        h = hit_test(x, y);
    }
    hover_ = h;
    // Clicking anywhere outside the navigation rows/chevrons hands keyboard focus back to the
    // content view; clicking a nav row/chevron sets nav_focus_ in activate_hit.
    if (h.kind != Hit::Kind::NavRow && h.kind != Hit::Kind::NavChevron && nav_focus_ >= 0)
        nav_focus_ = -1;
    if (preview_focus_ && h.kind != Hit::Kind::PreviewPrev && h.kind != Hit::Kind::PreviewNext &&
        h.kind != Hit::Kind::PreviewPane) {
        preview_focus_ = false;
        invalidate();
    }
    if (terminal_focus_ && h.kind != Hit::Kind::TerminalPane && h.kind != Hit::Kind::TerminalClose &&
        h.kind != Hit::Kind::PaneDivider) {
        terminal_focus_ = false;
        invalidate();
    }

    // Preview/details pane divider: drag resizes live; double-click resets the default width.
    if (h.kind == Hit::Kind::PaneDivider) {
        pressed_ = Hit{};
        if (double_click) {
            pane_resize_active_ = false;
            if (preview_pane_ || terminal_visible())
                preview_width_ = kPreviewPaneDefaultW;
            else
                pane_width_ = kPaneDefaultW;
            relayout();
            invalidate();
            return;
        }
        pane_resize_active_ = true;
        pane_resize_preview_ = preview_pane_ || terminal_visible();
        pane_resize_start_x_ = x;
        pane_resize_start_w_ = pane_resize_preview_ ? preview_width_ : pane_width_;
        invalidate();
        return;
    }

    // Details-view column header: divider drag resizes (double-click auto-fits), label press
    // starts a drag-reorder and still activates sort on click release.
    if (h.kind == Hit::Kind::DetailSelectAll) {
        cmd_toggle_select_all();
        return;
    }
    if (h.kind == Hit::Kind::DetailDivider && h.index >= 0 &&
        h.index < static_cast<int>(layout_.detail_cols.size())) {
        if (double_click) {
            auto_fit_column(layout_.detail_cols[static_cast<size_t>(h.index)].id);
            return;
        }
        const core::ColumnId col_id = layout_.detail_cols[static_cast<size_t>(h.index)].id;
        column_resize_active_ = true;
        column_resize_id_ = col_id;
        column_resize_start_x_ = x;
        column_resize_start_width_ = detail_column_display_width(col_id);
        invalidate();
        return;
    }
    if (h.kind == Hit::Kind::DetailHeader && h.index >= 0) {
        header_press_active_ = true;
        header_drag_id_ = layout_.detail_cols[static_cast<size_t>(h.index)].id;
        header_press_x_ = x;
        header_drag_active_ = false;
        header_drop_index_ = -1;
        hover_ = h;
        invalidate();
        return;
    }
    if (h.kind == Hit::Kind::VScrollbar && !right) {
        if (!rect_has_area(layout_.scrollbar_thumb))
            return;
        const RECT tr = layout_.scrollbar_track;
        const RECT th = layout_.scrollbar_thumb;
        if (pt_in(th, x, y)) {
            scroll_drag_offset_ = y - static_cast<int>(th.top);
        } else {
            const int thumb_h = static_cast<int>(th.bottom - th.top);
            const int track_h = static_cast<int>(tr.bottom - tr.top);
            const int span = track_h - thumb_h;
            if (span > 0 && scroll_max_ > 0) {
                const int rel = std::clamp(y - thumb_h / 2 - static_cast<int>(tr.top), 0, span);
                TabState& t = tab();
                t.scroll_y = std::clamp(static_cast<int>(static_cast<long long>(rel) * scroll_max_ / span),
                                        0, scroll_max_);
                relayout();
                const RECT nth = layout_.scrollbar_thumb;
                scroll_drag_offset_ = y - static_cast<int>(nth.top);
            }
        }
        pressed_ = Hit{};
        scroll_drag_active_ = true;
        invalidate();
        return;
    }
    if (h.kind == Hit::Kind::DetailHScroll && !right) {
        const RECT tr = layout_.detail_hscroll_track;
        const RECT th = layout_.detail_hscroll_thumb;
        if (!rect_has_area(th))
            return;
        if (pt_in(th, x, y)) {
            hscroll_drag_offset_ = x - static_cast<int>(th.left);
        } else {
            const int thumb_w = static_cast<int>(th.right - th.left);
            const int track_w = static_cast<int>(tr.right - tr.left);
            const int span = track_w - thumb_w;
            if (span > 0 && layout_.detail_h_scroll_max > 0) {
                const int rel = std::clamp(x - thumb_w / 2 - static_cast<int>(tr.left), 0, span);
                const int off_px = static_cast<int>(
                    static_cast<long long>(rel) * layout_.detail_h_scroll_max / span);
                const int want_logic = static_cast<int>(std::lround(off_px * 96.0 / std::max(1, dpi_)));
                scroll_detail_horizontal(want_logic - detail_h_scroll_);
                const RECT nth = layout_.detail_hscroll_thumb;
                hscroll_drag_offset_ = x - static_cast<int>(nth.left);
            }
        }
        pressed_ = Hit{};
        hscroll_drag_active_ = true;
        invalidate();
        return;
    }

    // Navigation pane divider: drag resizes live; double-click resets to the 222 px default.
    if (h.kind == Hit::Kind::NavDivider) {
        pressed_ = Hit{};
        if (double_click) {
            nav_resize_active_ = false;
            nav_width_ = kNavDefaultW;
            relayout();
            invalidate();
            return;
        }
        nav_resize_active_ = true;
        nav_resize_start_x_ = x;
        nav_resize_start_w_ = nav_width_;
        invalidate();
        return;
    }

    // Caption buttons stay pressed while held and activate on release over the same button.
    if (h.kind == Hit::Kind::CaptionMin || h.kind == Hit::Kind::CaptionMax ||
        h.kind == Hit::Kind::CaptionClose) {
        pressed_ = h;
        invalidate();
        return;
    }

    // Item check boxes: clicking the box toggles selection.
    if (h.kind == Hit::Kind::Item && item_check_boxes_) {
        if (const Visual* v = visual_for(h.index)) {
            const RECT vp = layout_.content_viewport;
            RECT abs{ static_cast<int>(vp.left + v->rect.left), static_cast<int>(vp.top + v->rect.top) - tab().scroll_y,
                      static_cast<int>(vp.left + v->rect.right), static_cast<int>(vp.top + v->rect.bottom) - tab().scroll_y };
            if (item_checkbox_contains(abs, x, y)) {
                select_arrangement_item(h.index, true, false);
                return;
            }
        }
    }

    const bool blank_in_row = !right && h.kind == Hit::Kind::Item &&
                              tab().view == core::ViewMode::Details &&
                              !on_detail_content(h.index, x, y);
    if ((h.kind == Hit::Kind::None || blank_in_row) &&
        pt_in(layout_.content_viewport, x, y) && !pt_in(layout_.details_header, x, y)) {
        TabState& t = tab();
        const RECT vp = layout_.content_viewport;
        marquee_active_ = true;
        marquee_right_ = false;
        marquee_start_ = { x - static_cast<int>(vp.left),
                           y - static_cast<int>(vp.top) + t.scroll_y };
        marquee_end_ = marquee_start_;
        marquee_xor_ = ctrl && !picker_single_select();
        marquee_additive_ = (ctrl || shift) && !picker_single_select();
        marquee_base_ = t.selected;  // captured before clearing so Esc restores it
        if (!marquee_additive_) {
            std::fill(t.selected.begin(), t.selected.end(), 0);
            t.anchor = -1;
            update_preview_text();
            relayout();
        }
        hover_ = Hit{};
        t.hover_item = -1;
        invalidate();
        return;
    }
    if (h.kind == Hit::Kind::Item) {
        // List/grid items select (or open on double-click) on mouse-down so drag/marquee and
        // native selection behavior stay immediate. A left press also arms the drag-to-pin
        // gesture; the threshold is applied in mouse_move so clicks/double-clicks are untouched.
        // Clicking an already-selected item of a multi-selection keeps the selection on press
        // so the whole selection can be dragged; a plain click collapses it on release.
        const bool arm_drag = !right && !double_click && h.index >= 0;
        // Single-click mode opens on release (unless a drag/marquee starts) so press-drag can
        // still move/copy/pin files; ctrl/shift clicks only extend the selection.
        const bool single_open = arm_drag && single_click_ && picker_mode_ == 0 && !ctrl && !shift;
        bool deferred_collapse = false;
        bool deferred_toggle = false;
        TabState& t = tab();
        const bool was_selected =
            h.index >= 0 && h.index < static_cast<int>(t.selected.size()) &&
            t.selected[static_cast<size_t>(h.index)] != 0;
        if (arm_drag && ctrl && !shift && was_selected) {
            // Ctrl+press on an already selected item keeps it in the selection so the whole
            // selection can be dragged; a release without drag toggles it off.
            deferred_toggle = true;
        } else if (arm_drag && !ctrl && !shift && was_selected &&
                   core::selected_count(t.selected) > 1) {
            deferred_collapse = true;
        } else if (arm_drag && single_click_ && picker_mode_ == 0) {
            select_arrangement_item(h.index, ctrl, shift);
        } else {
            activate_hit(h, ctrl, shift, double_click, alt);
        }
        if (arm_drag)
            arm_item_drag(x, y, h.index, false, single_open, deferred_collapse, deferred_toggle);
        return;
    }
    if (!right && h.kind == Hit::Kind::NavRow && h.index >= 0 &&
        static_cast<size_t>(h.index) < layout_.nav_rows.size()) {
        const NavRow& row = layout_.nav_rows[static_cast<size_t>(h.index)];
        if (row.kind == NavRow::Kind::Quick && picker_mode_ == 0) {
            pressed_ = h;
            hover_ = h;
            nav_drag_pending_ = true;
            nav_drag_active_ = false;
            nav_drag_path_ = row.path;
            nav_drag_start_ = { x, y };
            nav_drop_index_ = -1;
            nav_drop_y_ = -1;
            invalidate();
            return;
        }
    }
    if (h.kind != Hit::Kind::None) {
        // Toolbar, tabs, tab close, nav rows, crumbs, status/preview buttons: pressed state
        // with capture, activation only on release over the same control.
        pressed_ = h;
        hover_ = h;
        invalidate();
    }
}

void ExplorerApp::mouse_up(int x, int y, bool right, bool ctrl, bool shift, bool alt)
{
    if (usage_drag_active_) {
        usage_drag_active_ = false;
        persist_settings();
        relayout();
        invalidate();
        return;
    }
    if (!right && (nav_drag_pending_ || nav_drag_active_)) {
        if (nav_drag_active_) {
            const std::wstring dragged = nav_drag_path_;
            const int drop = nav_drop_index_;
            nav_drag_pending_ = false;
            nav_drag_active_ = false;
            nav_drag_path_.clear();
            nav_drop_index_ = -1;
            nav_drop_y_ = -1;
            int from = -1;
            for (size_t i = 0; i < pinned_.size(); ++i) {
                if (core::iequals(pinned_[i], dragged)) {
                    from = static_cast<int>(i);
                    break;
                }
            }
            if (from >= 0 && drop >= 0) {
                const int others = static_cast<int>(pinned_.size()) - 1;
                const int slot = std::clamp(drop, 0, std::max(0, others));
                if (slot != from) {
                    const std::wstring moved = pinned_[static_cast<size_t>(from)];
                    pinned_.erase(pinned_.begin() + from);
                    pinned_.insert(pinned_.begin() + slot, moved);
                    persist_settings();
                }
            }
            relayout();
            hover_ = hit_test(x, y);
            invalidate();
            return;
        }
        nav_drag_pending_ = false;
        nav_drag_path_.clear();
    }
    if (right && (item_drag_pending_ || item_drag_active_)) {
        const bool was_active = item_drag_active_;
        const bool was_right = item_drag_right_;
        std::vector<std::wstring> paths = item_drag_paths_;
        item_drag_pending_ = false;
        item_drag_active_ = false;
        item_drag_over_sidebar_ = false;
        item_drag_over_recycle_ = false;
        item_drag_item_ = -1;
        item_drag_deferred_collapse_ = false;
    item_drag_deferred_toggle_ = false;
        item_drag_single_open_ = false;
        item_drag_right_ = false;
        item_drag_paths_.clear();
        item_drag_base_selection_.clear();
        item_drag_base_anchor_ = -1;
        item_drop_index_ = -1;
        item_drop_y_ = -1;
        if (was_active && was_right) {
            if (!paths.empty())
                show_right_drag_drop_menu(paths, x, y);
            invalidate();
            return;
        }
        if (!was_active && was_right) {
            // Right-click without crossing the drag threshold: standard item context menu.
            hover_ = hit_test(x, y);
            if (!tabs_.empty()) {
                context_classic_override_ = shift;  // Shift+right-click opens the classic menu.
                open_menu(MenuKind::Context, POINT{ x, y }, true);
            }
            invalidate();
            return;
        }
        invalidate();
        return;
    }
    if (!right && (item_drag_pending_ || item_drag_active_)) {
        const bool was_active = item_drag_active_;
        const bool over = was_active && !tabs_.empty() && show_nav_pane_ &&
                          pt_in(layout_.nav_pane, x, y);
        const bool over_recycle = over && item_drag_over_recycle_;
        const int dragged_item = item_drag_item_;
        const bool deferred_collapse = item_drag_deferred_collapse_;
        const bool deferred_toggle = item_drag_deferred_toggle_;
        const bool single_open = item_drag_single_open_;
        std::vector<std::wstring> paths = item_drag_paths_;
        item_drag_pending_ = false;
        item_drag_active_ = false;
        item_drag_over_sidebar_ = false;
        item_drag_over_recycle_ = false;
        item_drag_item_ = -1;
        item_drag_deferred_collapse_ = false;
    item_drag_deferred_toggle_ = false;
        item_drag_single_open_ = false;
        item_drag_right_ = false;
        item_drag_paths_.clear();
        item_drag_base_selection_.clear();
        item_drag_base_anchor_ = -1;
        item_drop_index_ = -1;
        item_drop_y_ = -1;
        if (was_active && over_recycle && !paths.empty()) {
            recycle_drop_paths(paths);
        } else if (was_active && !paths.empty()) {
            // Internal drag released over content, a nav-pane folder row or a Quick access
            // insertion edge (Ctrl copies, Shift moves, Alt/Ctrl+Shift link, same-drive default
            // move; move over the same folder is a no-op).
            const uint32_t effect = drop_effect_at(x, y, 7u, ctrl, shift, paths, alt);
            if (effect != 0)
                drop_external_paths_at(paths, x, y, effect);
        } else if (!was_active) {
            if (deferred_toggle && dragged_item >= 0)
                select_arrangement_item(dragged_item, true, false);
            else if (deferred_collapse && dragged_item >= 0)
                select_arrangement_item(dragged_item, false, false);
            if (single_open && dragged_item >= 0) {
                const Hit up = hit_test(x, y);
                if (up.kind == Hit::Kind::Item && up.index == dragged_item)
                    open_item(dragged_item);
            }
        }
        hover_ = hit_test(x, y);
        invalidate();
        return;
    }
    if (pressed_.kind == Hit::Kind::CaptionMin || pressed_.kind == Hit::Kind::CaptionMax ||
        pressed_.kind == Hit::Kind::CaptionClose) {
        const Hit p = pressed_;
        pressed_ = Hit{};
        if (!right && same_hit(hit_test(x, y), p))
            activate_hit(p, false, false, false);
        invalidate();
        return;
    }
    if (!right && pressed_.kind == Hit::Kind::MenuCmdBar) {
        const Hit p = pressed_;
        pressed_ = Hit{};
        if (same_hit(hit_test(x, y), p)) {
            activate_modern_context_bar(p.index);
            return;
        }
        invalidate();
        return;
    }
    if (!right && (pressed_.kind == Hit::Kind::MenuItem || pressed_.kind == Hit::Kind::SubMenuItem)) {
        const Hit p = pressed_;
        pressed_ = Hit{};
        const Hit up = hit_test(x, y);
        if (same_hit(up, p) && !menus_.empty()) {
            const int level = p.kind == Hit::Kind::MenuItem ? 0 : p.level;
            if (level >= 0 && static_cast<size_t>(level) < menus_.size() && p.index >= 0 &&
                static_cast<size_t>(p.index) < menus_[static_cast<size_t>(level)].items.size()) {
                const MenuItem item =
                    menus_[static_cast<size_t>(level)].items[static_cast<size_t>(p.index)];
                if (item.enabled) {
                    if (item.submenu != MenuKind::None) {
                        const bool already = menus_.size() > static_cast<size_t>(level + 1) &&
                                             menus_[static_cast<size_t>(level + 1)].kind == item.submenu &&
                                             menus_[static_cast<size_t>(level + 1)].parent_row == p.index;
                        if (!already)
                            open_submenu(item.submenu, false, p.index, level);
                        pending_submenu_kind_ = MenuKind::None;
                    } else {
                        activate_menu_item(item);
                    }
                }
            }
        }
        invalidate();
        return;
    }
    if (columns_dialog_active_) {
        const Hit p = columns_dialog_pressed_;
        columns_dialog_pressed_ = Hit{};
        if (!right && p.kind != Hit::Kind::None && columns_dialog_active_ &&
            same_hit(hit_test(x, y), p)) {
            if (p.kind == Hit::Kind::ColumnDialogRow) {
                const std::vector<core::ColumnId> ids = core::extra_column_order();
                if (p.index >= 0 && static_cast<size_t>(p.index) < ids.size()) {
                    const int raw = static_cast<int>(ids[static_cast<size_t>(p.index)]);
                    if (raw >= 0 && raw < static_cast<int>(columns_pending_.size()))
                        columns_pending_[static_cast<size_t>(raw)] =
                            columns_pending_[static_cast<size_t>(raw)] ? 0 : 1;
                }
            } else if (p.kind == Hit::Kind::ColumnDialogOk) {
                apply_columns_dialog();
            } else if (p.kind == Hit::Kind::ColumnDialogCancel) {
                close_columns_dialog();
            }
        }
        hover_ = hit_test(x, y);
        invalidate();
        return;
    }
    if (!right && settings_pressed_toggle_ >= 0) {
        const int idx = settings_pressed_toggle_;
        settings_pressed_toggle_ = -1;
        if (settings_active_) {
            const Hit up = hit_test(x, y);
            if (up.kind == Hit::Kind::SettingsToggle && up.index == idx && settings_toggle_enabled(idx))
                settings_toggle_action(idx);
            hover_ = up;
            settings_focus_ = 3 + idx;
        }
        invalidate();
        return;
    }
    if (settings_active_ || folder_options_active_)
        return;
    if (scroll_drag_active_ && !right) {
        scroll_drag_active_ = false;
        hover_ = hit_test(x, y);
        invalidate();
        return;
    }
    if (hscroll_drag_active_ && !right) {
        hscroll_drag_active_ = false;
        hover_ = hit_test(x, y);
        invalidate();
        return;
    }
    if (header_press_active_ && !right) {
        const core::ColumnId col_id = header_drag_id_;
        const bool drag = header_drag_active_;
        const int drop = header_drop_index_;
        header_press_active_ = false;
        header_drag_active_ = false;
        header_drop_index_ = -1;
        hover_ = hit_test(x, y);
        if (drag) {
            move_column(col_id, drop);
        } else {
            int visible_index = -1;
            for (size_t i = 0; i < layout_.detail_cols.size(); ++i) {
                if (layout_.detail_cols[i].id == col_id) {
                    visible_index = static_cast<int>(i);
                    break;
                }
            }
            if (visible_index >= 0)
                activate_hit(Hit{ Hit::Kind::DetailHeader, visible_index }, false, false, false);
        }
        invalidate();
        return;
    }
    if (column_resize_active_ && !right) {
        column_resize_active_ = false;
        hover_ = hit_test(x, y);
        persist_settings();  // persist the column width once on release
        invalidate();
        return;
    }
    if (pane_resize_active_ && !right) {
        pane_resize_active_ = false;
        hover_ = hit_test(x, y);
        persist_settings();  // persist preview_pane_width / pane_width
        invalidate();
        return;
    }
    if (nav_resize_active_ && !right) {
        nav_resize_active_ = false;
        hover_ = hit_test(x, y);
        persist_settings();  // persist the new nav_pane_width
        invalidate();
        return;
    }
    if (pressed_.kind != Hit::Kind::None && !right) {
        const Hit p = pressed_;
        pressed_ = Hit{};
        if (same_hit(hit_test(x, y), p))
            activate_hit(p, false, false, false);
        invalidate();
        return;
    }
    // Only the button that started the marquee ends it.
    if (!marquee_active_ || right != marquee_right_)
        return;
    mouse_ = { x, y };
    marquee_end_ = { x - static_cast<int>(layout_.content_viewport.left),
                     y - static_cast<int>(layout_.content_viewport.top) + tab().scroll_y };
    update_marquee_selection();
    const bool was_right = marquee_right_;
    marquee_active_ = false;
    marquee_right_ = false;
    marquee_base_.clear();
    marquee_additive_ = false;
    marquee_xor_ = false;
    item_drag_paths_.clear();
    item_drag_base_selection_.clear();
    item_drag_item_ = -1;
    if (was_right) {
        // Right-button release opens the context menu for the current selection: file/folder
        // verbs when the marquee selected items, background verbs when it selected none.
        hover_ = hit_test(x, y);
        if (!tabs_.empty()) {
            context_classic_override_ = shift;  // Shift+right-click opens the classic menu.
            open_menu(MenuKind::Context, POINT{ x, y }, true);
        }
        return;
    }
    invalidate();
}

void ExplorerApp::mouse_wheel(int delta, bool horizontal, bool ctrl)
{
    if (delta == 0 || settings_active_ || columns_dialog_active_ || folder_options_active_)
        return;
    // Accumulate high-resolution/sub-120 deltas per axis; reverse direction resets.
    int& acc = horizontal ? wheel_accum_h_ : wheel_accum_v_;
    if ((acc > 0 && delta < 0) || (acc < 0 && delta > 0))
        acc = 0;
    acc += delta;
    if (std::abs(acc) < 120)
        return;
    delta = (acc / 120) * 120;
    acc %= 120;
    if (terminal_visible() && pt_in(layout_.terminal_area, mouse_.x, mouse_.y)) {
        active_terminal_session().vt.scroll_lines(delta < 0 ? -3 : 3);
        invalidate();
        return;
    }
    if (ctrl && !horizontal && picker_mode_ == 0 && tabs_.empty() == false) {
        // Ctrl+wheel zooms the view size (Explorer icon-size/detail zoom sequence).
        static const core::ViewMode kZoom[] = {
            core::ViewMode::ExtraLarge, core::ViewMode::Large,    core::ViewMode::Medium,
            core::ViewMode::Small,      core::ViewMode::List,     core::ViewMode::Details,
            core::ViewMode::Tiles,      core::ViewMode::Content,
        };
        const core::ViewMode cur = tab().view;
        int idx = 5;
        for (int i = 0; i < 8; ++i)
            if (kZoom[i] == cur)
                idx = i;
        idx = std::clamp(idx + (delta > 0 ? -1 : 1), 0, 7);
        set_view(kZoom[idx]);
        return;
    }
    if (horizontal) {
        if (!tabs_.empty() && tab().view == core::ViewMode::Details && menus_.empty()) {
            const int before = detail_h_scroll_;
            scroll_detail_horizontal(delta < 0 ? S(kHScrollStep) : -S(kHScrollStep));
            if (detail_h_scroll_ != before)
                refresh_hover_after_scroll();
        }
        return;
    }
    if (show_nav_pane_ && picker_mode_ == 0 && layout_.nav_scroll_max > 0 &&
        pt_in(layout_.nav_pane, mouse_.x, mouse_.y)) {
        const int before = nav_scroll_;
        nav_scroll_ = std::clamp(nav_scroll_ + (delta < 0 ? S(48) : -S(48)), 0, layout_.nav_scroll_max);
        if (nav_scroll_ != before) {
            relayout();
            refresh_hover_after_scroll();
            invalidate();
        }
        return;
    }
    if (!menus_.empty()) {
        Menu& m = menus_.back();
        if (m.scrollable) {
            const int before = m.scroll;
            m.scroll = std::clamp(m.scroll + (delta < 0 ? S(32) : -S(32)), 0,
                                  std::max(0, m.content_h - static_cast<int>(m.rect.bottom - m.rect.top)));
            if (m.scroll != before) {
                position_menus();
                invalidate();
            }
        }
        return;
    }
    if (tabs_.empty())
        return;
    TabState& t = tab();
    UINT scroll_lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &scroll_lines, 0);
    int row_unit = S(kRowH);
    if (core::is_this_pc(t.path) && t.view != core::ViewMode::Details)
        row_unit = S(kCardH) + S(kCardGap);
    else if (is_grid_view(t.view))
        row_unit = S(grid_spec(t.view).cell_h);
    else if (t.view == core::ViewMode::Tiles)
        row_unit = S(kTileH) + S(kTileGap);
    else if (t.view == core::ViewMode::List)
        row_unit = S(kListRowH);
    else if (t.view == core::ViewMode::Content)
        row_unit = S(kTileContentH);
    const int vp_h = std::max(1, static_cast<int>(layout_.content_viewport.bottom -
                                                  layout_.content_viewport.top));
    const int step = scroll_lines == WHEEL_PAGESCROLL
                         ? vp_h
                         : row_unit * std::max<int>(1, static_cast<int>(scroll_lines));
    const int before = t.scroll_y;
    t.scroll_y += delta < 0 ? step : -step;
    clamp_scroll(t);
    if (t.scroll_y != before) {
        relayout();
        if (marquee_active_)
            update_marquee_selection();  // keep live selection in sync when wheel-scrolling a marquee
        refresh_hover_after_scroll();
        invalidate();
    }
}

void ExplorerApp::middle_click(int x, int y)
{
    if (tabs_.empty() || settings_active_ || columns_dialog_active_ || folder_options_active_)
        return;
    if (picker_mode_ != 0 && (picker_overwrite_active_ || picker_help_active_))
        return;
    if (!menus_.empty())
        close_menus();
    const Hit h = hit_test(x, y);
    if (h.kind == Hit::Kind::Tab || h.kind == Hit::Kind::TabClose) {
        if (h.index >= 0 && static_cast<size_t>(h.index) < tabs_.size())
            close_tab(h.index);
        return;
    }
    if (h.kind == Hit::Kind::Item && h.index >= 0 &&
        static_cast<size_t>(h.index) < tab().arrangement.items.size()) {
        const TabState& t = tab();
        const int idx = t.arrangement.items[static_cast<size_t>(h.index)].index;
        if (idx < 0 || static_cast<size_t>(idx) >= t.entries.size())
            return;
        const core::FileEntry entry = t.entries[static_cast<size_t>(idx)];
        if (entry.is_dir && picker_mode_ == 0) {
            open_in_new_tab(entry.path);
        } else if (!entry.is_dir && picker_mode_ == 0) {
            const core::OpResult r = platform_.open_path(entry.path);
            if (!r.ok) {
                report_operation_error(L"Unable to open item",
                                       r.error.empty() ? L"Windows could not open this item." : r.error);
            }
        }
        return;
    }
    if (h.kind == Hit::Kind::NavRow && h.index >= 0 && picker_mode_ == 0 &&
        static_cast<size_t>(h.index) < layout_.nav_rows.size()) {
        const NavRow row = layout_.nav_rows[static_cast<size_t>(h.index)];
        switch (row.kind) {
        case NavRow::Kind::Quick:
            if (row.is_file) {
                const core::OpResult r = platform_.open_path(row.path);
                if (!r.ok) {
                    report_operation_error(L"Unable to open item",
                                           r.error.empty() ? L"Windows could not open this item." : r.error);
                }
            } else {
                open_in_new_tab(row.path);
            }
            break;
        case NavRow::Kind::Home:
        case NavRow::Kind::Drive:
        case NavRow::Kind::OneDrive:
            open_in_new_tab(row.path);
            break;
        case NavRow::Kind::ThisPc:
            open_in_new_tab(core::kThisPcPath);
            break;
        default:
            break;
        }
    }
}

bool ExplorerApp::key_down(int vk, bool ctrl, bool shift, bool alt)
{
    user_interacted_ = true;
    if (item_drag_pending_ || item_drag_active_) {
        if (vk == VK_ESCAPE)
            cancel_item_drag();
        return true;
    }
    if (nav_drag_pending_ || nav_drag_active_) {
        if (vk == VK_ESCAPE)
            cancel_nav_drag();
        return true;
    }
    if (picker_mode_ != 0 && picker_overwrite_active_) {
        if (vk == VK_ESCAPE) {
            picker_overwrite_active_ = false;
            picker_overwrite_path_.clear();
            relayout();
            invalidate();
        } else if (vk == VK_RETURN) {
            picker_confirm();
        }
        return true;
    }
    if (picker_mode_ != 0 && picker_help_active_) {
        if (vk == VK_ESCAPE || vk == VK_RETURN || vk == VK_SPACE) {
            picker_help_active_ = false;
            relayout();
            invalidate();
        }
        return true;
    }
    if (folder_options_active_) {
        if (vk == VK_ESCAPE) {
            close_folder_options();
        } else if (vk == VK_TAB) {
            folder_options_move_focus(shift ? -1 : 1);
        } else if (vk == VK_RETURN) {
            if (!folder_options_focus_visible_ && folder_options_dirty())
                folder_options_apply();
            if (!folder_options_focus_visible_)
                close_folder_options();
            else
                folder_options_activate_focus();
        } else if (vk == VK_SPACE) {
            if (folder_options_focus_visible_)
                folder_options_activate_focus();
            else
                folder_options_move_focus(1);
        } else if (vk == VK_LEFT || vk == VK_UP) {
            folder_options_move_focus(-1);
        } else if (vk == VK_RIGHT || vk == VK_DOWN) {
            folder_options_move_focus(1);
        }
        return true;
    }
    if (columns_dialog_active_) {
        if (vk == VK_ESCAPE) {
            close_columns_dialog();
        } else if (vk == VK_TAB) {
            columns_dialog_move_focus(shift ? -1 : 1);
        } else if (vk == VK_LEFT || vk == VK_UP) {
            columns_dialog_move_focus(-1);
        } else if (vk == VK_RIGHT || vk == VK_DOWN) {
            columns_dialog_move_focus(1);
        } else if (vk == VK_SPACE) {
            if (columns_dialog_focus_visible_ && columns_dialog_focus_ >= 0)
                columns_dialog_activate_focus();
            else
                columns_dialog_move_focus(1);
        } else if (vk == VK_RETURN) {
            if (columns_dialog_focus_visible_ && columns_dialog_focus_ >= 0)
                columns_dialog_activate_focus();
            else
                apply_columns_dialog();
        }
        return true;
    }
    if (settings_active_) {
        if (vk == VK_ESCAPE) {
            close_settings();
        } else if (vk == VK_TAB) {
            settings_move_focus(shift ? -1 : 1);
        } else if (vk == VK_RETURN || vk == VK_SPACE) {
            settings_activate_focus();
        } else if (vk == VK_LEFT || vk == VK_UP) {
            settings_move_focus(-1);
        } else if (vk == VK_RIGHT || vk == VK_DOWN) {
            settings_move_focus(1);
        }
        return true;
    }
    if (column_resize_active_ || (header_press_active_ && header_drag_active_) || hscroll_drag_active_ ||
        scroll_drag_active_ || pane_resize_active_ || nav_resize_active_ || usage_drag_active_) {
        if (vk == VK_ESCAPE) {
            if (column_resize_active_) {
                if (core::ColumnPref* pref = column_pref(column_resize_id_))
                    pref->width = column_resize_start_width_;
                column_resize_active_ = false;
                relayout();
            }
            if (pane_resize_active_) {
                if (pane_resize_preview_)
                    preview_width_ = pane_resize_start_w_;
                else
                    pane_width_ = pane_resize_start_w_;
                pane_resize_active_ = false;
                relayout();
            }
            if (nav_resize_active_) {
                nav_width_ = nav_resize_start_w_;
                nav_resize_active_ = false;
                relayout();
            }
            if (usage_drag_active_) {
                usage_height_ = usage_drag_start_h_;
                usage_drag_active_ = false;
                relayout();
            }
            if (header_press_active_) {
                header_press_active_ = false;
                header_drag_active_ = false;
                header_drop_index_ = -1;
            }
            hscroll_drag_active_ = false;
            scroll_drag_active_ = false;
            hover_ = Hit{};
            invalidate();
        }
        return true;
    }
    if (rename_active_ && menus_.empty()) {
        if (vk == VK_RETURN)
            commit_rename();
        else if (vk == VK_ESCAPE)
            cancel_rename();
        else if (ctrl && !alt && vk == 'A')
            edit_select_all();
        else if (ctrl && !alt && vk == 'C')
            edit_copy_or_cut(false);
        else if (ctrl && !alt && vk == 'X')
            edit_copy_or_cut(true);
        else if ((ctrl && !alt && vk == 'V') || (shift && !ctrl && !alt && vk == VK_INSERT))
            paste_text_into_active_edit();
        else if (!ctrl && !alt &&
                 (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_HOME || vk == VK_END || vk == VK_DELETE)) {
            const size_t len = rename_text_.size();
            const size_t sel = rename_replace_ ? std::min(rename_sel_len_, len) : 0;
            if (vk == VK_DELETE) {
                if (sel > 0) {
                    rename_text_.erase(0, sel);
                    rename_replace_ = false;
                    rename_sel_len_ = 0;
                    rename_cursor_ = 0;
                } else if (rename_cursor_ < len) {
                    rename_text_.erase(rename_cursor_, 1);
                }
            } else if (vk == VK_HOME) {
                rename_cursor_ = 0;
                rename_replace_ = false;
                rename_sel_len_ = 0;
            } else if (vk == VK_END) {
                rename_cursor_ = len;
                rename_replace_ = false;
                rename_sel_len_ = 0;
            } else {
                const bool left = vk == VK_LEFT;
                if (sel > 0) {
                    rename_cursor_ = left ? 0 : sel;
                    rename_replace_ = false;
                    rename_sel_len_ = 0;
                } else if (left && rename_cursor_ > 0) {
                    --rename_cursor_;
                } else if (!left && rename_cursor_ < len) {
                    ++rename_cursor_;
                }
            }
            reset_caret_clock();
            invalidate_caret();
        }
        return true;
    }
    if (marquee_active_) {
        if (vk == VK_ESCAPE) {
            cancel_marquee();
            return true;
        }
    }
    if (!menus_.empty()) {
        if (vk == VK_ESCAPE) {
            if (menus_.size() > 1) {
                open_submenu(MenuKind::None);
            } else {
                close_menus();
            }
            return true;
        }
        if (vk == VK_DOWN || vk == VK_UP) {
            menu_move_focus(vk == VK_DOWN ? 1 : -1);
            return true;
        }
        if (vk == VK_HOME || vk == VK_END) {
            menu_move_focus(vk == VK_HOME ? -100000 : 100000);
            return true;
        }
        if (vk == VK_RIGHT) {
            if (hover_.kind == Hit::Kind::MenuItem || hover_.kind == Hit::Kind::SubMenuItem) {
                const int level = hover_.kind == Hit::Kind::MenuItem ? 0 : hover_.level;
                if (level >= 0 && static_cast<size_t>(level) < menus_.size() && hover_.index >= 0 &&
                    static_cast<size_t>(hover_.index) < menus_[static_cast<size_t>(level)].items.size()) {
                    const MenuItem& it =
                        menus_[static_cast<size_t>(level)].items[static_cast<size_t>(hover_.index)];
                    if (it.enabled && it.submenu != MenuKind::None)
                        open_submenu(it.submenu, true, hover_.index, level);
                }
            }
            return true;
        }
        if (vk == VK_LEFT) {
            if (menus_.size() > 1)
                open_submenu(MenuKind::None);
            return true;
        }
        if (vk == VK_RETURN || vk == VK_SPACE) {
            menu_activate_hover();
            return true;
        }
        return true;
    }
    // Terminal pane owns the keyboard while it is visible and focused: every key is consumed
    // here so list shortcuts (Delete/F2/Ctrl+A/C/V/arrows...) never fire behind or type into
    // a hidden terminal (terminal_focus_ is cleared whenever the pane is hidden).
    if (terminal_visible() && terminal_focus_) {
        terminal_key(vk, ctrl, shift, alt);
        invalidate_caret();
        return true;
    }
    if (picker_mode_ != 0 && picker_field_focus_) {
        if (vk == VK_RETURN) {
            picker_field_focus_ = false;
            picker_field_replace_ = false;
            picker_confirm();
        } else if (vk == VK_ESCAPE) {
            picker_field_focus_ = false;
            picker_field_replace_ = false;
            invalidate();
        } else if (vk == VK_TAB) {
            picker_field_focus_ = false;
            picker_field_replace_ = false;
            invalidate();
        } else if (ctrl && !alt && vk == 'A') {
            edit_select_all();
        } else if (ctrl && !alt && vk == 'C') {
            edit_copy_or_cut(false);
        } else if (ctrl && !alt && vk == 'X') {
            edit_copy_or_cut(true);
        } else if ((ctrl && !alt && vk == 'V') || (shift && !ctrl && !alt && vk == VK_INSERT)) {
            paste_text_into_active_edit();
        }
        // Text field owns key input while focused; printable characters arrive via char_input.
        return true;
    }
    if (path_edit_active_) {
        if (vk == VK_RETURN)
            commit_path_edit();
        else if (vk == VK_ESCAPE)
            cancel_path_edit();
        else if (ctrl && !alt && vk == 'A')
            edit_select_all();
        else if (ctrl && !alt && vk == 'C')
            edit_copy_or_cut(false);
        else if (ctrl && !alt && vk == 'X')
            edit_copy_or_cut(true);
        else if ((ctrl && !alt && vk == 'V') || (shift && !ctrl && !alt && vk == VK_INSERT))
            paste_text_into_active_edit();
        else if ((vk == VK_F6 || vk == VK_TAB) && !ctrl && !alt) {
            // Leave the address field back to the list (F6/Tab region traversal).
            cancel_path_edit();
            nav_focus_ = -1;
        } else if (ctrl && !alt && (vk == 'E' || vk == 'F')) {
            // Ctrl+E / Ctrl+F jump from the address bar to the search box (Explorer).
            path_edit_active_ = false;
            path_edit_replace_ = false;
            begin_search();
        }
        return true;
    }
    if (search_focus_ && vk == VK_RETURN) {
        apply_search_change();
        reset_caret_clock();
        invalidate();
        return true;
    }
    if (search_focus_ && vk == VK_ESCAPE) {
        end_search_focus(true);
        return true;
    }
    if (search_focus_ && ctrl && !alt && vk == 'A') {
        edit_select_all();
        return true;
    }
    if (search_focus_ && ctrl && !alt && vk == 'C') {
        edit_copy_or_cut(false);
        return true;
    }
    if (search_focus_ && ctrl && !alt && vk == 'X') {
        edit_copy_or_cut(true);
        return true;
    }
    if (search_focus_ && ((ctrl && !alt && vk == 'V') || (shift && !ctrl && !alt && vk == VK_INSERT))) {
        paste_text_into_active_edit();
        return true;
    }
    if (search_focus_ && vk == VK_TAB && !ctrl && !alt) {
        search_focus_ = false;
        search_replace_ = false;
        if (search_pending_ && !tab().search.empty())
            apply_search_change();
        relayout();
        invalidate();
        return true;
    }
    // Ctrl+L / Alt+D move from the search box straight to the address bar (Explorer).
    if (search_focus_ && ((ctrl && !alt && vk == 'L') || (alt && !ctrl && vk == 'D'))) {
        if (search_pending_ && !tab().search.empty())
            apply_search_change();
        search_focus_ = false;
        search_replace_ = false;
        begin_path_edit();
        return true;
    }
    // The focused search box owns every editing/navigation key: no file-list shortcuts
    // (Delete/F2/Ctrl+A/C/X/V/arrows/Home/End/Enter etc.) may fire while editing the query.
    if (search_focus_)
        return true;
    if (picker_mode_ != 0 && vk == VK_ESCAPE) {
        picker_finish_cancel();
        return true;
    }
    if (tabs_.empty())
        return false;

    // F6 / Tab region traversal (main view): content <-> navigation pane <-> address bar.
    // Picker mode keeps its own focus model (field/buttons) and is left untouched.
    if ((vk == VK_F6 || vk == VK_TAB) && !ctrl && !alt && picker_mode_ == 0) {
        if (nav_focus_ >= 0) {
            nav_focus_ = -1;
            if (vk == VK_F6)
                begin_path_edit();  // content -> nav -> address -> content
            invalidate();
            return true;
        }
        if (vk == VK_F6 && shift) {
            begin_path_edit();  // Shift+F6 from the list jumps to the address bar
            return true;
        }
        if (show_nav_pane_ && !layout_.nav_rows.empty()) {
            int focus = 0;
            for (size_t i = 0; i < layout_.nav_rows.size(); ++i) {
                if (layout_.nav_rows[i].selected) {
                    focus = static_cast<int>(i);
                    break;
                }
            }
            nav_focus_ = focus;
            preview_focus_ = false;
            // Keep the newly focused row inside the scrolled nav viewport.
            const RECT roi = layout_.nav_pane;
            const RECT rr = layout_.nav_rows[static_cast<size_t>(focus)].rect;
            if (rr.top < roi.top)
                nav_scroll_ = std::max(0, nav_scroll_ - static_cast<int>(roi.top - rr.top) - S(4));
            else if (rr.bottom > roi.bottom)
                nav_scroll_ += static_cast<int>(rr.bottom - roi.bottom) + S(4);
            relayout();
            invalidate();
            return true;
        }
        begin_path_edit();
        return true;
    }

    // Navigation pane keyboard focus: Up/Down move between rows, Home/End jump, Right/Left expand
    // or collapse This PC (Left on a drive row returns to This PC), Enter/Space opens the row.
    if (nav_focus_ >= 0) {
        const int rows = static_cast<int>(layout_.nav_rows.size());
        if (!show_nav_pane_ || rows <= 0) {
            nav_focus_ = -1;
        } else if (!ctrl && !alt) {
            nav_focus_ = std::clamp(nav_focus_, 0, rows - 1);
            auto ensure_nav_visible = [&]() {
                const RECT roi = layout_.nav_pane;
                const RECT row = layout_.nav_rows[static_cast<size_t>(nav_focus_)].rect;
                if (row.top < roi.top)
                    nav_scroll_ = std::max(0, nav_scroll_ - static_cast<int>(roi.top - row.top) - S(4));
                else if (row.bottom > roi.bottom)
                    nav_scroll_ += static_cast<int>(row.bottom - roi.bottom) + S(4);
            };
            if (vk == VK_DOWN || vk == VK_UP) {
                const int next = std::clamp(nav_focus_ + (vk == VK_DOWN ? 1 : -1), 0, rows - 1);
                if (next != nav_focus_) {
                    nav_focus_ = next;
                    ensure_nav_visible();
                    relayout();
                    invalidate();
                }
                return true;
            }
            if (vk == VK_HOME || vk == VK_END) {
                const int next = vk == VK_HOME ? 0 : rows - 1;
                if (next != nav_focus_) {
                    nav_focus_ = next;
                    ensure_nav_visible();
                    relayout();
                    invalidate();
                }
                return true;
            }
            if (vk == VK_RIGHT) {
                const NavRow& row = layout_.nav_rows[static_cast<size_t>(nav_focus_)];
                if (row.kind == NavRow::Kind::ThisPc && !this_pc_expanded_) {
                    this_pc_expanded_ = true;
                    relayout();
                    invalidate();
                }
                return true;
            }
            if (vk == VK_LEFT) {
                const NavRow& row = layout_.nav_rows[static_cast<size_t>(nav_focus_)];
                if (row.kind == NavRow::Kind::ThisPc && this_pc_expanded_) {
                    this_pc_expanded_ = false;
                    relayout();
                    invalidate();
                } else if (row.kind == NavRow::Kind::Drive) {
                    for (size_t i = 0; i < layout_.nav_rows.size(); ++i) {
                        if (layout_.nav_rows[i].kind == NavRow::Kind::ThisPc) {
                            nav_focus_ = static_cast<int>(i);
                            invalidate();
                            break;
                        }
                    }
                } else if (row.kind != NavRow::Kind::ThisPc) {
                    nav_focus_ = -1;  // left on a root-level row returns focus to the list
                    invalidate();
                }
                return true;
            }
            if (vk == VK_RETURN || vk == VK_SPACE) {
                const Hit act{ Hit::Kind::NavRow, nav_focus_ };
                activate_hit(act, false, false, false);
                invalidate();
                return true;
            }
            if (vk == VK_ESCAPE) {
                nav_focus_ = -1;
                invalidate();
                return true;
            }
            if (vk == VK_F2 || vk == VK_DELETE)
                return true;  // list-item edit/delete stay inert while the tree owns the keyboard
        }
    }

    // Preview pane focus: Left/Right switch the active preview item without changing the grid
    // selection (carousel wraps; counter updates); Esc returns focus to the list. Every other
    // key is consumed here so list actions (Delete/F2/arrows/Enter) never fire behind the pane.
    if (preview_pane_ && preview_focus_) {
        if (vk == VK_LEFT) {
            if (preview_count() > 1)
                step_preview(-1);
            return true;
        }
        if (vk == VK_RIGHT) {
            if (preview_count() > 1)
                step_preview(1);
            return true;
        }
        if (vk == VK_ESCAPE) {
            preview_focus_ = false;
            invalidate();
            return true;
        }
        return true;
    }

    // Keyboard-invoked context menu (Apps key or Shift+F10): anchored to the selected item
    // (or the content viewport corner), clamped/flipped exactly like a right-click menu.
    if (vk == VK_APPS || (vk == VK_F10 && shift && !ctrl && !alt)) {
        context_classic_override_ = shift;  // Shift+F10 opens the classic menu.
        open_context_menu_keyboard();
        return true;
    }

    auto cycle_tab = [&](int delta) {
        const int n = static_cast<int>(tabs_.size());
        if (picker_mode_ != 0 || n < 2)
            return;
        activate_tab(((active_ + delta) % n + n) % n);
    };
    if (ctrl && !alt && shift) {
        if (vk == 'N') {
            cmd_new_folder();
            return true;
        }
        if (vk == 'T') {
            reopen_closed_tab();
            return true;
        }
        if (vk == 'C') {
            cmd_copy_path();
            return true;
        }
        if (vk == 'E') {
            // Expand the navigation tree down to the current folder and keep it visible.
            if (show_nav_pane_ && !tabs_.empty()) {
                this_pc_expanded_ = true;
                const RECT roi = layout_.nav_pane;
                for (const auto& row : layout_.nav_rows) {
                    if (!core::iequals(row.path, tab().path))
                        continue;
                    if (row.rect.top < roi.top)
                        nav_scroll_ = std::max(0, nav_scroll_ - static_cast<int>(roi.top - row.rect.top) - S(4));
                    else if (row.rect.bottom > roi.bottom)
                        nav_scroll_ += static_cast<int>(row.rect.bottom - roi.bottom) + S(4);
                    break;
                }
                relayout();
                invalidate();
            }
            return true;
        }
        if (vk >= '1' && vk <= '8') {
            static const core::ViewMode kViewByKey[] = {
                core::ViewMode::ExtraLarge, core::ViewMode::Large, core::ViewMode::Medium,
                core::ViewMode::Small, core::ViewMode::List, core::ViewMode::Details,
                core::ViewMode::Tiles, core::ViewMode::Content,
            };
            set_view(kViewByKey[static_cast<size_t>(vk - '1')]);
            return true;
        }
    }
    if (ctrl && !alt) {
        if (vk == VK_TAB) {
            cycle_tab(shift ? -1 : 1);
            return true;
        }
        if (vk == VK_NEXT) {
            cycle_tab(1);
            return true;
        }
        if (vk == VK_PRIOR) {
            cycle_tab(-1);
            return true;
        }
        switch (vk) {
        case '1': case '2': case '3': case '4': case '5':
        case '6': case '7': case '8': case '9': {
            // Win11: Ctrl+1..8 activates that tab, Ctrl+9 activates the last tab.
            if (picker_mode_ == 0 && !tabs_.empty()) {
                const int n = static_cast<int>(tabs_.size());
                const int idx = vk == '9' ? n - 1 : (vk - '1');
                if (idx >= 0 && idx < n)
                    activate_tab(idx);
            }
            return true;
        }
        case 'E':
        case 'F': begin_search(); return true;
        case 'Z':
            if (platform_.can_undo_delete())
                execute_command(Command::CtxUndoDelete, 0);
            return true;
        case 'A': {
            TabState& t = tab();
            core::select_all_items(t.selected, static_cast<int>(t.arrangement.items.size()));
            t.anchor = t.arrangement.items.empty() ? -1 : 0;
            enforce_picker_single_selection();
            update_preview_text();
            relayout();
            invalidate();
            return true;
        }
        case 'C': copy_selection(false); return true;
        case 'X': copy_selection(true); return true;
        case 'V': paste_clipboard(); return true;
        case 'D':
            if (picker_mode_ == 0)
                request_delete(false);
            return true;
        case 'L': begin_path_edit(); return true;
        case 'N':
            if (picker_mode_ == 0)
                platform_.open_new_window(tab().path);
            return true;
        case 'T': if (picker_mode_ == 0) new_tab(); return true;
        case 'W': if (picker_mode_ == 0) close_tab(active_); return true;
        case VK_ADD:
        case VK_OEM_PLUS:
            if (!tabs_.empty() && tab().view == core::ViewMode::Details)
                execute_command(Command::ColumnSizeAllToFit, 0);
            return true;
        default: break;
        }
    }
    if (alt && !ctrl) {
        switch (vk) {
        case VK_LEFT: go_back(); return true;
        case VK_RIGHT: go_forward(); return true;
        case VK_UP: go_up(); return true;
        case VK_RETURN: properties_selected(); return true;
        case 'D': begin_path_edit(); return true;
        case 'P':
            if (shift)
                toggle_details_pane();
            else
                toggle_preview_pane();
            return true;
        default: break;
        }
    }
    switch (vk) {
    case VK_BACK:
        if (picker_mode_ == 0)
            go_back();
        return true;
    case VK_F2: begin_rename(); return true;
    case VK_F3: begin_search(); return true;
    case VK_F4: begin_path_edit(); return true;
    case VK_F5: refresh(); return true;
    case VK_SPACE: {
        TabState& t = tab();
        const int idx = t.anchor >= 0 ? t.anchor : core::first_selected(t.selected);
        if (idx >= 0 && static_cast<size_t>(idx) < t.arrangement.items.size())
            select_arrangement_item(idx, true, false);
        return true;
    }
    case VK_DELETE: request_delete(shift); return true;
    case VK_RETURN: open_selected(); return true;
    case VK_ESCAPE:
        if (!tab().search.empty() || search_focus_)
            end_search_focus(true);
        else if (clipboard_cut_ && has_clipboard_) {
            std::vector<std::wstring> paths;
            bool cut = false;
            if (platform_.get_clipboard_files(paths, cut) && cut)
                platform_.set_clipboard_files(paths, false);
            clipboard_cut_ = false;
            set_notice(L"Cut canceled.");
        } else if (!notice_.empty())
            clear_notice();
        return true;
    case VK_LEFT: move_selection(-1, 0, shift); return true;
    case VK_RIGHT: move_selection(1, 0, shift); return true;
    case VK_UP: move_selection(0, -1, shift); return true;
    case VK_DOWN: move_selection(0, 1, shift); return true;
    case VK_HOME: move_selection(0, -100000, shift); return true;
    case VK_END: move_selection(0, 100000, shift); return true;
    case VK_PRIOR:
    case VK_NEXT: {
        const TabState& t = tab();
        const RECT vp = layout_.content_viewport;
        const int vp_h = std::max(1, static_cast<int>(vp.bottom - vp.top));
        int row_h = compact_view_ ? 24 : kRowH;
        if (core::is_this_pc(t.path) && t.view != core::ViewMode::Details)
            row_h = kCardH + kCardGap;
        else if (is_grid_view(t.view)) row_h = grid_spec(t.view).cell_h;
        else if (t.view == core::ViewMode::Tiles) row_h = kTileH + kTileGap;
        else if (t.view == core::ViewMode::List) row_h = kListRowH;
        else if (t.view == core::ViewMode::Content) row_h = kTileContentH;
        const int rows = std::max(1, vp_h / std::max(1, S(row_h)));
        move_selection(0, vk == VK_NEXT ? rows : -rows, shift);
        return true;
    }
    default:
        break;
    }
    return false;
}

void ExplorerApp::char_input(wchar_t ch)
{
    user_interacted_ = true;
    if (settings_active_ || columns_dialog_active_ || folder_options_active_ || !menus_.empty())
        return;
    if (picker_mode_ != 0 && (picker_overwrite_active_ || picker_help_active_))
        return;
    if (terminal_visible() && terminal_focus_) {
        if (ch >= 32 && ch != 127)
            terminal_char(ch);
        return;
    }
    if (picker_mode_ != 0 && picker_field_focus_) {
        if (ch == L'\b') {
            if (picker_field_replace_) {
                picker_field_text_.clear();
                picker_field_replace_ = false;
            } else if (!picker_field_text_.empty()) {
                picker_field_text_.pop_back();
            }
        } else if (ch >= 32 && ch != 127) {
            if (picker_field_replace_) {
                picker_field_text_.clear();
                picker_field_replace_ = false;
            }
            picker_field_text_.push_back(ch);
        }
        picker_field_edited_ = true;
        reset_caret_clock();
        invalidate();
        return;
    }
    if (picker_mode_ != 0 && !search_focus_ && !path_edit_active_ && !rename_active_ &&
        ch >= 32 && ch != 127) {
        // Typing while the list has focus redirects to the file/folder field (replaces current name).
        picker_field_focus_ = true;
        picker_field_text_.assign(1, ch);
        picker_field_replace_ = false;
        picker_field_edited_ = true;
        reset_caret_clock();
        invalidate();
        return;
    }
    if (rename_active_) {
        if (ch == L'\b') {
            if (rename_replace_) {
                const size_t sel_len = std::min(rename_sel_len_, rename_text_.size());
                rename_text_.erase(0, sel_len);
                rename_replace_ = false;
                rename_sel_len_ = 0;
                rename_cursor_ = 0;
            } else if (rename_cursor_ > 0 && rename_cursor_ <= rename_text_.size()) {
                rename_text_.erase(rename_cursor_ - 1, 1);
                --rename_cursor_;
            }
        } else if (ch >= 32 && ch != 127) {
            if (rename_replace_) {
                // Replace the selected prefix in place; a trailing extension stays after it.
                const size_t sel_len = std::min(rename_sel_len_, rename_text_.size());
                rename_text_.erase(0, sel_len);
                rename_text_.insert(0, 1, ch);
                rename_replace_ = false;
                rename_sel_len_ = 0;
                rename_cursor_ = 1;
            } else {
                if (rename_cursor_ > rename_text_.size())
                    rename_cursor_ = rename_text_.size();
                rename_text_.insert(rename_cursor_, 1, ch);
                ++rename_cursor_;
            }
        }
        reset_caret_clock();
        invalidate();
        return;
    }
    if (path_edit_active_) {
        if (ch == L'\b') {
            if (path_edit_replace_) {
                path_edit_text_.clear();
                path_edit_replace_ = false;
            } else if (!path_edit_text_.empty()) {
                path_edit_text_.pop_back();
            }
        } else if (ch >= 32 && ch != 127) {
            if (path_edit_replace_) {
                path_edit_text_.clear();
                path_edit_replace_ = false;
            }
            path_edit_text_.push_back(ch);
        }
        reset_caret_clock();
        relayout();
        invalidate();
        return;
    }
    if (search_focus_ && !tabs_.empty()) {
        TabState& t = tab();
        // Non-aggressive search: typing edits the query only; pressing Enter or clicking the
        // magnifier commits the search. Clearing to empty restores the folder immediately.
        if (ch == L'\b') {
            if (search_replace_) {
                t.search.clear();
                search_replace_ = false;
            } else {
                if (t.search.empty())
                    return;
                t.search.pop_back();
            }
            t.scroll_y = 0;
            if (t.search.empty()) {
                apply_search_change();
            } else {
                search_pending_ = true;
            }
        } else if (ch >= 32 && ch != 127) {
            if (search_replace_) {
                t.search.clear();
                search_replace_ = false;
            }
            t.search.push_back(ch);
            t.scroll_y = 0;
            search_pending_ = true;
        }
        reset_caret_clock();
        invalidate();
        return;
    }
    if (picker_mode_ == 0 && !search_focus_ && nav_focus_ >= 0 && show_nav_pane_ && ch >= 32 &&
        ch != 127) {
        // Type-ahead over the focused navigation pane: jump to the next row starting with ch
        // (repeating the same letter cycles to the following match, wrapping at the end).
        const int rows = static_cast<int>(layout_.nav_rows.size());
        if (rows > 0) {
            const wchar_t lower = static_cast<wchar_t>(std::towlower(ch));
            const bool repeat_same = nav_typeahead_char_ == lower;
            const int start = std::clamp(nav_focus_, 0, rows - 1);
            for (int step = 0; step < rows; ++step) {
                const int i = repeat_same ? (start + 1 + step) % rows : (start + step) % rows;
                const std::wstring& label = layout_.nav_rows[static_cast<size_t>(i)].label;
                if (!label.empty() && static_cast<wchar_t>(std::towlower(label[0])) == lower) {
                    const RECT roi = layout_.nav_pane;
                    const RECT rr = layout_.nav_rows[static_cast<size_t>(i)].rect;
                    if (rr.top < roi.top)
                        nav_scroll_ = std::max(0, nav_scroll_ - static_cast<int>(roi.top - rr.top) - S(4));
                    else if (rr.bottom > roi.bottom)
                        nav_scroll_ += static_cast<int>(rr.bottom - roi.bottom) + S(4);
                    nav_focus_ = i;
                    nav_typeahead_char_ = lower;
                    relayout();
                    invalidate();
                    break;
                }
            }
        }
        return;
    }
    if (picker_mode_ == 0 && !search_focus_ && !tabs_.empty() && ch >= 32 && ch != 127)
        apply_typeahead(ch);
}

void ExplorerApp::activate_hit(const Hit& h, bool ctrl, bool shift, bool double_click, bool alt)
{
    // Window chrome never depends on open tabs/overlays.
    if (h.kind == Hit::Kind::CaptionMin) {
        if (on_window_cmd_) on_window_cmd_(0);
        return;
    }
    if (h.kind == Hit::Kind::CaptionMax) {
        if (on_window_cmd_) on_window_cmd_(1);
        return;
    }
    if (h.kind == Hit::Kind::CaptionClose) {
        if (on_window_cmd_) on_window_cmd_(2);
        return;
    }
    if (tabs_.empty())
        return;
    TabState& t = tab();
    const bool this_pc = core::is_this_pc(t.path);
    const size_t sel = core::selected_count(t.selected);
    const bool has_sel = sel > 0 && !this_pc;

    switch (h.kind) {
    case Hit::Kind::Tab:
        activate_tab(h.index);
        return;
    case Hit::Kind::TabClose:
        close_tab(h.index);
        return;
    case Hit::Kind::NewTab:
        new_tab();
        return;
    case Hit::Kind::Back:
        go_back();
        return;
    case Hit::Kind::Forward:
        go_forward();
        return;
    case Hit::Kind::Up:
        go_up();
        return;
    case Hit::Kind::Refresh:
        refresh();
        return;
    case Hit::Kind::Address:
        begin_path_edit();
        return;
    case Hit::Kind::Crumb:
        if (h.index < 0) {
            search_focus_ = false;
            cancel_rename();
            navigate(core::kThisPcPath);
        } else if (static_cast<size_t>(h.index) < layout_.crumbs.size()) {
            const Crumb c = layout_.crumbs[static_cast<size_t>(h.index)];
            if (c.is_ellipsis) {
                // "…" hides ancestor segments: its click opens the hidden-ancestor dropdown.
                open_crumb_drop(h.index, POINT{ static_cast<int>(c.rect.left),
                                                static_cast<int>(c.rect.bottom) + S(2) });
            } else if (!c.path.empty()) {
                search_focus_ = false;
                cancel_rename();
                open_folder_target(c.path);
            }
        }
        return;
    case Hit::Kind::CrumbChevron: {
        // The ">" before a crumb lists its sibling folders; the trailing ">" lists subfolders of
        // the current folder (Explorer's breadcrumb dropdown).
        if (h.index >= 0 && static_cast<size_t>(h.index) <= layout_.crumbs.size()) {
            RECT slot = layout_.crumb_trailing_chevron;
            if (static_cast<size_t>(h.index) < layout_.crumbs.size())
                slot = layout_.crumbs[static_cast<size_t>(h.index)].chevron;
            open_crumb_drop(h.index, POINT{ static_cast<int>(slot.left),
                                            static_cast<int>(slot.bottom) + S(2) });
        }
        return;
    }
    case Hit::Kind::Search:
        begin_search();
        return;
    case Hit::Kind::SearchGo:
        if (tabs_.empty())
            return;
        search_focus_ = true;
        reset_caret_clock();
        apply_search_change();
        invalidate();
        return;
    case Hit::Kind::SearchClear:
        t.search.clear();
        t.scroll_y = 0;
        search_focus_ = true;
        reset_caret_clock();
        apply_search_change();
        invalidate();
        return;
    case Hit::Kind::CmdNew:
        open_anchored_menu(MenuKind::New);
        return;
    case Hit::Kind::CmdCut:
        if (has_sel) copy_selection(true);
        return;
    case Hit::Kind::CmdCopy:
        if (has_sel) copy_selection(false);
        return;
    case Hit::Kind::CmdPaste:
        if (!this_pc) paste_clipboard();
        return;
    case Hit::Kind::CmdRename:
        if (has_sel && sel == 1) begin_rename();
        return;
    case Hit::Kind::CmdShare:
        if (has_sel) set_notice(L"Sharing is not available in this build.");
        return;
    case Hit::Kind::CmdDelete:
        if (has_sel) request_delete(shift);
        return;
    case Hit::Kind::CmdEmptyBin:
        if (cmd_empty_bin_enabled()) execute_command(Command::EmptyRecycleBin);
        return;
    case Hit::Kind::CmdRestoreAll:
        if (cmd_restore_all_enabled()) execute_command(Command::RestoreAllRecycle);
        return;
    case Hit::Kind::CmdSetBg:
        if (layout_.show_image_actions) set_background_selected();
        return;
    case Hit::Kind::CmdRotateLeft:
        if (layout_.show_image_actions) rotate_selected(true);
        return;
    case Hit::Kind::CmdRotateRight:
        if (layout_.show_image_actions) rotate_selected(false);
        return;
    case Hit::Kind::CmdExtractAll:
        if (layout_.show_zip_actions) cmd_extract_selected();
        return;
    case Hit::Kind::CmdSort:
        if (rect_has_area(layout_.btn_sort)) open_anchored_menu(MenuKind::Sort);
        return;
    case Hit::Kind::CmdView:
        if (rect_has_area(layout_.btn_view)) open_anchored_menu(MenuKind::View);
        return;
    case Hit::Kind::CmdMore:
        open_anchored_menu(MenuKind::More);
        return;
    case Hit::Kind::CmdPreview:
        toggle_preview_pane();
        return;
    case Hit::Kind::CmdTerminal:
        if (rect_has_area(layout_.btn_terminal))
            toggle_terminal_pane();
        return;
    case Hit::Kind::TerminalClose:
        close_terminal_pane();
        return;
    case Hit::Kind::TerminalPane:
        terminal_focus_ = true;
        preview_focus_ = false;
        reset_terminal_caret_clock();
        invalidate();
        return;
    case Hit::Kind::NavChevron:
        if (h.index >= 0 && static_cast<size_t>(h.index) < layout_.nav_rows.size()) {
            nav_focus_ = h.index;
            const NavRow& row = layout_.nav_rows[static_cast<size_t>(h.index)];
            if (row.kind == NavRow::Kind::ThisPc) {
                this_pc_expanded_ = !this_pc_expanded_;
                relayout();
                invalidate();
            }
        }
        return;
    case Hit::Kind::NavRow:
        if (h.index >= 0 && static_cast<size_t>(h.index) < layout_.nav_rows.size()) {
            nav_focus_ = h.index;
            const NavRow row = layout_.nav_rows[static_cast<size_t>(h.index)];
            switch (row.kind) {
            case NavRow::Kind::Quick:
                search_focus_ = false;
                cancel_rename();
                if (row.is_file) {
                    const core::OpResult r = platform_.open_path(row.path);
                    if (!r.ok) {
                        report_operation_error(L"Unable to open item",
                                               r.error.empty() ? L"Windows could not open this item." : r.error);
                    }
                } else {
                    open_folder_target(row.path);
                }
                break;
            case NavRow::Kind::Home:
            case NavRow::Kind::Drive:
            case NavRow::Kind::OneDrive:
                search_focus_ = false;
                cancel_rename();
                open_folder_target(row.path);
                break;
            case NavRow::Kind::ThisPc:
                this_pc_expanded_ = true;
                search_focus_ = false;
                cancel_rename();
                navigate(core::kThisPcPath);
                break;
            case NavRow::Kind::Network:
                platform_.open_shell_folder(L"shell:NetworkPlacesFolder");
                break;
            case NavRow::Kind::Recycle:
                search_focus_ = false;
                cancel_rename();
                navigate(core::kRecycleBinPath);
                break;
            }
        }
        return;
    case Hit::Kind::DetailSelectAll:
        cmd_toggle_select_all();
        return;
    case Hit::Kind::DetailHeader:
        if (h.index >= 0 && static_cast<size_t>(h.index) < layout_.detail_cols.size()) {
            const DetailCol& col = layout_.detail_cols[static_cast<size_t>(h.index)];
            if (!col.sortable)
                return;
            const core::SortField field = col.field;
            if (t.sort == field) {
                set_sort_dir(t.dir == core::SortDirection::Ascending ? core::SortDirection::Descending
                                                                     : core::SortDirection::Ascending);
            } else {
                set_sort(field);
            }
        }
        return;
    case Hit::Kind::StatusDetails:
        cmd_status_details();
        return;
    case Hit::Kind::StatusLarge:
        cmd_status_large();
        return;
    case Hit::Kind::PreviewPrev:
        step_preview(-1);
        return;
    case Hit::Kind::PreviewNext:
        step_preview(1);
        return;
    case Hit::Kind::PreviewPane:
        preview_focus_ = true;
        invalidate();
        return;
    case Hit::Kind::Item:
        if (h.index < 0 || static_cast<size_t>(h.index) >= t.arrangement.items.size())
            return;
        if (double_click && alt) {
            // Alt+double-click opens Properties for the clicked item (Windows Explorer).
            select_arrangement_item(h.index, false, false);
            properties_selected();
        } else if (double_click || (single_click_ && !ctrl && !shift && picker_mode_ == 0)) {
            // "Find the one I want, double-click, open only that one": collapse the selection
            // to the clicked item (unless Ctrl-additive) and open only it. In single-click mode
            // a plain click opens the item; Ctrl/Shift still extend the selection.
            if (!ctrl)
                select_arrangement_item(h.index, false, false);
            open_item(h.index);
        } else {
            select_arrangement_item(h.index, ctrl, shift);
        }
        return;
    default:
        return;
    }
}

}  // namespace ui
