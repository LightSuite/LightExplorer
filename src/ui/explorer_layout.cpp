#include "explorer_app.h"
#include "metrics.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace ui {

using namespace metrics;

int ExplorerApp::S(int logical) const
{
    return MulDiv(logical, dpi_, 96);
}

bool ExplorerApp::modern_context_bar_applicable() const
{
    return context_menu_modern_ && picker_mode_ == 0 && !tabs_.empty() &&
           !core::is_this_pc(tab().path) && !core::is_recycle_bin_path(tab().path) &&
           !selected_entries().empty();
}

Command ExplorerApp::modern_context_bar_command(int index) const
{
    switch (index) {
    case 0: return Command::CtxCut;
    case 1: return Command::CtxCopy;
    case 2: return Command::CtxRename;
    case 3: return Command::CtxShare;
    case 4: return Command::CtxDelete;
    default: return Command::None;
    }
}

bool ExplorerApp::modern_context_bar_enabled(int index) const
{
    if (!modern_context_bar_applicable() || index < 0 || index >= 5)
        return false;
    if (index == 2)
        return cmd_rename_enabled();
    return cmd_selection_enabled();
}

void ExplorerApp::activate_modern_context_bar(int index)
{
    if (!modern_context_bar_enabled(index))
        return;
    const Command cmd = modern_context_bar_command(index);
    close_menus();
    execute_command(cmd, 0);
}

MenuStyle ExplorerApp::menu_style(MenuKind kind, bool force_classic) const
{
    // Command-bar dropdowns (View/Sort/New/More and their submenus) are Win11 flyouts:
    // 32 px rows, 14 px text, 8 px radius, full-width 4 px separator blocks, 2 px top/bottom pad.
    // Classic shell context menus and the column-header menu override below.
    MenuStyle s;
    switch (kind) {
    case MenuKind::View:
        s.width = 189; s.mark_x = 21; s.icon_x = 51; s.icon_size = 18; s.text_x = 71;
        s.chevron_right = 22; s.bullet_marks = true; s.bullet_style = true; s.icons = true;
        break;
    case MenuKind::ShowSub:
        s.width = 216; s.mark_x = 21; s.icon_x = 51; s.icon_size = 18; s.text_x = 71;
        s.chevron_right = 14; s.check_marks = true; s.icons = true;
        break;
    case MenuKind::Sort:
        s.width = 154; s.mark_x = 20; s.text_x = 43; s.chevron_right = 22;
        s.bullet_marks = true; s.bullet_style = true;
        break;
    case MenuKind::MoreSort:
        s.width = 152; s.mark_x = 20; s.text_x = 43; s.chevron_right = 14;
        s.bullet_marks = true; s.bullet_style = true;
        break;
    case MenuKind::GroupSub:
        s.width = 148; s.text_x = 44; s.chevron_right = 12;
        break;
    case MenuKind::New:
        s.width = 273; s.icon_x = 23; s.icon_size = 18; s.text_x = 44; s.chevron_right = 12;
        s.icons = true;
        break;
    case MenuKind::More:
        s.width = 175; s.icon_x = 20; s.icon_size = 18; s.text_x = 39; s.chevron_right = 12;
        s.icons = true;
        break;
    case MenuKind::MoreOptions:
        s.width = 324; s.mark_x = 21; s.icon_x = 22; s.icon_size = 18; s.text_x = 44; s.chevron_right = 12;
        s.check_marks = true;
        break;
    case MenuKind::TerminalMenu:
        s.width = 240; s.mark_x = 21; s.icon_x = 48; s.icon_size = 18; s.text_x = 68; s.chevron_right = 12;
        s.check_marks = true; s.icons = true;
        break;
    case MenuKind::PickerOrganize:
        s.width = 196; s.icon_x = 22; s.icon_size = 18; s.text_x = 44; s.chevron_right = 12;
        s.icons = true;
        break;
    case MenuKind::PickerFilter:
        s.width = 252; s.mark_x = 20; s.text_x = 42; s.bullet_marks = true; s.bullet_style = true;
        break;
    case MenuKind::RightDragDrop:
        s.flyout = false;
        s.width = 220; s.row_h = 28; s.sep_h = 7; s.pad_y = 4;
        s.pad_top = 4; s.pad_bottom = 4;
        s.text_x = 20; s.chevron_right = 14; s.sep_inset = 6; s.full_sep = false;
        break;
    case MenuKind::ColumnHeader:
        s.flyout = false;
        s.width = 240; s.row_h = 32; s.sep_h = 8; s.pad_top = 4; s.pad_bottom = 4;
        s.mark_x = 18; s.text_x = 36; s.chevron_right = 14; s.sep_inset = 8; s.full_sep = false;
        s.check_marks = true;
        break;
    case MenuKind::EditContext:
        s.flyout = false;
        s.width = 132; s.row_h = 24; s.sep_h = 8; s.pad_y = 4;
        s.pad_top = 4; s.pad_bottom = 4;
        s.text_x = 12; s.chevron_right = 12; s.full_sep = false;
        break;
    case MenuKind::Context:
    case MenuKind::OpenWithSub:
    case MenuKind::SendToSub:
    case MenuKind::ShellSub:
        s.flyout = false;
        if (context_menu_modern_ && !force_classic) {
            // Windows 11 modern context menu (light reference: 326 px, 32 px rows,
            // icon 16 at x16, text 14 at x42, shortcuts left column x243, chevron ~18 right,
            // 9 px separator blocks, 8 px outer radius).
            s.modern = true;
            s.width = 326; s.row_h = 32; s.sep_h = 9; s.pad_y = 4;
            s.pad_top = 4; s.pad_bottom = 4;
            s.icon_x = 24; s.icon_size = 16;
            s.text_x = 42; s.chevron_right = 20; s.sep_inset = 4;
            s.shortcut_x = 243;
            s.full_sep = false; s.icons = true; s.accent_chevron = false; s.radius = 8;
        } else {
            // Classic shell menu (Win11 "Show more options"): 294 px minimum, 28 px rows,
            // 6 px radius, 1 px separators inset 5 px (7 px blocks), 16 px icon at x19,
            // 13 px Segoe UI text at x40, thin neutral chevron ~18 px from right, no shortcuts.
            s.width = 294; s.row_h = 28; s.sep_h = 7; s.pad_y = 4;
            s.pad_top = 4; s.pad_bottom = 4;
            s.icon_x = 19; s.icon_size = 16;
            s.text_x = 40; s.chevron_right = 18; s.sep_inset = 5;
            s.full_sep = false; s.icons = true; s.accent_chevron = false; s.radius = 6;
        }
        break;
    default:
        break;
    }
    return s;
}

InitialWindowPlacement initial_main_window_placement(const core::Settings& saved, int dpi,
                                                     int work_left, int work_top,
                                                     int work_width, int work_height)
{
    if (dpi <= 0)
        dpi = 96;
    const bool fresh_placement = saved.window_x < 0 && saved.window_y < 0;
    const int saved_w = saved.window_w > 0 ? saved.window_w : 1220;
    const int saved_h = saved.window_h > 0 ? saved.window_h : 780;
    int width = fresh_placement ? MulDiv(saved_w, dpi, 96) : saved_w;
    int height = fresh_placement ? MulDiv(saved_h, dpi, 96) : saved_h;
    width = std::clamp(width, MulDiv(640, dpi, 96), 16384);
    height = std::clamp(height, MulDiv(480, dpi, 96), 16384);

    InitialWindowPlacement out;
    out.width = width;
    out.height = height;
    const int work_w = work_width > 0 ? work_width : width;
    const int work_h = work_height > 0 ? work_height : height;
    int x = saved.window_x;
    int y = saved.window_y;
    if (fresh_placement || x < -10000 || y < -10000 || x > 30000 || y > 30000 ||
        saved.window_x < 0) {
        x = work_left + std::max(0, (work_w - width) / 2);
        y = work_top + std::max(0, (work_h - height) / 2);
    } else {
        // Keep the title strip reachable if monitors changed since the last session.
        if (x > work_w - 160)
            x = std::max(0, work_w - width);
        if (y > work_h - 80)
            y = std::max(0, work_h - height);
    }
    out.x = x;
    out.y = y;
    return out;
}

void ExplorerApp::clamp_scroll(TabState& t)
{
    const int top = std::max(0, scroll_max_);
    if (t.scroll_y < 0)
        t.scroll_y = 0;
    if (t.scroll_y > top)
        t.scroll_y = top;
}

void ExplorerApp::relayout()
{
    layout_.dpi = dpi_;
    layout_.width = client_w_;
    layout_.height = client_h_;
    shell_prefetch_dirty_ = true;  // selection/folder/layout changed: re-evaluate shell prewarm
    detail_hot_.clear();  // painted content boxes are recomputed on the next paint/query
    if (tabs_.empty())
        return;
    relayout_tabs();
    relayout_nav_row();
    compute_crumbs();
    relayout_command_bar();
    relayout_content_frame();
    relayout_nav_pane();
    if (picker_mode_ != 0)
        layout_picker();
    layout_visuals();
    layout_columns_dialog();
    layout_settings();
    layout_folder_options();
    if (picker_mode_ != 0)
        layout_picker_overlays();
    layout_usage_cells();
    // Hidden/collapsed drawer must never keep the disk scan worker alive.
    if (!usage_visible_ && usage_scanning_)
        cancel_usage_scan();
    if (terminal_visible())
        terminal_sync_size();
    position_menus();
}

void ExplorerApp::relayout_tabs()
{
    layout_.tab_strip = { 0, 0, client_w_, S(kTabStripH) };
    const int capW = S(kCaptionW);
    const int capH = S(kCaptionH);
    const int capTop = S(kCaptionY);
    layout_.caption_close = { client_w_ - capW, capTop, client_w_, capTop + capH };
    layout_.caption_max = { client_w_ - 2 * capW, capTop, client_w_ - capW, capTop + capH };
    layout_.caption_min = { client_w_ - 3 * capW, capTop, client_w_ - 2 * capW, capTop + capH };
    layout_.tab_rects.clear();
    layout_.tab_close_rects.clear();
    if (picker_mode_ != 0) {
        layout_.new_tab = {};
        return;
    }

    const int n = static_cast<int>(tabs_.size());
    const int start_x = S(8);
    const int limit = layout_.caption_min.left - S(4);
    const int plus_reserve = S(34);
    const int avail = std::max(1, limit - start_x - plus_reserve);
    // Overflow handling: tabs shrink evenly below kTabMinW when there are too many, but the
    // total always fits within [start_x, limit - plus_reserve], so no tab can overlap the "+"
    // button or the caption buttons. Close hit rects scale with narrow slots and stay inside
    // their tab rect; paint hides icon/title when the slot becomes too narrow.
    const int slot = std::min(S(kTabSlotW), avail / std::max(1, n));
    int x = start_x;
    for (int i = 0; i < n; ++i) {
        RECT r{ x, S(kTabTop), x + slot, S(kTabStripH) };
        layout_.tab_rects.push_back(r);
        const int pad_r = std::min(S(8), std::max(S(2), slot / 6));
        const int close_w = std::min(S(24), std::max(S(8), slot - S(4)));
        const int close_r = static_cast<int>(r.right) - pad_r;
        const int close_l = std::max(static_cast<int>(r.left) + S(1), close_r - close_w);
        RECT close{ close_l, S(10), close_r, std::min(static_cast<int>(r.bottom) - S(1), S(34)) };
        layout_.tab_close_rects.push_back(close);
        x += slot;
    }
    const int last_right = x;
    int nl = last_right + S(kNewTabOffset - kNewTabW / 2);
    const int max_nl = std::max(start_x, limit - S(kNewTabW));
    if (nl > max_nl)
        nl = max_nl;
    if (nl < last_right)
        nl = std::max(last_right, std::min(start_x, max_nl));
    if (nl < start_x)
        nl = start_x;
    layout_.new_tab = { nl, S(8), nl + S(kNewTabW), S(kTabStripH) };
}

void ExplorerApp::relayout_nav_row()
{
    const int btn_y = S(kTabStripH + kNavBtnY);
    const int btn_h = S(kNavBtn);
    RECT* buttons[4] = { &layout_.back, &layout_.forward, &layout_.up, &layout_.refresh };
    for (int i = 0; i < 4; ++i) {
        const int cx = S(kNavBtnFirstCx + i * kNavBtnPitch);
        *buttons[i] = { cx - S(kNavBtnW / 2), btn_y, cx + S(kNavBtnW / 2), btn_y + btn_h };
    }
    // Compact picker: back / forward / up + breadcrumb + search only (no refresh button).
    if (picker_mode_ != 0)
        layout_.refresh = {};

    const int top = S(kTabStripH + kAddrTop);
    const int bottom = top + S(kAddrH);
    const int addr_left = S(picker_mode_ != 0 ? 160 : kAddrLeft);
    const int right = client_w_ - S(kSearchRightMargin);
    int search_w = S(kSearchMaxW);
    const int min_addr = S(180);
    const int room = right - addr_left - S(kAddrSearchGap) - min_addr;
    if (search_w > room)
        search_w = std::max(S(100), room);
    layout_.search = { right - search_w, top, right, bottom };
    layout_.address = { addr_left, top, layout_.search.left - S(kAddrSearchGap), bottom };
    layout_.search_go = { layout_.search.right - S(30), layout_.search.top + S(2),
                          layout_.search.right - S(2), layout_.search.bottom - S(2) };
    layout_.search_clear = { layout_.search.right - S(58), layout_.search.top + S(2),
                             layout_.search.right - S(30), layout_.search.bottom - S(2) };
    layout_.address_icon = { layout_.address.left + S(12), layout_.address.top + S(8),
                             layout_.address.left + S(28), layout_.address.top + S(24) };
    layout_.nav_row = { 0, S(kTabStripH), client_w_, S(kTabStripH + kNavRowH) };
}

std::wstring ExplorerApp::drive_display_for(const std::wstring& root) const
{
    if (!tabs_.empty()) {
        for (const auto& d : tab().drives) {
            if (!d.root.empty() && core::iequals(d.root, root))
                return d.display_name;
        }
    }
    for (const auto& d : drives_) {
        if (!d.root.empty() && core::iequals(d.root, root))
            return d.display_name;
    }
    const wchar_t letter = root.empty() ? L'?' : root[0];
    return core::format_drive_name(L"", L"Local Disk", letter);
}

std::vector<Crumb> ExplorerApp::build_crumbs(const std::wstring& path) const
{
    // The leading PC icon stands for "This PC"; folder paths start with the drive crumb.
    std::vector<Crumb> all;
    if (core::is_this_pc(path)) {
        all.push_back(Crumb{ L"This PC", core::kThisPcPath, {}, false, false });
        return all;
    }
    if (core::is_recycle_bin_path(path)) {
        all.push_back(Crumb{ L"Recycle Bin", core::kRecycleBinPath, {}, false, false });
        return all;
    }
    const std::wstring norm = core::normalize_path_lexical(path);
    // Known folders collapse to "<monitor icon> > Documents" instead of the full drive path.
    static const wchar_t* const kKnownLabels[] = { L"Desktop", L"Downloads", L"Documents",
                                                   L"Pictures", L"Music", L"Videos" };
    for (int i = 0; i < static_cast<int>(core::KnownFolder::Count); ++i) {
        const std::wstring kf =
            core::normalize_path_lexical(platform_.known_folder(static_cast<core::KnownFolder>(i)));
        if (!kf.empty() && core::iequals(kf, norm))
            return { Crumb{ kKnownLabels[i], kf, {}, false, false } };
    }
    std::wstring drive_root;
    if (core::is_drive_root(norm))
        drive_root = norm;
    else if (norm.size() >= 3 && norm[1] == L':' && norm[2] == L'\\')
        drive_root = norm.substr(0, 3);
    if (drive_root.empty()) {
        all.push_back(Crumb{ norm, norm, {}, false, false });
        return all;
    }
    std::wstring cur = drive_root;
    all.push_back(Crumb{ drive_display_for(drive_root), drive_root, {}, false, false });
    if (!core::is_drive_root(norm)) {
        for (const auto& part : core::path_components(norm)) {
            cur = core::join_path(cur, part);
            if (cur.size() > norm.size())
                cur = cur.substr(0, norm.size());
            all.push_back(Crumb{ part, cur, {}, false, false });
        }
    }
    return all;
}

void ExplorerApp::compute_crumbs()
{
    layout_.crumbs.clear();
    layout_.crumb_trailing_chevron = {};
    if (path_edit_active_ || tabs_.empty())
        return;
    std::vector<Crumb> all = build_crumbs(tab().path);
    if (all.empty())
        return;

    const int first_left = layout_.address.left + S(58);
    const int inner_right = layout_.address.right - S(8);
    const int avail = std::max(S(40), inner_right - first_left);
    const int chev_w = S(18);
    const UiFont& font = fonts_.breadcrumb;
    auto text_w = [&](const Crumb& c) {
        return static_cast<int>(text_measure(font, c.label).cx) + S(10);
    };
    auto total_w = [&](const std::vector<Crumb>& list) {
        int total = 0;
        for (const auto& c : list)
            total += text_w(c) + chev_w;
        return total;
    };

    // Reference overflow: keep the icon, an ellipsis crumb and the longest fitting suffix.
    std::vector<Crumb> list = all;
    if (total_w(list) > avail && list.size() > 1) {
        Crumb ell;
        ell.label = L"\u2026";
        ell.is_ellipsis = true;
        const int ell_w = text_w(ell) + chev_w;
        while (list.size() > 1 && total_w(list) + ell_w > avail)
            list.erase(list.begin());
        list.insert(list.begin(), ell);
    }

    int x = first_left;
    const int top = layout_.address.top + S(3);
    const int bottom = layout_.address.bottom - S(3);
    for (size_t i = 0; i < list.size(); ++i) {
        Crumb c = list[i];
        int w = text_w(c);
        if (i + 1 == list.size())
            w = std::max(S(20), std::min(w, inner_right - x));
        c.rect = { x, top, std::min(inner_right, x + w), bottom };
        c.chevron_before = true;  // every crumb is preceded by a ">" (the first after the PC icon)
        // The ">" slot right before the crumb is its own hit target (sibling dropdown); paint and
        // hit-testing read this rect instead of recomputing offsets.
        c.chevron = { x - chev_w, top, x, bottom };
        const bool dead_virtual = c.path.rfind(L"::", 0) == 0 && !core::is_this_pc(c.path);
        c.has_chevron = !dead_virtual && !c.path.empty() &&
                        c.chevron.left >= layout_.address.left + S(2) && c.rect.right > c.rect.left;
        if (c.rect.right <= c.rect.left)
            break;
        layout_.crumbs.push_back(c);
        x += w + chev_w;
        if (x >= inner_right)
            break;
    }
    // Trailing ">" after the last segment opens the subfolders dropdown of the current real
    // folder when it fits the field (virtual folders such as This PC / Recycle Bin have none).
    if (!layout_.crumbs.empty()) {
        const std::wstring& cur = tab().path;
        const bool real_folder = !cur.empty() && cur.rfind(L"::", 0) != 0;
        const int tl = static_cast<int>(layout_.crumbs.back().rect.right);
        if (real_folder && tl + chev_w <= inner_right)
            layout_.crumb_trailing_chevron = { tl, top, tl + chev_w, bottom };
    }
}

bool ExplorerApp::cmd_new_enabled() const
{
    return !tabs_.empty() && !core::is_this_pc(tab().path) &&
           !core::is_recycle_bin_path(tab().path);
}

bool ExplorerApp::cmd_selection_enabled() const
{
    return !tabs_.empty() && !core::is_this_pc(tab().path) &&
           !core::is_recycle_bin_path(tab().path) &&
           core::selected_count(tab().selected) > 0;
}

bool ExplorerApp::cmd_rename_enabled() const
{
    return cmd_selection_enabled() && core::selected_count(tab().selected) == 1;
}

bool ExplorerApp::cmd_paste_enabled() const
{
    if (tabs_.empty() || core::is_this_pc(tab().path) || core::is_recycle_bin_path(tab().path))
        return false;
    const uint32_t seq = platform_.clipboard_sequence();
    if (has_clipboard_ && seq == clipboard_seq_ && !clipboard_paths_.empty())
        return true;
    // Probe the OS clipboard at most once per clipboard sequence number (never per paint).
    if (seq != paste_probe_seq_) {
        std::vector<std::wstring> probe;
        bool probe_cut = false;
        paste_probe_ok_ = platform_.get_clipboard_files(probe, probe_cut) && !probe.empty();
        paste_probe_seq_ = seq;
    }
    return paste_probe_ok_;
}

void ExplorerApp::relayout_command_bar()
{
    layout_.btn_new = layout_.btn_cut = layout_.btn_copy = layout_.btn_paste = RECT{};
    layout_.btn_rename = layout_.btn_share = layout_.btn_delete = RECT{};
    layout_.btn_set_bg = layout_.btn_rotate_left = layout_.btn_rotate_right = layout_.btn_extract_all = RECT{};
    layout_.btn_empty_bin = layout_.btn_restore_all = RECT{};
    layout_.btn_sort = layout_.btn_view = layout_.btn_more = layout_.btn_preview = RECT{};
    layout_.btn_terminal = RECT{};
    layout_.show_image_actions = false;
    layout_.show_zip_actions = false;
    layout_.cmd_compact_pills = false;
    layout_.picker_organize = layout_.picker_new_folder = layout_.picker_view = layout_.picker_help = RECT{};
    layout_.picker_label = layout_.picker_field = layout_.picker_filter = RECT{};
    layout_.picker_select = layout_.picker_cancel = RECT{};
    layout_.picker_footer = RECT{};
    if (picker_mode_ != 0) {
        const int cmd_top = S(kTabStripH + kNavRowH + kNavDividerH);
        layout_.command_bar = { 0, cmd_top, client_w_, cmd_top + S(kPickerCmdH) };
        return;
    }
    layout_.command_bar = { 0, S(kCmdY), client_w_, S(kTopH) };
    const int top = S(kCmdY + kCmdTop);
    const int bottom = top + S(kCmdBtnH);
    const int gap = S(kCmdGap);
    const int pad = S(kCmdPadX);
    const UiFont& cmd = fonts_.cmd;
    auto tw = [&](const wchar_t* text) { return static_cast<int>(text_measure(cmd, text).cx); };

    // Preview toggle, right aligned.
    const int prev_w = pad + S(16) + S(5) + tw(L"Preview") + pad;
    const int prev_right = client_w_ - S(12);
    layout_.btn_preview = { prev_right - prev_w, top, prev_right, bottom };
    // Terminal toggle sits immediately left of Preview with the same pill metrics (compact
    // window: the left command group shrinks before these two right-aligned toggles).
    const int term_w = pad + S(16) + S(5) + tw(L"Terminal") + pad;
    const int term_right = layout_.btn_preview.left - S(4);
    layout_.btn_terminal = { term_right - term_w, top, term_right, bottom };

    const TabState& t = tab();
    bool image_selected = false;
    bool zip_selected = false;
    const bool this_pc = core::is_this_pc(t.path);
    const bool recycle_bin = core::is_recycle_bin_path(t.path);
    if (!this_pc && !recycle_bin && core::selected_count(t.selected) == 1) {
        const auto entries = selected_entries();
        if (!entries.empty()) {
            image_selected = entries[0]->is_image && !entries[0]->is_dir && !entries[0]->is_drive;
            zip_selected = !entries[0]->is_dir && !entries[0]->is_drive &&
                           core::is_archive_file(entries[0]->name);
        }
    }

    const int chev = S(kCmdChevronGap) + S(kCmdChevronSize);
    // New: 16 px glyph + 4 px gap + label + 2 px + 12 px chevron, 6 px right pad.
    const int new_w = pad + S(16) + S(4) + tw(L"New") + S(2) + S(kCmdChevronSize) + S(6);
    const int btn_w = S(kCmdIconBtnW);
    const int bg_w = S(8) + S(16) + S(5) + tw(L"Set as background") + S(8);
    const int rotl_w = S(8) + S(16) + S(5) + tw(L"Rotate left") + S(8);
    const int rotr_w = S(8) + S(16) + S(5) + tw(L"Rotate right") + S(8);
    const int extract_w = S(8) + S(16) + S(5) + tw(L"Extract all") + S(8);
    const int sort_w = pad + S(16) + S(4) + tw(L"Sort") + chev + pad;
    const int view_w = pad + S(16) + S(4) + tw(L"View") + chev + pad;
    const int empty_w = pad + S(16) + S(4) + tw(L"Empty Recycle Bin") + pad;
    const int restore_w = pad + S(16) + S(4) + tw(L"Restore all items") + pad;
    const int more_w = S(38);
    const int icon_pill_w = S(36);

    auto compute = [&](bool image_mode, bool zip_mode, bool compact_pills, bool recycle_mode,
                       bool store) -> int {
        int x = S(12);
        if (store) {
            layout_.btn_new = { x, top, x + new_w, bottom };
            layout_.btn_empty_bin = RECT{};
            layout_.btn_restore_all = RECT{};
        }
        // Measured 100% geometry: first icon at x=103, 40 px buttons (centers
        // 123/172/220/268/316/364); never overlap the New button if its label is wider.
        x = std::max(S(12) + new_w + S(10), S(kCmdCutLeft));
        RECT* icons[6] = { &layout_.btn_cut, &layout_.btn_copy, &layout_.btn_paste,
                           &layout_.btn_rename, &layout_.btn_share, &layout_.btn_delete };
        for (int i = 0; i < 6; ++i) {
            if (store)
                *icons[i] = { x, top, x + btn_w, bottom };
            x += btn_w + (i == 0 ? gap + S(1) : gap);
        }
        // x is delete.right + gap; place Sort so its icon center lands at 415 (gap 15 total).
        x = (x - gap) + S(kCmdSortGap);
        if (store) {
            layout_.btn_set_bg = {};
            layout_.btn_rotate_left = {};
            layout_.btn_rotate_right = {};
            layout_.btn_extract_all = {};
        }
        // Sort and View stay visible in every state (compact icon pills in narrow windows).
        const int sw = compact_pills ? icon_pill_w : sort_w;
        const int vw = compact_pills ? icon_pill_w : view_w;
        RECT s{ x, top, x + sw, bottom };
        if (store) layout_.btn_sort = s;
        x += sw + S(kCmdSortViewGap);
        RECT v{ x, top, x + vw, bottom };
        if (store) layout_.btn_view = v;
        x += vw;
        if (recycle_mode) {
            x += S(4);
            RECT e{ x, top, x + empty_w, bottom };
            if (store) layout_.btn_empty_bin = e;
            x += empty_w + S(2);
            RECT rr{ x, top, x + restore_w, bottom };
            if (store) layout_.btn_restore_all = rr;
            x += restore_w + S(8);
        }
        if (image_mode) {
            x += S(4);
            RECT a{ x, top, x + bg_w, bottom };
            if (store) layout_.btn_set_bg = a;
            x += bg_w + S(2);
            RECT b{ x, top, x + rotl_w, bottom };
            if (store) layout_.btn_rotate_left = b;
            x += rotl_w + S(2);
            RECT c{ x, top, x + rotr_w, bottom };
            if (store) layout_.btn_rotate_right = c;
            x += rotr_w + S(8);
        } else if (zip_mode) {
            x += S(4);
            RECT e{ x, top, x + extract_w, bottom };
            if (store) layout_.btn_extract_all = e;
            x += extract_w + S(8);
        }
        x += S(kCmdViewMoreGap);
        RECT m{ x, top, x + more_w, bottom };
        if (store) layout_.btn_more = m;
        x += more_w;
        return x;
    };

    bool image_mode = image_selected;
    bool zip_mode = !image_mode && zip_selected;
    bool compact_pills = false;
    const int limit = layout_.btn_terminal.left - S(8);
    if (compute(image_mode, zip_mode, false, recycle_bin, false) > limit) {
        // Contextual groups drop first in narrow windows; Sort/View remain (compact pills).
        image_mode = false;
        zip_mode = false;
        compact_pills = compute(false, false, false, recycle_bin, false) > limit;
    }
    compute(image_mode, zip_mode, compact_pills, recycle_bin, true);
    layout_.show_image_actions = image_mode;
    layout_.show_zip_actions = zip_mode;
    layout_.cmd_compact_pills = compact_pills;
}

void ExplorerApp::relayout_content_frame()
{
    layout_.usage_drawer = {};
    layout_.usage_header = {};
    layout_.usage_toggle = {};
    layout_.usage_drive = {};
    layout_.usage_rescan = {};
    layout_.usage_legend_toggle = {};
    layout_.usage_legend = {};
    layout_.usage_legend_header = {};
    layout_.usage_body = {};
    layout_.usage_handle = {};
    layout_.usage_cell_rects.clear();
    const bool picker = picker_mode_ != 0;
    const int content_top = S(picker ? kTabStripH + kNavRowH + kNavDividerH + kPickerCmdH : kTopH);
    layout_.content_top = content_top;
    const int footer_h = picker ? kPickerFooterH : kStatusH;
    const int status_top = std::max(content_top + S(80), client_h_ - S(footer_h));
    layout_.status = { 0, status_top, client_w_, client_h_ };
    if (picker) {
        layout_.picker_select = {};
        layout_.picker_cancel = {};
        layout_.status_large_toggle = {};
        layout_.status_details_toggle = {};
    } else {
        layout_.picker_select = {};
        layout_.picker_cancel = {};
        layout_.status_large_toggle = { client_w_ - S(38), status_top, client_w_ - S(8), client_h_ };
        layout_.status_details_toggle = { client_w_ - S(68), status_top, client_w_ - S(38), client_h_ };
    }

    // This PC bottom disk-usage drawer: collapsed = 36 px header bar; expanded = persisted
    // height clamped to leave room for the file list above it. Other tabs/picker hide it.
    const bool show_usage = !picker && !tabs_.empty() && core::is_this_pc(tab().path);
    usage_visible_ = show_usage;
    const int usage_header_h = S(40);
    int usage_h = 0;
    if (show_usage) {
        if (usage_open_) {
            const int max_h = std::max(S(100), status_top - content_top - S(140));
            usage_h = std::clamp(S(usage_height_), S(140), std::max(S(140), max_h));
            if (usage_h > max_h)
                usage_h = std::max(S(100), max_h);
        } else {
            usage_h = usage_header_h;
        }
    }
    const int content_bottom = status_top - usage_h;

    int nav_w = 0;
    if (show_nav_pane_) {
        const int max_nav = std::max(S(kNavMinW), std::min(S(kNavMaxW), client_w_ / 2));
        nav_w = std::clamp(S(nav_width_), S(kNavMinW), max_nav);
    }
    layout_.nav_w = nav_w;
    layout_.nav_pane = { 0, content_top, nav_w, status_top };
    layout_.nav_divider = {};
    if (show_nav_pane_) {
        const int hot = S(kNavDividerHot);
        layout_.nav_divider = { std::max(0, nav_w - hot), content_top, nav_w + hot, status_top };
    }
    const int content_left = show_nav_pane_ ? nav_w + S(1) : 0;
    layout_.content = { content_left, content_top, client_w_, content_bottom };
    if (show_usage) {
        const int drawer_top = content_bottom;
        layout_.usage_drawer = { content_left, drawer_top, client_w_, status_top };
        layout_.usage_header = { content_left, drawer_top, client_w_, drawer_top + usage_header_h };
        layout_.usage_toggle = { client_w_ - usage_header_h, drawer_top, client_w_,
                                 drawer_top + usage_header_h };
        layout_.usage_rescan = { layout_.usage_toggle.left - S(4) - S(92),
                                 drawer_top + (usage_header_h - S(32)) / 2,
                                 layout_.usage_toggle.left - S(4),
                                 drawer_top + (usage_header_h - S(32)) / 2 + S(32) };
        layout_.usage_drive = { layout_.usage_rescan.left - S(4) - S(76),
                                layout_.usage_rescan.top, layout_.usage_rescan.left - S(4),
                                layout_.usage_rescan.bottom };
        layout_.usage_legend_toggle = { layout_.usage_drive.left - S(4) - S(92),
                                        layout_.usage_rescan.top,
                                        layout_.usage_drive.left - S(4),
                                        layout_.usage_rescan.bottom };
        if (usage_open_) {
            layout_.usage_handle = { content_left, drawer_top, client_w_, drawer_top + S(8) };
            layout_.usage_body = { content_left, drawer_top + usage_header_h, client_w_, status_top };
            if (usage_legend_open_) {
                const int body_w = static_cast<int>(layout_.usage_body.right - layout_.usage_body.left);
                const int legend_w = std::min(S(196), std::max(S(140), body_w / 4));
                layout_.usage_legend = { layout_.usage_body.right - legend_w, layout_.usage_body.top,
                                         layout_.usage_body.right, layout_.usage_body.bottom };
                layout_.usage_legend_header = {
                    layout_.usage_legend.left, layout_.usage_legend.top,
                    layout_.usage_legend.right, layout_.usage_legend.top + S(26)
                };
                layout_.usage_body.right = layout_.usage_legend.left - S(1);
            }
        }
    }

    layout_.pane_divider = {};
    layout_.preview_header = layout_.preview_prev = layout_.preview_next = layout_.preview_counter = {};
    layout_.preview_area = {};
    layout_.terminal_header = layout_.terminal_close = layout_.terminal_area = {};
    layout_.terminal_text_area = {};
    layout_.terminal_cell_w = layout_.terminal_cell_h = 0;
    layout_.terminal_cols = layout_.terminal_rows = 0;
    const bool term_visible = terminal_visible();
    const bool pane_visible = preview_pane_ || details_pane_ || term_visible;
    if (pane_visible) {
        const int content_w = static_cast<int>(layout_.content.right - layout_.content.left);
        const int active_w = (preview_pane_ || term_visible) ? preview_width_ : pane_width_;
        const int max_pw = std::max(S(kPaneMinW), content_w / 2);
        const int pw = std::clamp(S(active_w), S(kPaneMinW), max_pw);
        layout_.pane = { layout_.content.right - pw, content_top, layout_.content.right, content_bottom };
        const int hot = S(kPaneDividerHot);
        layout_.pane_divider = { layout_.pane.left - hot, content_top, layout_.pane.left + hot, content_bottom };
    } else {
        layout_.pane = {};
    }
    const int content_right = pane_visible ? static_cast<int>(layout_.pane.left) - S(1)
                                           : static_cast<int>(layout_.content.right);

    if (term_visible) {
        // Terminal pane: header + close X at top-right, monospace grid below. Paint, hit-test
        // and ConPTY sizing all read these rects/metrics.
        const RECT pane = layout_.pane;
        const int header_h = S(kTerminalHeaderH);
        layout_.terminal_header = { pane.left, pane.top, pane.right, pane.top + header_h };
        layout_.terminal_close = { pane.right - header_h, pane.top, pane.right, pane.top + header_h };
        layout_.terminal_area = { pane.left, layout_.terminal_header.bottom, pane.right, pane.bottom };
        const int text_w = std::max(1, static_cast<int>(layout_.terminal_area.right - layout_.terminal_area.left) -
                                           S(kTerminalPadX) * 2);
        const int text_h = std::max(1, static_cast<int>(layout_.terminal_area.bottom - layout_.terminal_area.top) -
                                           S(kTerminalPadY) * 2);
        layout_.terminal_text_area = { layout_.terminal_area.left + S(kTerminalPadX),
                                       layout_.terminal_area.top + S(kTerminalPadY),
                                       layout_.terminal_area.right - S(kTerminalPadX),
                                       layout_.terminal_area.bottom - S(kTerminalPadY) };
        // Cascadia Mono (fallback Cascadia Code/Consolas) is monospace: the fixed cell width
        // is the measured advance of 10 'M' glyphs rounded up once; paint, cursor and mouse
        // mapping all use this same layout cell so every column aligns exactly like a terminal.
        const int measured_w = static_cast<int>(text_measure(fonts_.terminal, L"MMMMMMMMMM").cx);
        layout_.terminal_cell_w = std::max(1, (measured_w + 9) / 10);
        layout_.terminal_cell_h = std::max(1, static_cast<int>(std::ceil(fonts_.terminal.pixel_size * 1.38f)));
        layout_.terminal_cols = std::max(1, text_w / layout_.terminal_cell_w);
        layout_.terminal_rows = std::max(1, text_h / layout_.terminal_cell_h);
    }

    if (preview_pane_ && pane_visible && !tabs_.empty()) {
        const RECT pane = layout_.pane;
        const size_t sel = core::selected_count(tab().selected);
        int area_top = content_top + S(kPreviewAreaInset);
        if (sel > 1) {
            layout_.preview_header = { pane.left + S(kPreviewHeaderInset), content_top + S(kPreviewHeaderTop),
                                       pane.right - S(kPreviewHeaderInset),
                                       content_top + S(kPreviewHeaderTop + kPreviewHeaderH) };
            const int ah = S(kPreviewArrowW);
            const int acy = (layout_.preview_header.top + layout_.preview_header.bottom) / 2;
            layout_.preview_prev = { layout_.preview_header.left, acy - ah / 2,
                                     layout_.preview_header.left + ah, acy + ah / 2 };
            layout_.preview_next = { layout_.preview_prev.right + S(kPreviewArrowGap), acy - ah / 2,
                                     layout_.preview_prev.right + S(kPreviewArrowGap) + ah, acy + ah / 2 };
            layout_.preview_counter = { layout_.preview_next.right + S(kPreviewCounterGap),
                                        layout_.preview_header.top, layout_.preview_header.right,
                                        layout_.preview_header.bottom };
            area_top = layout_.preview_header.bottom + S(kPreviewHeaderAreaGap);
        }
        layout_.preview_area = { pane.left + S(kPreviewAreaInset), area_top, pane.right - S(kPreviewAreaInset),
                                 pane.bottom - S(kPreviewFooterInset) };
    }

    const int vp_l = layout_.content.left + S(kPadLeft);
    const int vp_t = content_top + S(kPadTop);
    const int vp_r = std::max(vp_l + S(60), content_right - S(kScrollReserve));
    const int vp_b = std::max(vp_t + S(40), content_bottom - S(kPadBottom));
    layout_.content_viewport = { vp_l, vp_t, vp_r, vp_b };
    layout_.scrollbar_track = { vp_r + S(3), vp_t, vp_r + S(3) + S(kScrollbarW), vp_b };
    layout_.scrollbar_thumb = {};

    layout_.details_header = {};
    layout_.details_select_all = {};
    layout_.detail_cols.clear();
    layout_.detail_total_w = 0;
    layout_.detail_h_scroll = 0;
    layout_.detail_h_scroll_max = 0;
    layout_.detail_hscroll_track = {};
    layout_.detail_hscroll_thumb = {};
    const TabState& t = tab();
    if (t.view == core::ViewMode::Details) {
        const int vp_w = std::max(1, vp_r - vp_l);
        struct VisibleCol {
            core::ColumnId id;
            int w;
        };
        std::vector<VisibleCol> vis;
        int total_w = 0;
        if (core::is_this_pc(t.path)) {
            // This PC drive table: Name / Type / Total size / Free space using persisted
            // column widths (same resize/sort/header model as normal Details).
            static const core::ColumnId kThisPcCols[] = {
                core::ColumnId::Name, core::ColumnId::Type, core::ColumnId::Size,
                core::ColumnId::FolderSize,
            };
            for (core::ColumnId id : kThisPcCols) {
                const int w = S(detail_column_display_width(id));
                vis.push_back({ id, w });
                total_w += w;
            }
        } else if (core::is_recycle_bin_path(t.path)) {
            // Recycle Bin default Details columns (Explorer order; widths come from the same
            // persisted ColumnPref entries so divider resize/double-click fit still work).
            static const core::ColumnId kRecycleCols[] = {
                core::ColumnId::Name, core::ColumnId::OriginalLocation,
                core::ColumnId::DateDeleted, core::ColumnId::Size,
                core::ColumnId::Type, core::ColumnId::DateModified,
            };
            for (core::ColumnId id : kRecycleCols) {
                const int w = S(detail_column_display_width(id));
                vis.push_back({ id, w });
                total_w += w;
            }
        } else {
            for (const core::ColumnPref& pref : columns_) {
                if (!pref.visible || pref.id < 0 || pref.id >= static_cast<int>(core::ColumnId::Count))
                    continue;
                const core::ColumnId id = static_cast<core::ColumnId>(pref.id);
                const int w = S(std::clamp(pref.width, core::column_min_width(id), 1200));
                vis.push_back({ id, w });
                total_w += w;
            }
        }
        layout_.detail_total_w = total_w;
        layout_.detail_h_scroll_max = std::max(0, total_w - vp_w);
        const int max_logic =
            static_cast<int>(std::lround(layout_.detail_h_scroll_max * 96.0 / std::max(1, dpi_)));
        detail_h_scroll_ = std::clamp(detail_h_scroll_, 0, std::max(0, max_logic));
        const int offset = std::min(S(detail_h_scroll_), layout_.detail_h_scroll_max);
        layout_.detail_h_scroll = offset;
        int body_bottom = vp_b;
        if (layout_.detail_h_scroll_max > 0 && !vis.empty()) {
            const int hh = S(kHScrollbarH);
            body_bottom = std::max(vp_t + S(40), vp_b - hh);
            layout_.content_viewport.bottom = body_bottom;
            layout_.scrollbar_track.bottom = body_bottom;
            layout_.detail_hscroll_track = { vp_l, body_bottom, vp_r, vp_b };
            const int track_w = std::max(1, vp_r - vp_l);
            const int thumb_w = std::max(
                S(24), static_cast<int>((static_cast<long long>(track_w) * vp_w) / std::max(1, total_w)));
            const int thumb_x = vp_l + static_cast<int>(static_cast<long long>(track_w - thumb_w) * offset /
                                                       std::max(1, layout_.detail_h_scroll_max));
            layout_.detail_hscroll_thumb = { thumb_x, body_bottom + S(2), thumb_x + thumb_w, vp_b - S(2) };
        }
        int x = vp_l - offset;
        for (const VisibleCol& v : vis) {
            DetailCol col;
            col.id = v.id;
            col.field = core::column_sort_field(v.id);
            col.sortable = core::column_is_sortable(v.id);
            col.label = column_header_label(v.id);
            col.right_align = v.id == core::ColumnId::Size || v.id == core::ColumnId::FolderSize;
            col.rect = { x, vp_t, x + v.w, vp_t + S(kDetailsHeaderH) };
            col.body_rect = { x, vp_t + S(kDetailsHeaderH), x + v.w, body_bottom };
            layout_.detail_cols.push_back(col);
            x += v.w;
        }
        layout_.details_header = { vp_l, vp_t, vp_r, vp_t + S(kDetailsHeaderH) };
        if (item_check_boxes_) {
            layout_.details_select_all = item_checkbox_rect(layout_.details_header, true);
            // The select-all box rides with the Name column; hide it when that column (or its
            // checkbox) is scrolled outside the header viewport instead of pinning it to the edge.
            const RECT box = layout_.details_select_all;
            if (box.left < vp_l || box.right > vp_r)
                layout_.details_select_all = {};
        }
    }
}

int ExplorerApp::pane_max_width_logical() const
{
    const int content_w = std::max(0, static_cast<int>(layout_.content.right - layout_.content.left));
    const int half_phys = std::max(S(kPaneMinW), content_w / 2);
    return std::max(kPaneMinW, std::min(kPaneMaxW, MulDiv(half_phys, 96, std::max(1, dpi_))));
}

void ExplorerApp::relayout_nav_pane()
{
    layout_.nav_rows.clear();
    layout_.has_nav_sep = false;
    layout_.nav_sep_y = 0;
    layout_.nav_scroll_max = 0;
    if (tabs_.empty() || !show_nav_pane_)
        return;
    const TabState& t = tab();
    if (picker_mode_ != 0) {
        nav_scroll_ = 0;
        // Literal Win11 picker navigation pane:
        // Desktop / Downloads / Documents / Pictures / Music / Videos / OneDrive /
        // This PC / drives / Network / Recycle Bin.
        const std::wstring onedrive = platform_.onedrive_folder();
        const bool has_onedrive = !onedrive.empty();
        const int count = static_cast<int>(core::KnownFolder::Count) + (has_onedrive ? 1 : 0) + 1 +
                          static_cast<int>(drives_.size()) + 2;
        const int available = static_cast<int>(layout_.status.top) - layout_.content_top -
                              S(kPickerNavTop) - S(4);
        const int row_h = std::clamp(available / std::max(1, count), S(kPickerNavRowH), S(30));
        const int x0 = S(2);
        const int x1 = std::max(x0 + S(60), static_cast<int>(layout_.nav_pane.right) - S(2));
        int y = layout_.content_top + S(kPickerNavTop);
        auto add = [&](NavRow::Kind kind, const std::wstring& label, const std::wstring& path,
                       const std::wstring& icon_path, int folder_kind) {
            NavRow row;
            row.kind = kind;
            row.label = label;
            row.path = path;
            row.icon_path = icon_path;
            row.rect = { x0, y, x1, y + row_h };
            row.selected = (!path.empty() && core::iequals(t.path, path));
            row.folder_kind = folder_kind;
            layout_.nav_rows.push_back(row);
            y += row_h;
        };
        static const wchar_t* const kQuickLabels[] = { L"Desktop", L"Downloads", L"Documents",
                                                       L"Pictures", L"Music", L"Videos" };
        for (int i = 0; i < static_cast<int>(core::KnownFolder::Count); ++i) {
            const std::wstring path = platform_.known_folder(static_cast<core::KnownFolder>(i));
            add(NavRow::Kind::Quick, kQuickLabels[i], path, path, i);
        }
        if (has_onedrive)
            add(NavRow::Kind::OneDrive, L"OneDrive", onedrive, onedrive, -1);
        add(NavRow::Kind::ThisPc, L"This PC", core::kThisPcPath, L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}", -1);
        for (const auto& d : drives_)
            add(NavRow::Kind::Drive, d.display_name, d.root, d.root, -1);
        add(NavRow::Kind::Network, L"Network", L"::network", L"::{F02C1A0D-BE21-4350-88B0-7367FC96EF3C}", -1);
        add(NavRow::Kind::Recycle, L"Recycle Bin", L"::recycle",
            L"::{645FF040-5081-101B-9F08-00AA002F954E}", -1);
        return;
    }
    const bool compact = compact_view_;
    const int row_h = S(compact ? kNavRowItemHCompact : kNavRowItemH);
    const int x0 = S(2);
    const int x1 = std::max(x0 + S(60), static_cast<int>(layout_.nav_pane.right) - S(2));
    int y = layout_.content_top + S(compact ? kNavTopCompact : kNavTop);
    auto add_row = [&](NavRow::Kind kind, const std::wstring& label, const std::wstring& path,
                       bool show_chevron, bool interactive_chevron, int folder_kind) {
        NavRow row;
        row.kind = kind;
        row.label = label;
        row.path = path;
        // Shell namespace parsing names for the real shell icons (IShellItemImageFactory);
        // ordinary rows use their filesystem path. Vector icons draw only as fallback.
        switch (kind) {
        case NavRow::Kind::ThisPc: row.icon_path = L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}"; break;
        case NavRow::Kind::Network: row.icon_path = L"::{F02C1A0D-BE21-4350-88B0-7367FC96EF3C}"; break;
        case NavRow::Kind::Recycle: row.icon_path = L"::{645FF040-5081-101B-9F08-00AA002F954E}"; break;
        default: row.icon_path = path; break;
        }
        row.rect = { x0, y, x1, y + row_h };
        row.selected = (!path.empty() && core::iequals(t.path, path));
        row.show_chevron = show_chevron;
        row.has_chevron = interactive_chevron;
        row.chevron = row.has_chevron ? RECT{ S(4), y + S(4), S(28), y + S(28) } : RECT{};
        row.folder_kind = folder_kind;
        row.is_file = kind == NavRow::Kind::Quick && folder_kind < 0 &&
                      !platform_.dir_exists(path) && platform_.file_exists(path);
        layout_.nav_rows.push_back(row);
        y += row_h;
    };

    for (const auto& path : pinned_) {
        int fk = -1;
        for (int i = 0; i < static_cast<int>(core::KnownFolder::Count); ++i) {
            if (core::iequals(platform_.known_folder(static_cast<core::KnownFolder>(i)), path)) {
                fk = i;
                break;
            }
        }
        add_row(NavRow::Kind::Quick, core::file_name(path), path, false, false, fk);
    }
    if (!pinned_.empty()) {
        layout_.has_nav_sep = true;
        layout_.nav_sep_y = y + S(compact ? 8 : kNavQuickGapTop);
        y = layout_.nav_sep_y + S(compact ? 8 : kNavQuickGapBottom);
    }
    const std::wstring home = platform_.home_dir();
    add_row(NavRow::Kind::Home, core::file_name(home), home, true, false, -1);
    add_row(NavRow::Kind::ThisPc, L"This PC", core::kThisPcPath, true, true, -1);
    if (this_pc_expanded_) {
        for (const auto& d : drives_)
            add_row(NavRow::Kind::Drive, d.display_name, d.root, true, false, -1);
    }
    add_row(NavRow::Kind::Network, L"Network", L"::network", true, false, -1);
    add_row(NavRow::Kind::Recycle, L"Recycle Bin", L"::recycle", false, false, -1);

    // Vertical nav scroll when the ordered Quick access list + fixed rows overflow the pane.
    const int viewport_bottom = static_cast<int>(layout_.nav_pane.bottom) - S(4);
    const int max_scroll = std::max(0, y - viewport_bottom);
    layout_.nav_scroll_max = max_scroll;
    nav_scroll_ = std::clamp(nav_scroll_, 0, max_scroll);
    if (nav_scroll_ > 0) {
        for (NavRow& row : layout_.nav_rows) {
            row.rect.top -= nav_scroll_;
            row.rect.bottom -= nav_scroll_;
            row.chevron.top -= nav_scroll_;
            row.chevron.bottom -= nav_scroll_;
        }
        if (layout_.has_nav_sep)
            layout_.nav_sep_y -= nav_scroll_;
    }
}

void ExplorerApp::layout_picker()
{
    // Compact Win11 picker command bar: Organize | New folder | view dropdown | help (?).
    const int cmd_top = S(kTabStripH + kNavRowH + kNavDividerH);
    const int bh = S(32);
    const int by = cmd_top + (S(kPickerCmdH) - bh) / 2;
    const UiFont& f = fonts_.cmd;
    auto tw = [&](const std::wstring& s) { return static_cast<int>(text_measure(f, s).cx); };
    int x = S(8);
    const int org_w = std::max(S(92), tw(L"Organize") + S(36));
    layout_.picker_organize = { x, by, x + org_w, by + bh };
    x = layout_.picker_organize.right + S(4);
    const int nf_w = std::max(S(112), tw(L"New folder") + S(16) + S(6) + S(20));
    layout_.picker_new_folder = { x, by, x + nf_w, by + bh };
    x = layout_.picker_new_folder.right + S(4);
    layout_.picker_view = { x, by, x + S(48), by + bh };
    layout_.picker_help = {};

    // Bottom footer: label + field (+ type filter) + [Cancel] [Open/Save] on one row,
    // vertically centered in the footer.
    const int footer_top = client_h_ - S(kPickerFooterH);
    layout_.picker_footer = { 0, footer_top, client_w_, client_h_ };
    const int row_h = S(kPickerFieldH);
    const int row_y = footer_top + (S(kPickerFooterH) - row_h) / 2;
    const std::wstring label_text = picker_mode_ == static_cast<int>(core::PickerMode::PickFolder)
                                        ? L"Folder:"
                                        : L"File name:";
    const int label_w = std::max(S(64), static_cast<int>(text_measure(fonts_.app_body, label_text).cx));
    const int label_left = S(16);
    layout_.picker_label = { label_left, row_y, label_left + label_w, row_y + row_h };
    const int field_left = layout_.picker_label.right + S(kPickerLabelGap);
    const int right = client_w_ - S(16);
    // Buttons sit on the same row, primary at the far right, Cancel before it.
    const int cw = std::max(S(88), static_cast<int>(text_measure(fonts_.tab, L"Cancel").cx) + S(24));
    const std::wstring ok_label = picker_ok_label();
    const int sw = std::max(S(88), static_cast<int>(text_measure(fonts_.tab, ok_label.c_str()).cx) + S(24));
    layout_.picker_select = { right - sw, row_y, right, row_y + row_h };
    layout_.picker_cancel = { layout_.picker_select.left - S(8) - cw, row_y,
                              layout_.picker_select.left - S(8), row_y + row_h };
    const int controls_right = layout_.picker_cancel.left - S(kPickerFieldGap);
    if (picker_mode_ == static_cast<int>(core::PickerMode::PickFolder)) {
        layout_.picker_field = { field_left, row_y, controls_right, row_y + row_h };
        layout_.picker_filter = {};
    } else {
        int filter_w = S(kPickerFilterW);
        for (const auto& filter : picker_request_.filters) {
            const int w = static_cast<int>(text_measure(fonts_.app_body, filter.name).cx) + S(44);
            filter_w = std::max(filter_w, w);
        }
        filter_w = std::clamp(filter_w, S(120), S(240));
        layout_.picker_filter = { controls_right - filter_w, row_y, controls_right, row_y + row_h };
        layout_.picker_field = { field_left, row_y, layout_.picker_filter.left - S(kPickerFieldGap), row_y + row_h };
    }
}

void ExplorerApp::layout_picker_overlays()
{
    // Help panel (opened by the "?" command-bar button), centered in the content area.
    const int hw = std::min(S(kPickerHelpPanelW), client_w_ - S(32));
    const int help_top = static_cast<int>(layout_.picker_footer.top);
    const int hh = S(kPickerHelpPanelH);
    const int hx = (client_w_ - hw) / 2;
    const int hy = layout_.content_top + std::max(S(8), (help_top - layout_.content_top - hh) / 2);
    layout_.picker_help_rect = { hx, hy, hx + hw, hy + hh };
    const int close_w = std::max(S(80), static_cast<int>(text_measure(fonts_.body_strong, L"Close").cx) + S(24));
    layout_.picker_help_close = { hx + hw - S(16) - close_w, hy + hh - S(16) - S(32),
                                  hx + hw - S(16), hy + hh - S(16) };

    // Overwrite confirmation panel (save mode).
    const int ow = std::min(S(kPickerOverwriteW), client_w_ - S(32));
    const int oh = S(kPickerOverwriteH);
    const int ox = (client_w_ - ow) / 2;
    const int oy = layout_.content_top + std::max(S(8), (help_top - layout_.content_top - oh) / 2);
    layout_.picker_overwrite_rect = { ox, oy, ox + ow, oy + oh };
    const int no_w = std::max(S(88), static_cast<int>(text_measure(fonts_.body_strong, L"No").cx) + S(24));
    const int yes_w = std::max(S(88), static_cast<int>(text_measure(fonts_.body_strong, L"Yes").cx) + S(24));
    const int br = ox + ow - S(16);
    const int btop = oy + oh - S(16) - S(32);
    layout_.picker_overwrite_no = { br - no_w, btop, br, btop + S(32) };
    layout_.picker_overwrite_yes = { layout_.picker_overwrite_no.left - S(8) - yes_w, btop,
                                     layout_.picker_overwrite_no.left - S(8), btop + S(32) };
}

RECT ExplorerApp::item_checkbox_rect(const RECT& item, bool row_view) const
{
    const int sz = S(kItemCheckboxSize);
    if (row_view) {
        const int h = std::max(0, static_cast<int>(item.bottom - item.top));
        const int top = item.top + (h - sz) / 2;
        int left = item.left + S(kItemCheckboxRowInset);
        // Details: the checkbox belongs to the Name cell (Explorer keeps it with the Name column
        // when columns are reordered or scrolled horizontally), never at the row's far-left edge.
        if (!tabs_.empty() && tab().view == core::ViewMode::Details) {
            for (const DetailCol& col : layout_.detail_cols) {
                if (col.id == core::ColumnId::Name) {
                    left = col.rect.left + S(kItemCheckboxRowInset);
                    break;
                }
            }
        }
        return RECT{ left, top, left + sz, top + sz };
    }
    const int left = item.left + S(kItemCheckboxGridInset);
    const int top = item.top + S(kItemCheckboxGridInset);
    return RECT{ left, top, left + sz, top + sz };
}

void ExplorerApp::layout_visuals()
{
    visuals_.clear();
    visual_index_.clear();
    content_height_ = 0;
    scroll_max_ = 0;
    if (tabs_.empty())
        return;
    TabState& t = tab();
    const RECT vp = layout_.content_viewport;
    const int vp_w = std::max(1, static_cast<int>(vp.right - vp.left));
    const int vp_h = std::max(1, static_cast<int>(vp.bottom - vp.top));
    const bool this_pc = core::is_this_pc(t.path);
    const bool details = t.view == core::ViewMode::Details;
    const bool grid = is_grid_view(t.view);
    const bool tiles = t.view == core::ViewMode::Tiles;
    const bool content = t.view == core::ViewMode::Content;
    const bool compact = compact_view_;

    int y = 0;
    if (details)
        y = S(kDetailsHeaderH);
    else if (this_pc && t.search.empty())
        y = S(kThisPcHeaderH) + S(10);  // "Devices and drives" band above grid/list rows

    const GridSpec spec = grid_spec(t.view);
    int grid_cols = 1;
    int grid_cw = vp_w;
    if (grid) {
        grid_cols = std::max(1, vp_w / S(spec.cell_w));
        grid_cw = vp_w / grid_cols;
    }
    const bool this_pc_cards = this_pc && t.view != core::ViewMode::Details;
    const int card_gap = S(kCardGap);
    const int card_cols = std::max(1, (vp_w + card_gap) / (S(kCardW) + card_gap));
    const int card_w = (card_cols == 1) ? std::min(vp_w, S(kCardW)) : S(kCardW);
    const int card_h = S(kCardH);

    const int tile_gap = S(kTileGap);
    const int tile_cols = std::max(1, (vp_w + tile_gap) / (S(kTileCellW) + tile_gap));
    const int tile_w = (tile_cols == 1) ? std::min(vp_w, S(kTileCellW)) : S(kTileCellW);
    const int tile_h = S(compact ? kTileHCompact : kTileH);

    const int content_row_h = S(kContentRowH);
    const int detail_row = S(compact ? 24 : kRowH);
    const int list_row = S(compact ? 22 : kListRowH);

    const auto& items = t.arrangement.items;
    const auto& groups = t.arrangement.groups;
    int prev_group = -2;
    int col = 0;
    int row_h = 0;
    auto flush_row = [&]() {
        if (col > 0) {
            y += row_h;
            col = 0;
            row_h = 0;
        }
    };

    for (size_t k = 0; k < items.size(); ++k) {
        const int gi = items[k].group;
        if (gi >= 0 && gi != prev_group) {
            flush_row();
            const int gh = grid ? S(kGroupGridH) : S(kGroupRowH);
            Visual hv;
            hv.header = true;
            hv.item = -1;
            hv.label = (gi >= 0 && static_cast<size_t>(gi) < groups.size()) ? groups[static_cast<size_t>(gi)] : L"";
            hv.rect = { 0, y, vp_w, y + gh };
            visuals_.push_back(hv);
            y += gh;
            prev_group = gi;
        }
        RECT r{};
        if (this_pc_cards) {
            const int c = col % card_cols;
            const int x = c * (card_w + card_gap);
            r = { x, y, x + card_w, y + card_h };
            row_h = card_h;
            if (c == card_cols - 1) {
                y += row_h;
                col = 0;
                row_h = 0;
            } else {
                ++col;
            }
        } else if (tiles) {
            const int c = col % tile_cols;
            const int x = c * (tile_w + tile_gap);
            r = { x, y, x + tile_w, y + tile_h };
            row_h = tile_h;
            if (c == tile_cols - 1) {
                y += row_h;
                col = 0;
                row_h = 0;
            } else {
                ++col;
            }
        } else if (grid) {
            const int c = col % grid_cols;
            const int x = c * grid_cw;
            r = { x, y, x + grid_cw, y + S(spec.cell_h) };
            row_h = S(spec.cell_h);
            if (c == grid_cols - 1) {
                y += row_h;
                col = 0;
                row_h = 0;
            } else {
                ++col;
            }
        } else if (content) {
            // Windows 11 Content view: single full-width column, one item per 64 px row.
            r = { 0, y, vp_w, y + content_row_h };
            y += content_row_h;
        } else {
            const int rh = details ? detail_row : list_row;
            r = { 0, y, vp_w, y + rh };
            y += rh;
        }
        Visual v;
        v.header = false;
        v.item = static_cast<int>(k);
        v.rect = r;
        if ((size_t)v.item >= visual_index_.size())
            visual_index_.resize(static_cast<size_t>(v.item) + 1, -1);
        visual_index_[static_cast<size_t>(v.item)] = static_cast<int>(visuals_.size());
        visuals_.push_back(v);
    }
    flush_row();

    content_height_ = std::max(0, y);
    scroll_max_ = std::max(0, content_height_ - vp_h);
    clamp_scroll(t);

    const RECT track = layout_.scrollbar_track;
    const int track_h = std::max(0, static_cast<int>(track.bottom - track.top));
    if (scroll_max_ > 0 && track_h > 0 && content_height_ > 0) {
        int thumb_h = static_cast<int>((static_cast<long long>(track_h) * vp_h) / content_height_);
        thumb_h = std::clamp(thumb_h, std::min(S(32), track_h), track_h);
        const int span = track_h - thumb_h;
        const int ty = track.top + static_cast<int>((static_cast<long long>(t.scroll_y) * span) / scroll_max_);
        layout_.scrollbar_thumb = { track.left, ty, track.right, ty + thumb_h };
    } else {
        layout_.scrollbar_thumb = {};
    }
}

void ExplorerApp::layout_columns_dialog()
{
    // Native Windows 11 dialog surface (App profile: 16 margin/padding, 8 radius, 1 px border,
    // 20/28 subtitle title, 32 px option rows with 20 px checkboxes, 32 px action buttons).
    layout_.col_dialog_rect = {};
    layout_.col_dialog_ok = {};
    layout_.col_dialog_cancel = {};
    layout_.col_dialog_rows.clear();
    if (!columns_dialog_active_)
        return;
    const int row_count = static_cast<int>(core::extra_column_order().size());
    const int pad = S(16);
    const int w = std::min(S(360), std::max(S(280), client_w_ - 2 * pad));
    const int title_h = S(kAppSubtitleLine);
    const int row_h = S(32);
    const int btn_h = S(kButtonH);
    const int list_top_pad = S(12);
    const int footer_gap = S(16);
    const int h = pad + title_h + list_top_pad + row_count * row_h + footer_gap + btn_h + pad;
    const int l = (client_w_ - w) / 2;
    const int t = (client_h_ - h) / 2;
    layout_.col_dialog_rect = { l, t, l + w, t + h };
    int y = t + pad + title_h + list_top_pad;
    for (int i = 0; i < row_count; ++i) {
        layout_.col_dialog_rows.push_back(RECT{ l + S(8), y, l + w - S(8), y + row_h });
        y += row_h;
    }
    const int btn_y = t + h - pad - btn_h;
    const int right = l + w - pad;
    const int ok_w = std::max(S(96), static_cast<int>(text_measure(fonts_.app_body_strong, L"OK").cx) +
                                         S(24));
    const int cancel_w = std::max(S(96), static_cast<int>(text_measure(fonts_.app_body_strong, L"Cancel").cx) +
                                              S(24));
    layout_.col_dialog_cancel = { right - cancel_w, btn_y, right, btn_y + btn_h };
    layout_.col_dialog_ok = { layout_.col_dialog_cancel.left - S(8) - ok_w, btn_y,
                              layout_.col_dialog_cancel.left - S(8), btn_y + btn_h };
    if (columns_dialog_focus_ >= row_count + 2)
        columns_dialog_focus_ = row_count + 1;
}

void ExplorerApp::layout_settings()
{
    layout_.settings_rect = {};
    layout_.settings_prefs_card = {};
    layout_.settings_fonts_card = {};
    layout_.settings_card = {};
    layout_.settings_close = {};
    layout_.settings_link = {};
    layout_.settings_tile = {};
    layout_.settings_name = {};
    layout_.settings_sub = {};
    layout_.settings_tagline = {};
    layout_.settings_status = {};
    layout_.settings_note = {};
    layout_.settings_update = {};
    layout_.settings_cancel = {};
    layout_.settings_progress = {};
    for (int i = 0; i < 4; ++i) {
        layout_.settings_font_rows[i] = {};
        layout_.settings_font_buttons[i] = {};
    }
    for (int i = 0; i < 3; ++i) {
        layout_.settings_toggle_rows[i] = {};
        layout_.settings_toggle_switches[i] = {};
    }
    if (!settings_active_)
        return;
    const int pad = S(kSettingsPad);
    const int card_pad = S(kSettingsCardPad);
    const int w = std::min(S(kSettingsW), std::max(S(360), client_w_ - 2 * pad));
    const int l = (client_w_ - w) / 2;
    const int content_w = w - 2 * pad;
    const int card_inner_w = content_w - 2 * card_pad;
    const int title_h = S(kAppTitleLine);
    const int name_h = S(kAppSubtitleLine);
    const int caption_h = S(kAppCaptionLine);
    const int body_h = S(kAppBodyLine);
    const int card_title_h = S(kAppSubtitleLine);
    const int tile_s = S(40);
    const int identity_h = name_h + caption_h + body_h;
    const int toggle_row_h = S(32);
    const int sw_w = S(40);
    const int sw_h = S(20);

    // Vertical flow: margin, title, identity, GitHub button, Preferences card, Updates card, margin.
    int y = pad;
    const int title_top = y;
    y += title_h + S(kSettingsCardGap);
    const int identity_top = y;
    y += std::max(tile_s, identity_h);
    const int link_h = S(kButtonH);
    const int link_top = y + S(12);
    y = link_top + link_h + S(kSettingsCardGap);
    const int prefs_top = y;
    const int prefs_h = card_pad + card_title_h + S(8) + 3 * toggle_row_h + card_pad;
    y += prefs_h + S(kSettingsCardGap);
    const int fonts_top = y;
    const int font_cell_h = S(36);
    const int fonts_h = card_pad + card_title_h + S(8) + 2 * font_cell_h + card_pad;
    y += fonts_h + S(kSettingsCardGap);
    const int card_top = y;

    const auto status_lines = text_wrap_measure(fonts_.app_body, settings_status_text(), card_inner_w, 2);
    const int status_h = std::max(1, static_cast<int>(status_lines.size())) * body_h;
    const bool show_progress = update_state_ == UpdateUiState::Downloading ||
                               update_state_ == UpdateUiState::Installing ||
                               update_state_ == UpdateUiState::Installed;
    const auto note_lines = text_wrap_measure(fonts_.app_body, settings_note_text(), card_inner_w, 5);
    const int note_h = std::max(1, static_cast<int>(note_lines.size())) * body_h;

    const int card_title_top = card_top + card_pad;
    const int status_top = card_title_top + card_title_h + S(8);
    const int progress_top = status_top + status_h + S(12);
    const int note_top = progress_top + (show_progress ? S(6) + S(12) : 0);
    const int btn_top = note_top + note_h + S(16);
    const int card_bottom = btn_top + S(kButtonH) + card_pad;
    const int total_h = card_bottom + pad;
    const int t = std::max(0, (client_h_ - total_h) / 2);

    layout_.settings_rect = { l, t, l + w, t + total_h };
    layout_.settings_close = { l + w - pad - S(32), t + title_top + (title_h - S(32)) / 2,
                               l + w - pad, t + title_top + (title_h - S(32)) / 2 + S(32) };
    layout_.settings_tile = { l + pad, t + identity_top, l + pad + tile_s, t + identity_top + tile_s };
    const int text_l = layout_.settings_tile.right + S(12);
    const int text_r = l + w - pad;
    layout_.settings_name = { text_l, t + identity_top, text_r, t + identity_top + name_h };
    layout_.settings_sub = { text_l, t + identity_top + name_h, text_r,
                             t + identity_top + name_h + caption_h };
    layout_.settings_tagline = { text_l, t + identity_top + name_h + caption_h, text_r,
                                 t + identity_top + name_h + caption_h + body_h };
    // Standard GitHub button sits under the tagline, aligned with its text column.
    const int label_w = static_cast<int>(text_measure(fonts_.app_body_strong, kAboutGithubLabel).cx);
    const int link_w = std::min(text_r - text_l, std::max(S(96), label_w + S(24)));
    layout_.settings_link = { text_l, t + link_top, text_l + link_w, t + link_top + link_h };

    layout_.settings_prefs_card = { l + pad, t + prefs_top, l + w - pad, t + prefs_top + prefs_h };
    const int prefs_inner_l = layout_.settings_prefs_card.left + card_pad;
    const int prefs_inner_r = layout_.settings_prefs_card.right - card_pad;
    const int rows_top = layout_.settings_prefs_card.top + card_pad + card_title_h + S(8);
    for (int i = 0; i < 3; ++i) {
        const int row_top = rows_top + i * toggle_row_h;
        layout_.settings_toggle_rows[i] = { prefs_inner_l, row_top, prefs_inner_r, row_top + toggle_row_h };
        layout_.settings_toggle_switches[i] = {
            prefs_inner_r - sw_w, row_top + (toggle_row_h - sw_h) / 2, prefs_inner_r,
            row_top + (toggle_row_h - sw_h) / 2 + sw_h
        };
    }
    // Text size card: 2x2 grid (0 sidebar, 1 main / 2 menus, 3 top chrome).
    layout_.settings_fonts_card = { l + pad, t + fonts_top, l + w - pad, t + fonts_top + fonts_h };
    const int col_gap = S(12);
    const int cell_w = (prefs_inner_r - prefs_inner_l - col_gap) / 2;
    const int font_btn_w = S(64);
    for (int i = 0; i < 4; ++i) {
        const int col = i % 2;
        const int row = i / 2;
        const int cell_l = prefs_inner_l + col * (cell_w + col_gap);
        const int row_top = layout_.settings_fonts_card.top + card_pad + card_title_h + S(8) +
                            row * font_cell_h;
        layout_.settings_font_rows[i] = { cell_l, row_top, cell_l + cell_w, row_top + font_cell_h };
        layout_.settings_font_buttons[i] = {
            cell_l + cell_w - font_btn_w, row_top + (font_cell_h - S(kButtonH)) / 2,
            cell_l + cell_w, row_top + (font_cell_h - S(kButtonH)) / 2 + S(kButtonH)
        };
    }

    layout_.settings_card = { l + pad, t + card_top, l + w - pad, t + card_bottom };
    const int inner_l = layout_.settings_card.left + card_pad;
    const int inner_r = layout_.settings_card.right - card_pad;
    layout_.settings_status = { inner_l, t + status_top, inner_r, t + status_top + status_h };
    if (show_progress)
        layout_.settings_progress = { inner_l, t + progress_top, inner_r, t + progress_top + S(6) };
    layout_.settings_note = { inner_l, t + note_top, inner_r, t + note_top + note_h };

    static const wchar_t* const kLabels[] = { L"Check for updates", L"Download & install", L"Checking...",
                                              L"Downloading...",    L"Installing...",       L"Update installed",
                                              L"Retry" };
    int bw = S(96);
    for (const wchar_t* label : kLabels)
        bw = std::max(bw, static_cast<int>(text_measure(fonts_.app_body_strong, label).cx) + S(24));
    const int cw = std::max(S(96), static_cast<int>(text_measure(fonts_.app_body_strong, L"Cancel").cx) + S(24));
    const int buttons_top = t + btn_top;
    if (settings_cancel_visible()) {
        layout_.settings_cancel = { inner_r - cw, buttons_top, inner_r, buttons_top + S(kButtonH) };
        layout_.settings_update = { layout_.settings_cancel.left - S(8) - bw, buttons_top,
                                    layout_.settings_cancel.left - S(8), buttons_top + S(kButtonH) };
    } else {
        layout_.settings_update = { inner_r - bw, buttons_top, inner_r, buttons_top + S(kButtonH) };
        layout_.settings_cancel = {};
    }
}

void ExplorerApp::layout_folder_options()
{
    layout_.fo_rect = {};
    layout_.fo_page = {};
    layout_.fo_tab_general = {};
    layout_.fo_tab_view = {};
    layout_.fo_group_browse = {};
    layout_.fo_group_click = {};
    layout_.fo_group_files = {};
    layout_.fo_group_nav = {};
    layout_.fo_group_pins = {};
    layout_.fo_import_pins = {};
    layout_.fo_restore_quick = {};
    layout_.fo_restore = {};
    layout_.fo_ok = {};
    layout_.fo_apply = {};
    layout_.fo_cancel = {};
    layout_.fo_option_rects.assign(static_cast<size_t>(FolderOption::Count), RECT{});
    folder_options_focus_order_.clear();
    if (!folder_options_active_)
        return;

    const int pad = S(16);
    const int w = std::min(S(560), std::max(S(360), client_w_ - 2 * pad));
    const int l = (client_w_ - w) / 2;
    const int r = l + w;
    const int title_h = S(kAppSubtitleLine);
    const int tab_h = S(32);
    const int row_h = S(32);
    const int group_title_h = S(20);
    const int group_top_pad = S(8);
    const int group_bottom_pad = S(8);
    const int group_gap = S(12);

    auto group_height = [&](int rows, int extra_h) {
        return group_top_pad + group_title_h + S(4) + rows * row_h + extra_h + group_bottom_pad;
    };
    const int pins_button_gap = S(8);  // breathing room between the stacked Quick access buttons
    const int general_browse_h = group_height(2, 0);
    const int general_click_h = group_height(2, 0);
    const int general_pins_h = group_height(2, pins_button_gap);
    const int view_files_h = group_height(6, S(kAppBodyLine));  // 4 checkboxes + 2 radios + label
    const int view_nav_h = group_height(2, 0);
    const int general_content_h =
        S(12) + general_browse_h + group_gap + general_click_h + group_gap + general_pins_h + S(12);
    const int view_content_h = S(12) + view_files_h + group_gap + view_nav_h + S(12);
    const int page_h = std::max(general_content_h, view_content_h);

    const int title_top = pad;
    const int tab_y = title_top + title_h + S(12);
    const int tab_w = std::max(S(88), static_cast<int>(text_measure(fonts_.app_body, L"General").cx) + S(48));
    const int views_w = std::max(S(88), static_cast<int>(text_measure(fonts_.app_body, L"View").cx) + S(48));
    layout_.fo_tab_general = { l + pad, tab_y, l + pad + tab_w, tab_y + tab_h };
    layout_.fo_tab_view = { layout_.fo_tab_general.right + S(2), tab_y,
                            layout_.fo_tab_general.right + S(2) + views_w, tab_y + tab_h };
    const int page_top = tab_y + tab_h;
    layout_.fo_page = { l + pad, page_top, r - pad, page_top + page_h };

    const int content_l = layout_.fo_page.left + S(12);
    const int content_r = layout_.fo_page.right - S(12);

    // General tab groups.
    int y = page_top + S(12);
    layout_.fo_group_browse = { content_l, y, content_r, y + general_browse_h };
    y = layout_.fo_group_browse.bottom + group_gap;
    layout_.fo_group_click = { content_l, y, content_r, y + general_click_h };
    y = layout_.fo_group_click.bottom + group_gap;
    layout_.fo_group_pins = { content_l, y, content_r, y + general_pins_h };
    {
        const int import_w = std::max(
            S(96), static_cast<int>(text_measure(fonts_.app_body_strong,
                                                 L"Import pinned folders from Explorer").cx) +
                       S(24));
        const int row_top = layout_.fo_group_pins.top + group_top_pad + group_title_h + S(4);
        layout_.fo_import_pins = { layout_.fo_group_pins.left + S(12), row_top,
                                   layout_.fo_group_pins.left + S(12) + import_w, row_top + row_h };
        const int restore_w = std::max(
            S(96), static_cast<int>(text_measure(fonts_.app_body_strong,
                                                 L"Restore Quick access defaults").cx) +
                       S(24));
        const int second_top = row_top + row_h + pins_button_gap;
        layout_.fo_restore_quick = { layout_.fo_group_pins.left + S(12), second_top,
                                     layout_.fo_group_pins.left + S(12) + restore_w,
                                     second_top + row_h };
    }

    // View tab groups.
    y = page_top + S(12);
    layout_.fo_group_files = { content_l, y, content_r, y + view_files_h };
    y = layout_.fo_group_files.bottom + group_gap;
    layout_.fo_group_nav = { content_l, y, content_r, y + view_nav_h };

    auto row_at = [&](const RECT& group, int row, int extra_above) {
        const int top = group.top + group_top_pad + group_title_h + S(4) + extra_above + row * row_h;
        return RECT{ group.left + S(8), top, group.right - S(8), top + row_h };
    };
    using FO = FolderOption;
    auto set_opt = [&](FO id, const RECT& rect) {
        layout_.fo_option_rects[static_cast<size_t>(id)] = rect;
    };
    set_opt(FO::OpenSameWindow, row_at(layout_.fo_group_browse, 0, 0));
    set_opt(FO::OpenNewWindow, row_at(layout_.fo_group_browse, 1, 0));
    set_opt(FO::SingleClick, row_at(layout_.fo_group_click, 0, 0));
    set_opt(FO::DoubleClick, row_at(layout_.fo_group_click, 1, 0));
    set_opt(FO::AlwaysShowIcons, row_at(layout_.fo_group_files, 0, 0));
    set_opt(FO::CompactView, row_at(layout_.fo_group_files, 1, 0));
    const int hidden_label_h = S(kAppBodyLine);
    set_opt(FO::ShowHidden, row_at(layout_.fo_group_files, 2, hidden_label_h));
    set_opt(FO::DontShowHidden, row_at(layout_.fo_group_files, 3, hidden_label_h));
    set_opt(FO::HideExtensions, row_at(layout_.fo_group_files, 4, hidden_label_h));
    set_opt(FO::HideOsFiles, row_at(layout_.fo_group_files, 5, hidden_label_h));
    set_opt(FO::ItemCheckBoxes, row_at(layout_.fo_group_nav, 0, 0));
    set_opt(FO::FullPathTitle, row_at(layout_.fo_group_nav, 1, 0));

    // Bottom button row: Restore Defaults (left), OK / Apply / Cancel (right, Cancel last).
    const int btn_h = S(kButtonH);
    const int btn_y = layout_.fo_page.bottom + S(16);
    auto btn_w = [&](const wchar_t* label) {
        return std::max(S(96), static_cast<int>(text_measure(fonts_.app_body_strong, label).cx) + S(24));
    };
    const int cancel_w = btn_w(L"Cancel");
    const int apply_w = btn_w(L"Apply");
    const int ok_w = btn_w(L"OK");
    const int restore_w = btn_w(L"Restore Defaults");
    layout_.fo_cancel = { r - pad - cancel_w, btn_y, r - pad, btn_y + btn_h };
    layout_.fo_apply = { layout_.fo_cancel.left - S(8) - apply_w, btn_y,
                         layout_.fo_cancel.left - S(8), btn_y + btn_h };
    layout_.fo_ok = { layout_.fo_apply.left - S(8) - ok_w, btn_y, layout_.fo_apply.left - S(8),
                      btn_y + btn_h };
    layout_.fo_restore = { l + pad, btn_y, l + pad + restore_w, btn_y + btn_h };

    const int total_h = btn_y + btn_h + pad;
    const int t = std::max(0, (client_h_ - total_h) / 2);
    const int dy = t;
    auto shift = [&](RECT& rect) {
        if (rect.right > rect.left && rect.bottom > rect.top) {
            rect.top += dy;
            rect.bottom += dy;
        }
    };
    shift(layout_.fo_tab_general);
    shift(layout_.fo_tab_view);
    shift(layout_.fo_page);
    shift(layout_.fo_group_browse);
    shift(layout_.fo_group_click);
    shift(layout_.fo_group_files);
    shift(layout_.fo_group_nav);
    shift(layout_.fo_group_pins);
    shift(layout_.fo_import_pins);
    shift(layout_.fo_restore_quick);
    for (RECT& rect : layout_.fo_option_rects)
        shift(rect);
    shift(layout_.fo_restore);
    shift(layout_.fo_ok);
    shift(layout_.fo_apply);
    shift(layout_.fo_cancel);
    layout_.fo_rect = { l, t, r, t + total_h };

    // Keyboard focus order: tabs, active tab controls, then the action buttons.
    folder_options_focus_order_.push_back(Hit{ Hit::Kind::FolderOptionsTab, 0 });
    folder_options_focus_order_.push_back(Hit{ Hit::Kind::FolderOptionsTab, 1 });
    auto add_option = [&](FolderOption id) {
        folder_options_focus_order_.push_back(Hit{ Hit::Kind::FolderOptionsRow, static_cast<int>(id) });
    };
    if (folder_options_tab_ == 0) {
        add_option(FolderOption::OpenSameWindow);
        add_option(FolderOption::OpenNewWindow);
        add_option(FolderOption::SingleClick);
        add_option(FolderOption::DoubleClick);
        folder_options_focus_order_.push_back(Hit{ Hit::Kind::FolderOptionsImportPins, -1 });
        folder_options_focus_order_.push_back(Hit{ Hit::Kind::FolderOptionsRestoreQuick, -1 });
    } else {
        add_option(FolderOption::AlwaysShowIcons);
        add_option(FolderOption::CompactView);
        add_option(FolderOption::ShowHidden);
        add_option(FolderOption::DontShowHidden);
        add_option(FolderOption::HideExtensions);
        add_option(FolderOption::HideOsFiles);
        add_option(FolderOption::ItemCheckBoxes);
        add_option(FolderOption::FullPathTitle);
    }
    folder_options_focus_order_.push_back(Hit{ Hit::Kind::FolderOptionsRestore, -1 });
    folder_options_focus_order_.push_back(Hit{ Hit::Kind::FolderOptionsOk, -1 });
    folder_options_focus_order_.push_back(Hit{ Hit::Kind::FolderOptionsApply, -1 });
    folder_options_focus_order_.push_back(Hit{ Hit::Kind::FolderOptionsCancel, -1 });
    if (folder_options_focus_ >= static_cast<int>(folder_options_focus_order_.size()))
        folder_options_focus_ = static_cast<int>(folder_options_focus_order_.size()) - 1;
}

void ExplorerApp::position_menus()
{
    // Usable area in client coordinates: 8 px logical margin inside the client, intersected with
    // the current monitor work area when the window placement is known (so popups clamp to the
    // screen as well as the window and never spill off a partially off-screen window).
    RECT bounds{ S(8), S(8), client_w_ - S(8), client_h_ - S(8) };
    if (!window_maximized_ && window_x_ >= 0 && window_y_ >= 0) {
        POINT center{ window_x_ + client_w_ / 2, window_y_ + client_h_ / 2 };
        HMONITOR mon = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi)) {
            const int vl = mi.rcWork.left - window_x_;
            const int vt = mi.rcWork.top - window_y_;
            const int vr = mi.rcWork.right - window_x_;
            const int vb = mi.rcWork.bottom - window_y_;
            bounds.left = std::max(static_cast<int>(bounds.left), vl);
            bounds.top = std::max(static_cast<int>(bounds.top), vt);
            bounds.right = std::min(static_cast<int>(bounds.right), vr);
            bounds.bottom = std::min(static_cast<int>(bounds.bottom), vb);
        }
    }
    if (bounds.right - bounds.left < S(120) || bounds.bottom - bounds.top < S(120))
        bounds = RECT{ S(8), S(8), client_w_ - S(8), client_h_ - S(8) };
    const int avail_w = std::max(S(80), static_cast<int>(bounds.right - bounds.left));
    const int avail_h = std::max(S(40), static_cast<int>(bounds.bottom - bounds.top));

    for (size_t mi = 0; mi < menus_.size(); ++mi) {
        Menu& m = menus_[mi];
        const MenuStyle st = menu_style(m.kind, m.classic_style);
        int w = S(st.width);
        if (m.kind == MenuKind::More) {
            // Keep the command-bar flyout wide enough for the dynamic pin/unpin label.
            for (const auto& it : m.items) {
                if (it.kind != MenuItem::Kind::Item)
                    continue;
                const int tw = static_cast<int>(text_measure(fonts_.menu_flyout, it.label).cx);
                const int right = S(it.submenu != MenuKind::None ? st.chevron_right + 10 : 12);
                w = std::max(w, S(st.text_x) + tw + right + S(2));
            }
        } else if (m.kind == MenuKind::Context || m.kind == MenuKind::OpenWithSub ||
            m.kind == MenuKind::SendToSub || m.kind == MenuKind::ShellSub) {
            // Modern Win11 menu keeps a fixed 326 px width (labels ellipsize); classic grows
            // with its longest label from the 278 px floor.
            if (!st.modern) {
                const UiFont& mf = fonts_.menu_classic;
                for (const auto& it : m.items) {
                    if (it.kind != MenuItem::Kind::Item)
                        continue;
                    const int tw = static_cast<int>(text_measure(mf, it.label).cx);
                    const int right = S(it.submenu != MenuKind::None ? st.chevron_right + 14 : 12);
                    w = std::max(w, S(st.text_x) + tw + right);
                }
            }
        } else if (m.kind == MenuKind::EditContext) {
            // Fit label + right-aligned shortcut hint so the edit menu never clips/ellipsizes.
            for (const auto& it : m.items) {
                if (it.kind != MenuItem::Kind::Item)
                    continue;
                const int tw = static_cast<int>(text_measure(fonts_.menu, it.label).cx);
                int extra = 0;
                if (!it.shortcut.empty())
                    extra = static_cast<int>(text_measure(fonts_.menu, it.shortcut).cx) + S(16);
                w = std::max(w, S(st.text_x) + tw + extra + S(12) + S(2));
            }
        }
        w = std::min(w, avail_w);
        const int border = std::max(1, S(1));
        const int bar_divider = S(1);
        const int bar_h = S(58);
        const int bar_block = bar_h + border;
        bool show_bar = mi == 0 && st.modern && m.kind == MenuKind::Context &&
                        modern_context_bar_applicable();
        int y = S(st.pad_top);
        std::vector<int> rel_top;
        std::vector<int> rel_bottom;
        for (const auto& it : m.items) {
            const int ih = it.kind == MenuItem::Kind::Separator ? S(st.sep_h) : S(st.row_h);
            rel_top.push_back(y);
            rel_bottom.push_back(y + ih);
            y += ih;
        }
        const int total_no_bar = y + S(st.pad_bottom);
        int content_h = total_no_bar + (show_bar ? bar_block : 0);
        bool scrollable = content_h > avail_h;
        if (scrollable && show_bar) {
            // Keep scrolling simple when a tall menu cannot fit: drop the bar block.
            show_bar = false;
            content_h = total_no_bar;
            scrollable = content_h > avail_h;
        }
        bool footer_pinned = false;
        if (scrollable && mi == 0 && st.modern && m.kind == MenuKind::Context &&
            m.items.size() >= 2 && m.items[m.items.size() - 2].kind == MenuItem::Kind::Separator &&
            core::iequals(m.items.back().label, L"Show more options")) {
            footer_pinned = true;
        }
        const int h = scrollable ? avail_h : content_h;
        m.content_h = content_h;
        m.scrollable = scrollable;
        if (scrollable)
            m.scroll = std::clamp(m.scroll, 0, std::max(0, content_h - h));
        else
            m.scroll = 0;

        int left = 0;
        int top = 0;
        bool open_up = false;
        if (mi == 0) {
            if (m.from_context) {
                // Win11: open at the cursor; choose the side with real room (down when it fits,
                // otherwise up when it fits), and when neither side fits pick the roomier side
                // instead of always bottom-clamping. Command-bar side follows this decision.
                left = m.anchor.x;
                if (left + w > bounds.right) {
                    const int flipped = m.anchor.x - w;
                    left = flipped >= bounds.left ? flipped : static_cast<int>(bounds.right) - w;
                }
                left = std::clamp(left, static_cast<int>(bounds.left),
                                  std::max(static_cast<int>(bounds.left), static_cast<int>(bounds.right) - w));
                const int space_below = static_cast<int>(bounds.bottom) - m.anchor.y;
                const int space_above = m.anchor.y - static_cast<int>(bounds.top);
                if (space_below >= h) {
                    open_up = false;
                    top = m.anchor.y;
                } else if (space_above >= h) {
                    open_up = true;
                    top = m.anchor.y - h;
                } else if (space_above > space_below) {
                    open_up = true;
                    top = static_cast<int>(bounds.top);
                } else {
                    open_up = false;
                    top = static_cast<int>(bounds.bottom) - h;
                }
                top = std::clamp(top, static_cast<int>(bounds.top),
                                 std::max(static_cast<int>(bounds.top), static_cast<int>(bounds.bottom) - h));
            } else {
                // Dropdown anchored to a command-bar button: align below-left, shift to stay on screen.
                left = m.anchor.x;
                if (left + w > bounds.right)
                    left = static_cast<int>(bounds.right) - w;
                left = std::clamp(left, static_cast<int>(bounds.left),
                                  std::max(static_cast<int>(bounds.left), static_cast<int>(bounds.right) - w));
                top = m.anchor.y;
                if (top + h > bounds.bottom)
                    top = static_cast<int>(bounds.bottom) - h;
                top = std::clamp(top, static_cast<int>(bounds.top),
                                 std::max(static_cast<int>(bounds.top), static_cast<int>(bounds.bottom) - h));
            }
        } else {
            const Menu& parent = menus_[mi - 1];
            const MenuItem* pitem = nullptr;
            if (m.parent_row >= 0 && static_cast<size_t>(m.parent_row) < parent.items.size())
                pitem = &parent.items[static_cast<size_t>(m.parent_row)];
            const int overlap = 0;  // submenus never cover their parent panel
            if (pitem) {
                // Open to the right, top aligned with the hovered item; flip left when there is
                // no room on the right, then clamp vertically into the usable area.
                left = static_cast<int>(parent.rect.right);
                if (left + w > bounds.right) {
                    const int flipped = static_cast<int>(parent.rect.left) - w;
                    if (flipped >= bounds.left) {
                        left = flipped;
                    } else {
                        const int space_right = static_cast<int>(bounds.right) - static_cast<int>(parent.rect.right);
                        const int space_left = static_cast<int>(parent.rect.left) - static_cast<int>(bounds.left);
                        left = space_right >= space_left ? static_cast<int>(parent.rect.right)
                                                         : static_cast<int>(parent.rect.left) - w;
                    }
                }
                left = std::clamp(left, static_cast<int>(bounds.left),
                                  std::max(static_cast<int>(bounds.left), static_cast<int>(bounds.right) - w));
                top = static_cast<int>(pitem->rect.top);
                if (top + h > bounds.bottom)
                    top = static_cast<int>(bounds.bottom) - h;
                top = std::clamp(top, static_cast<int>(bounds.top),
                                 std::max(static_cast<int>(bounds.top), static_cast<int>(bounds.bottom) - h));
            } else {
                left = std::clamp(static_cast<int>(parent.rect.right) - overlap, static_cast<int>(bounds.left),
                                  std::max(static_cast<int>(bounds.left), static_cast<int>(bounds.right) - w));
                top = std::clamp(static_cast<int>(parent.rect.top), static_cast<int>(bounds.top),
                                 std::max(static_cast<int>(bounds.top), static_cast<int>(bounds.bottom) - h));
            }
        }
        bool bar_top = false;
        if (show_bar) {
            // Bar sits on the cursor-near side of the chosen direction: top when opening
            // downward, bottom when opening upward (even if height clamping shifts the rect).
            bar_top = !open_up;
            if (bar_top) {
                for (int& v : rel_top)
                    v += bar_block;
                for (int& v : rel_bottom)
                    v += bar_block;
            }
        }
        m.command_bar = show_bar;
        m.command_bar_top = bar_top;
        m.command_bar_rect = {};
        for (RECT& br : m.command_buttons)
            br = {};
        m.footer_pinned = footer_pinned;
        m.footer_sep_rect = {};
        m.footer_rect = {};
        m.rect = { left, top, left + w, top + h };
        if (show_bar) {
            if (bar_top)
                m.command_bar_rect = { left + border, top + border, left + w - border, top + border + bar_h };
            else
                m.command_bar_rect = { left + border, top + h - border - bar_h, left + w - border, top + h - border };
            const int inner_w = std::max(1, w - 2 * border - 4 * bar_divider);
            const int bw = std::max(1, inner_w / 5);
            for (int bi = 0; bi < 5; ++bi) {
                const int bl = left + border + bi * (bw + bar_divider);
                m.command_buttons[bi] = { bl, m.command_bar_rect.top, bl + bw, m.command_bar_rect.bottom };
            }
        }
        for (size_t i = 0; i < m.items.size(); ++i) {
            auto& it = m.items[i];
            if (footer_pinned && i + 2 == m.items.size()) {
                const int row_bottom = top + h - S(st.pad_bottom);
                it.rect = { left, row_bottom - S(st.row_h) - S(st.sep_h), left + w,
                            row_bottom - S(st.row_h) };
                m.footer_sep_rect = it.rect;
                continue;
            }
            if (footer_pinned && i + 1 == m.items.size()) {
                const int row_bottom = top + h - S(st.pad_bottom);
                it.rect = { left, row_bottom - S(st.row_h), left + w, row_bottom };
                m.footer_rect = it.rect;
                continue;
            }
            it.rect = { left, top + rel_top[i] - m.scroll, left + w, top + rel_bottom[i] - m.scroll };
        }
    }
}

}  // namespace ui
