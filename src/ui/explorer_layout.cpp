#include "explorer_app.h"
#include "metrics.h"

#include <algorithm>
#include <cmath>

namespace ui {

using namespace metrics;

int ExplorerApp::S(int logical) const
{
    return MulDiv(logical, dpi_, 96);
}

MenuStyle ExplorerApp::menu_style(MenuKind kind)
{
    MenuStyle s;
    switch (kind) {
    case MenuKind::View:
        s.width = 187; s.mark_x = 21; s.icon_x = 50; s.icon_size = 18; s.text_x = 71;
        s.chevron_right = 18; s.bullet_marks = true; s.bullet_style = true; s.icons = true;
        break;
    case MenuKind::ShowSub:
        s.width = 216; s.mark_x = 21; s.icon_x = 51; s.icon_size = 18; s.text_x = 71;
        s.chevron_right = 14; s.check_marks = true; s.icons = true;
        break;
    case MenuKind::Sort:
        s.width = 152; s.mark_x = 20; s.text_x = 43; s.chevron_right = 20;
        s.full_sep = true; s.bullet_marks = true; s.bullet_style = true;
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
        s.width = 324; s.icon_x = 22; s.icon_size = 18; s.text_x = 44; s.chevron_right = 12;
        break;
    case MenuKind::Context:
    case MenuKind::OpenWithSub:
    case MenuKind::SendToSub:
        // Real classic Win11 context menu measurements: 238 px wide, 24 px rows, 8 px separator
        // blocks with 4 px horizontal margin, 4 px top/bottom padding, text at 36 px leaving a
        // 16 px icon slot at 10 px for shell/third-party items (standard rows stay text-only),
        // thin neutral chevrons (not accent blue).
        s.width = 238; s.row_h = 24; s.sep_h = 8; s.pad_y = 4;
        s.pad_top = 4; s.pad_bottom = 4;
        s.icon_x = 18; s.icon_size = 16;
        s.text_x = 36; s.chevron_right = 16; s.sep_inset = 4;
        s.full_sep = false; s.icons = true; s.accent_chevron = false;
        break;
    default:
        break;
    }
    return s;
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
    if (tabs_.empty())
        return;
    relayout_tabs();
    relayout_nav_row();
    compute_crumbs();
    relayout_command_bar();
    relayout_content_frame();
    relayout_nav_pane();
    layout_visuals();
    layout_dialog();
    layout_settings();
    position_menus();
}

void ExplorerApp::relayout_tabs()
{
    layout_.tab_strip = { 0, 0, client_w_, S(kTabStripH) };
    const int capW = S(kCaptionW);
    const int capH = S(kCaptionH);
    const int capTop = (S(kTabStripH) - capH) / 2;
    layout_.caption_close = { client_w_ - capW, capTop, client_w_, capTop + capH };
    layout_.caption_max = { client_w_ - 2 * capW, capTop, client_w_ - capW, capTop + capH };
    layout_.caption_min = { client_w_ - 3 * capW, capTop, client_w_ - 2 * capW, capTop + capH };
    layout_.tab_rects.clear();
    layout_.tab_close_rects.clear();

    const int n = static_cast<int>(tabs_.size());
    const int start_x = S(8);
    const int limit = layout_.caption_min.left - S(4);
    const int plus_reserve = S(34);
    int avail = limit - start_x - plus_reserve;
    int slot = std::min(S(kTabSlotW), avail / std::max(1, n));
    if (slot < S(kTabMinW))
        slot = S(kTabMinW);
    if (slot < S(56))
        slot = S(56);
    int x = start_x;
    for (int i = 0; i < n; ++i) {
        RECT r{ x, S(kTabTop), x + slot, S(kTabStripH) };
        layout_.tab_rects.push_back(r);
        RECT close{ r.right - S(32), S(10), r.right - S(8), S(34) };
        layout_.tab_close_rects.push_back(close);
        x += slot;
    }
    const int last_right = x;
    int nl = last_right + S(kNewTabOffset - kNewTabW / 2);
    if (nl + S(kNewTabW) > limit)
        nl = limit - S(kNewTabW);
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
        *buttons[i] = { cx - S(kNavBtnPitch / 2), btn_y, cx + S(kNavBtnPitch / 2), btn_y + btn_h };
    }

    const int top = S(kTabStripH + kAddrTop);
    const int bottom = top + S(kAddrH);
    const int addr_left = S(kAddrLeft);
    const int right = client_w_ - S(kSearchRightMargin);
    int search_w = S(kSearchMaxW);
    const int min_addr = S(180);
    const int room = right - S(kAddrLeft) - S(8) - min_addr;
    if (search_w > room)
        search_w = std::max(S(100), room);
    layout_.search = { right - search_w, top, right, bottom };
    layout_.address = { addr_left, top, layout_.search.left - S(8), bottom };
    layout_.search_clear = { layout_.search.right - S(30), layout_.search.top + S(2),
                             layout_.search.right - S(2), layout_.search.bottom - S(2) };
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
    const std::wstring norm = core::normalize_path_lexical(path);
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
        if (c.rect.right <= c.rect.left)
            break;
        layout_.crumbs.push_back(c);
        x += w + chev_w;
        if (x >= inner_right)
            break;
    }
}

void ExplorerApp::relayout_command_bar()
{
    layout_.command_bar = { 0, S(kCmdY), client_w_, S(kTopH) };
    const int top = S(kCmdY + kCmdTop);
    const int bottom = top + S(kCmdBtnH);
    const int btn_h = S(kCmdBtnH);
    const int gap = S(kCmdGap);
    const int pad = S(kCmdPadX);
    const UiFont& cmd = fonts_.cmd;
    auto tw = [&](const wchar_t* text) { return static_cast<int>(text_measure(cmd, text).cx); };

    // Preview toggle, right aligned.
    const int prev_w = pad + S(16) + S(5) + tw(L"Preview") + pad;
    const int prev_right = client_w_ - S(12);
    layout_.btn_preview = { prev_right - prev_w, top, prev_right, bottom };

    const TabState& t = tab();
    bool image_selected = false;
    bool zip_selected = false;
    const bool this_pc = core::is_this_pc(t.path);
    if (!this_pc && core::selected_count(t.selected) == 1) {
        const auto entries = selected_entries();
        if (!entries.empty()) {
            image_selected = entries[0]->is_image && !entries[0]->is_dir && !entries[0]->is_drive;
            zip_selected = !entries[0]->is_dir && core::extension_lower(entries[0]->name) == L".zip";
        }
    }

    const int chev = S(kCmdChevronGap) + S(kCmdChevronSize);
    const int new_w = pad + S(16) + S(5) + tw(L"New") + chev + pad;
    const int btn_w = S(kCmdIconBtnW);
    const int bg_w = S(8) + S(16) + S(5) + tw(L"Set as background") + S(8);
    const int rotl_w = S(8) + S(16) + S(5) + tw(L"Rotate left") + S(8);
    const int rotr_w = S(8) + S(16) + S(5) + tw(L"Rotate right") + S(8);
    const int extract_w = S(8) + S(16) + S(5) + tw(L"Extract all") + S(8);
    const int sort_w = pad + S(16) + S(4) + tw(L"Sort") + chev + pad;
    const int view_w = pad + S(16) + S(4) + tw(L"View") + chev + pad;
    const int more_w = S(38);
    const int icon_pill_w = S(36);

    auto compute = [&](bool image_mode, bool zip_mode, bool compact_pills, bool store) -> int {
        int x = S(12);
        if (store)
            layout_.btn_new = { x, top, x + new_w, bottom };
        x += new_w + S(8) + S(6);  // separator gap + inset
        RECT* icons[6] = { &layout_.btn_cut, &layout_.btn_copy, &layout_.btn_paste,
                           &layout_.btn_rename, &layout_.btn_share, &layout_.btn_delete };
        for (RECT* r : icons) {
            if (store)
                *r = { x, top, x + btn_w, bottom };
            x += btn_w + gap;
        }
        x += S(8) - gap + S(6);  // separator after Delete
        if (store) {
            layout_.btn_set_bg = {};
            layout_.btn_rotate_left = {};
            layout_.btn_rotate_right = {};
            layout_.btn_extract_all = {};
            layout_.btn_sort = {};
            layout_.btn_view = {};
        }
        if (image_mode) {
            RECT a{ x, top, x + bg_w, bottom };
            if (store) layout_.btn_set_bg = a;
            x += bg_w + S(2);
            RECT b{ x, top, x + rotl_w, bottom };
            if (store) layout_.btn_rotate_left = b;
            x += rotl_w + S(2);
            RECT c{ x, top, x + rotr_w, bottom };
            if (store) layout_.btn_rotate_right = c;
            x += rotr_w + S(8) + S(6);
        } else if (zip_mode) {
            RECT e{ x, top, x + extract_w, bottom };
            if (store) layout_.btn_extract_all = e;
            x += extract_w + S(8) + S(6);
        } else {
            const int sw = compact_pills ? icon_pill_w : sort_w;
            const int vw = compact_pills ? icon_pill_w : view_w;
            RECT s{ x, top, x + sw, bottom };
            if (store) layout_.btn_sort = s;
            x += sw + S(2);
            RECT v{ x, top, x + vw, bottom };
            if (store) layout_.btn_view = v;
            x += vw + S(8) + S(6);
        }
        RECT m{ x, top, x + more_w, bottom };
        if (store) layout_.btn_more = m;
        x += more_w;
        return x;
    };

    bool image_mode = image_selected;
    bool zip_mode = !image_mode && zip_selected;
    bool compact_pills = false;
    int end = compute(image_mode, zip_mode, false, false);
    if (end > layout_.btn_preview.left - S(8)) {
        // Contextual groups do not fit in narrow windows: fall back to the standard bar.
        image_mode = false;
        zip_mode = false;
        compact_pills = true;
        end = compute(false, false, true, false);
        if (end > layout_.btn_preview.left - S(8))
            compact_pills = false;
    }
    (void)btn_h;
    compute(image_mode, zip_mode, compact_pills, true);
    layout_.show_image_actions = image_mode;
    layout_.show_zip_actions = zip_mode;
    layout_.cmd_compact_pills = compact_pills;
}

void ExplorerApp::relayout_content_frame()
{
    const int content_top = S(kTopH);
    layout_.content_top = content_top;
    const int status_top = std::max(content_top + S(80), client_h_ - S(kStatusH));
    layout_.status = { 0, status_top, client_w_, client_h_ };
    layout_.status_preview_toggle = { client_w_ - S(38), status_top, client_w_ - S(8), client_h_ };
    layout_.status_details_toggle = { client_w_ - S(68), status_top, client_w_ - S(38), client_h_ };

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
    layout_.content = { content_left, content_top, client_w_, status_top };

    const bool pane_visible = preview_pane_ || details_pane_;
    if (pane_visible) {
        const int content_w = static_cast<int>(layout_.content.right - layout_.content.left);
        const int pw = std::clamp(S(pane_width_), S(200), std::max(S(200), content_w / 2));
        layout_.pane = { layout_.content.right - pw, content_top, layout_.content.right, status_top };
    } else {
        layout_.pane = {};
    }
    const int content_right = pane_visible ? static_cast<int>(layout_.pane.left) - S(1)
                                           : static_cast<int>(layout_.content.right);

    const int vp_l = layout_.content.left + S(kPadLeft);
    const int vp_t = content_top + S(kPadTop);
    const int vp_r = std::max(vp_l + S(60), content_right - S(kScrollReserve));
    const int vp_b = std::max(vp_t + S(40), status_top - S(kPadBottom));
    layout_.content_viewport = { vp_l, vp_t, vp_r, vp_b };
    layout_.scrollbar_track = { vp_r + S(3), vp_t, vp_r + S(3) + S(kScrollbarW), vp_b };
    layout_.scrollbar_thumb = {};

    layout_.details_header = {};
    layout_.detail_cols.clear();
    const TabState& t = tab();
    if (t.view == core::ViewMode::Details) {
        const int vp_w = vp_r - vp_l;
        const bool show_mod = vp_w >= S(380);
        const bool show_type = vp_w >= S(560);
        const int size_w = std::min(S(86), std::max(S(64), vp_w / 5));
        const int mod_w = show_mod ? std::min(S(164), std::max(S(110), vp_w / 4)) : 0;
        const int type_w = show_type ? std::min(S(176), std::max(S(110), vp_w / 4)) : 0;
        const int name_w = std::max(S(80), vp_w - mod_w - type_w - size_w);
        int x = vp_l;
        auto add_col = [&](core::SortField field, const wchar_t* label, int w, bool right) {
            DetailCol col;
            col.field = field;
            col.label = label;
            col.right_align = right;
            col.rect = { x, vp_t, x + w, vp_t + S(kDetailsHeaderH) };
            layout_.detail_cols.push_back(col);
            x += w;
        };
        add_col(core::SortField::Name, L"Name", name_w, false);
        if (show_mod)
            add_col(core::SortField::DateModified, L"Date modified", mod_w, false);
        if (show_type)
            add_col(core::SortField::Type, L"Type", type_w, false);
        add_col(core::SortField::Size, L"Size", size_w, true);
        layout_.details_header = { vp_l, vp_t, vp_r, vp_t + S(kDetailsHeaderH) };
    }
}

void ExplorerApp::relayout_nav_pane()
{
    layout_.nav_rows.clear();
    layout_.has_nav_sep = false;
    layout_.nav_sep_y = 0;
    if (tabs_.empty() || !show_nav_pane_)
        return;
    const TabState& t = tab();
    const int row_h = S(kNavRowItemH);
    const int x0 = S(2);
    const int x1 = std::max(x0 + S(60), static_cast<int>(layout_.nav_pane.right) - S(2));
    int y = layout_.content_top + S(kNavTop);
    auto add_row = [&](NavRow::Kind kind, const std::wstring& label, const std::wstring& path,
                       bool show_chevron, bool interactive_chevron, int folder_kind) {
        NavRow row;
        row.kind = kind;
        row.label = label;
        row.path = path;
        row.rect = { x0, y, x1, y + row_h };
        row.selected = (!path.empty() && core::iequals(t.path, path));
        row.show_chevron = show_chevron;
        row.has_chevron = interactive_chevron;
        row.chevron = { S(4), y + S(4), S(28), y + S(28) };
        row.folder_kind = folder_kind;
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
        layout_.nav_sep_y = y + S(kNavQuickGapTop);
        y = layout_.nav_sep_y + S(kNavQuickGapBottom);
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
}

void ExplorerApp::layout_visuals()
{
    visuals_.clear();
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
        y = S(kThisPcHeaderH);

    const GridSpec spec = grid_spec(t.view);
    int grid_cols = 1;
    int grid_cw = vp_w;
    if (grid) {
        grid_cols = std::max(1, vp_w / S(spec.cell_w));
        grid_cw = vp_w / grid_cols;
    }
    const int card_gap = S(kCardGap);
    const int card_cols = std::max(1, (vp_w + card_gap) / (S(kCardW) + card_gap));
    const int card_w = (card_cols == 1) ? std::min(vp_w, S(kCardW)) : S(kCardW);
    const int card_h = S(kCardH);

    const int tile_gap = S(kTileGap);
    const int tile_cols = std::max(1, (vp_w + tile_gap) / (S(kTileCellW) + tile_gap));
    const int tile_w = (tile_cols == 1) ? std::min(vp_w, S(kTileCellW)) : S(kTileCellW);
    const int tile_h = S(kTileH);

    const int tcols = vp_w >= S(620) ? 2 : 1;
    const int tgap = S(12);
    const int tcell_w = std::max(S(120), (vp_w - tgap * (tcols - 1)) / tcols);
    const int tcell_h = S(kTileContentH);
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
        if (this_pc) {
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
            const int c = col % tcols;
            const int x = c * (tcell_w + tgap);
            r = { x, y, x + tcell_w, y + tcell_h };
            row_h = tcell_h;
            if (c == tcols - 1) {
                y += row_h;
                col = 0;
                row_h = 0;
            } else {
                ++col;
            }
        } else {
            const int rh = details ? detail_row : list_row;
            r = { 0, y, vp_w, y + rh };
            y += rh;
        }
        Visual v;
        v.header = false;
        v.item = static_cast<int>(k);
        v.rect = r;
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

void ExplorerApp::layout_dialog()
{
    layout_.dialog_rect = {};
    layout_.dialog_delete = {};
    layout_.dialog_cancel = {};
    layout_.dialog_close = {};
    if (!confirm_active_)
        return;
    const int w = std::min(S(kDialogW), std::max(S(300), client_w_ - S(24)));
    const int h = std::min(S(kDialogH), std::max(S(190), client_h_ - S(24)));
    const int l = (client_w_ - w) / 2;
    const int t = (client_h_ - h) / 2;
    layout_.dialog_rect = { l, t, l + w, t + h };
    layout_.dialog_close = { l + w - S(12) - S(kDialogCloseSize), t + S(8),
                             l + w - S(12), t + S(8) + S(kDialogCloseSize) };
    const int btn_h = S(kButtonH);
    const int yes_w = std::max(S(kDialogButtonMinW), static_cast<int>(text_measure(fonts_.body_strong, L"Yes").cx) +
                                                      S(kDialogButtonPadX) * 2);
    const int no_w = std::max(S(kDialogButtonMinW), static_cast<int>(text_measure(fonts_.body_strong, L"No").cx) +
                                                     S(kDialogButtonPadX) * 2);
    const int btn_y = layout_.dialog_rect.bottom - S(16) - btn_h;
    const int right = layout_.dialog_rect.right - S(20);
    // Win11 order: Yes (default, left) then No (right), bottom-right aligned.
    layout_.dialog_cancel = { right - no_w, btn_y, right, btn_y + btn_h };
    layout_.dialog_delete = { layout_.dialog_cancel.left - S(8) - yes_w, btn_y,
                              layout_.dialog_cancel.left - S(8), btn_y + btn_h };
}

void ExplorerApp::layout_settings()
{
    layout_.settings_rect = {};
    layout_.settings_card = {};
    layout_.settings_close = {};
    layout_.settings_link = {};
    layout_.settings_update = {};
    layout_.settings_cancel = {};
    layout_.settings_progress = {};
    if (!settings_active_)
        return;
    const int w = std::min(S(kSettingsW), std::max(S(420), client_w_ - S(32)));
    const int h = std::min(S(kSettingsH), std::max(S(380), client_h_ - S(32)));
    const int l = (client_w_ - w) / 2;
    const int t = (client_h_ - h) / 2;
    layout_.settings_rect = { l, t, l + w, t + h };
    layout_.settings_close = { l + w - S(kSettingsPad) - S(32), t + S(16), l + w - S(kSettingsPad),
                               t + S(16) + S(32) };
    const int link_w =
        static_cast<int>(text_measure(fonts_.body, L"github.com/LightSuite/LightExplorer").cx) + S(8);
    layout_.settings_link = { l + S(kSettingsPad), t + S(120), l + S(kSettingsPad) + link_w,
                              t + S(120) + S(24) };
    layout_.settings_card = { l + S(kSettingsPad), t + S(kSettingsCardTop), l + w - S(kSettingsPad),
                              t + h - S(kSettingsPad) };
    const RECT card = layout_.settings_card;
    const int inner_l = card.left + S(kSettingsCardPad);
    const int inner_r = card.right - S(kSettingsCardPad);
    layout_.settings_progress = { inner_l, card.top + S(86), inner_r, card.top + S(86) + S(6) };
    static const wchar_t* const kLabels[] = { L"Check for updates", L"Download & install", L"Checking...",
                                              L"Downloading...",    L"Installing...",       L"Update installed",
                                              L"Retry" };
    int bw = S(120);
    for (const wchar_t* label : kLabels)
        bw = std::max(bw, static_cast<int>(text_measure(fonts_.body_strong, label).cx) + S(kButtonPadX) * 2);
    const int btn_top = card.bottom - S(kSettingsCardPad) - S(kButtonH);
    layout_.settings_update = { inner_r - bw, btn_top, inner_r, btn_top + S(kButtonH) };
    const int cw = std::max(S(72), static_cast<int>(text_measure(fonts_.body_strong, L"Cancel").cx) +
                                     S(kButtonPadX) * 2);
    layout_.settings_cancel = { layout_.settings_update.left - S(8) - cw, btn_top,
                                layout_.settings_update.left - S(8), btn_top + S(kButtonH) };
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
        const MenuStyle st = menu_style(m.kind);
        int w = S(st.width);
        if (m.kind == MenuKind::Context || m.kind == MenuKind::OpenWithSub ||
            m.kind == MenuKind::SendToSub) {
            // Fit text + shortcut/chevron with the context insets; keep the 238 logical floor.
            for (const auto& it : m.items) {
                if (it.kind != MenuItem::Kind::Item)
                    continue;
                const int tw = static_cast<int>(text_measure(fonts_.menu, it.label).cx);
                const int right = S(it.submenu != MenuKind::None ? st.chevron_right + 10 : 12);
                int extra = 0;
                if (!it.shortcut.empty())
                    extra = static_cast<int>(text_measure(fonts_.menu, it.shortcut).cx) + S(24);
                w = std::max(w, S(st.text_x) + tw + extra + right + S(2));
            }
        }
        w = std::min(w, avail_w);
        int y = S(st.pad_top);
        std::vector<int> rel_top;
        std::vector<int> rel_bottom;
        for (const auto& it : m.items) {
            const int ih = it.kind == MenuItem::Kind::Separator ? S(st.sep_h) : S(st.row_h);
            rel_top.push_back(y);
            rel_bottom.push_back(y + ih);
            y += ih;
        }
        const int content_h = y + S(st.pad_bottom);
        const bool scrollable = content_h > avail_h;
        const int h = scrollable ? avail_h : content_h;
        m.content_h = content_h;
        m.scrollable = scrollable;
        if (scrollable)
            m.scroll = std::clamp(m.scroll, 0, std::max(0, content_h - h));
        else
            m.scroll = 0;

        int left = 0;
        int top = 0;
        if (mi == 0) {
            if (m.from_context) {
                // Win11: open at the cursor; flip left/up when near the right/bottom edge, and
                // only clamp when the flipped side cannot fit either.
                left = m.anchor.x;
                if (left + w > bounds.right) {
                    const int flipped = m.anchor.x - w;
                    left = flipped >= bounds.left ? flipped : static_cast<int>(bounds.right) - w;
                }
                left = std::clamp(left, static_cast<int>(bounds.left),
                                  std::max(static_cast<int>(bounds.left), static_cast<int>(bounds.right) - w));
                top = m.anchor.y;
                if (top + h > bounds.bottom) {
                    const int flipped = m.anchor.y - h;
                    top = flipped >= bounds.top ? flipped : static_cast<int>(bounds.bottom) - h;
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
            const int overlap = S(2);  // touch/slightly overlap the parent panel edge like Win11
            if (pitem) {
                // Open to the right, top aligned with the hovered item; flip left when there is
                // no room on the right, then clamp vertically into the usable area.
                left = static_cast<int>(parent.rect.right) - overlap;
                if (left + w > bounds.right) {
                    const int flipped = static_cast<int>(parent.rect.left) - w + overlap;
                    left = flipped >= bounds.left ? flipped : static_cast<int>(bounds.right) - w;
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
        m.rect = { left, top, left + w, top + h };
        for (size_t i = 0; i < m.items.size(); ++i) {
            auto& it = m.items[i];
            it.rect = { left, top + rel_top[i] - m.scroll, left + w, top + rel_bottom[i] - m.scroll };
        }
    }
}

}  // namespace ui
