#include "explorer_app.h"
#include "core/explorer_context.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <iterator>
#include <unordered_set>

#include "app_version.h"
#include "core/caret_blink.h"
#include "core/diag_log.h"
#include "core/menu_timing.h"
#include "core/update.h"
#include "metrics.h"

namespace ui {

using namespace metrics;

namespace {

// Single-line clipboard cleanup shared by paste and edit-menu enablement (newlines/tabs
// become spaces, control characters dropped, outer whitespace trimmed).
std::wstring clean_single_line_text(const std::wstring& clip)
{
    std::wstring clean;
    clean.reserve(clip.size());
    for (wchar_t ch : clip) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\t')
            ch = L' ';
        if (ch < 32 || ch == 127)
            continue;
        clean.push_back(ch);
    }
    return core::trim(clean);
}

std::wstring file_extension_with_dot(const std::wstring& name)
{
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0 || dot + 1 >= name.size())
        return {};
    return name.substr(dot);
}

bool ends_with_ci(const std::wstring& text, const std::wstring& suffix)
{
    if (suffix.empty() || text.size() < suffix.size())
        return false;
    return core::iequals(text.substr(text.size() - suffix.size()), suffix);
}

std::wstring reveal_comparison_path(const std::wstring& path)
{
    std::wstring normalized = core::normalize_path_lexical(path);
    if (normalized.size() >= 8 && core::iequals(normalized.substr(0, 8), L"\\\\?\\UNC\\"))
        normalized = L"\\\\" + normalized.substr(8);
    else if (normalized.size() >= 4 && core::iequals(normalized.substr(0, 4), L"\\\\?\\"))
        normalized.erase(0, 4);
    return normalized;
}

bool same_reveal_path(const std::wstring& a, const std::wstring& b)
{
    return core::iequals(reveal_comparison_path(a), reveal_comparison_path(b));
}

}  // namespace

ExplorerApp::ExplorerApp(core::Platform& platform, core::IconProvider* icons)
    : platform_(platform), icons_(icons)
{
}

TabState* ExplorerApp::active_tab()
{
    return tabs_.empty() ? nullptr : &tabs_[static_cast<size_t>(active_)];
}

const TabState* ExplorerApp::active_tab() const
{
    return tabs_.empty() ? nullptr : &tabs_[static_cast<size_t>(active_)];
}

bool ExplorerApp::selection_inactive() const
{
    return !menus_.empty() || path_edit_active_ || search_focus_;
}

bool ExplorerApp::set_title_tint(const TitleTint& tint)
{
    Theme next = make_theme(theme_.dark, system_accent_color(), tint);
    if (next.title_left == theme_.title_left && next.title_mid == theme_.title_mid &&
        next.title_right == theme_.title_right && next.title_edge == theme_.title_edge)
        return false;
    theme_ = next;
    invalidate();
    return true;
}

bool ExplorerApp::terminal_output_recent() const
{
    if (terminal_last_output_ms_ == 0)
        return false;
    const uint64_t now = GetTickCount64();
    return now >= terminal_last_output_ms_ && now - terminal_last_output_ms_ < 3000;
}

bool ExplorerApp::background_busy() const
{
    // Transient UI/animation/dialog/modal-menu state: never compact under an active interaction.
    if (!menus_.empty() || shell_menu_active_ || menu_animating())
        return true;
    if (settings_active_ || folder_options_active_ || columns_dialog_active_ ||
        picker_help_active_ || picker_overwrite_active_)
        return true;
    if (usage_scanning_)
        return true;
    if (update_state_ == UpdateUiState::Checking || update_state_ == UpdateUiState::Downloading ||
        update_state_ == UpdateUiState::Installing)
        return true;
    if (mouse_captured())
        return true;
    // Pending async worker work (preview/folder-size/thumbnail/shell icons/enum/search).
    if (preview_pending_count() != 0 || preview_refresh_pending() || preview_settle_pending())
        return true;
    if (folder_size_pending() != 0 || thumb_pending_count() != 0)
        return true;
    if (icons_ && icons_->has_pending_icons())
        return true;
    if (terminal_output_recent())
        return true;
    for (const TabState& t : tabs_) {
        // search_active is a mode flag that stays set after results finish; only loading is
        // pending async work (a completed search must not suppress idle trimming forever).
        if (t.loading || t.search_loading)
            return true;
    }
    return false;
}

void ExplorerApp::initialize(bool fresh_window, const core::Settings* preloaded)
{
    core::Settings s = preloaded ? *preloaded : platform_.load_settings();
    core::settings_clamp(s);
    window_x_ = s.window_x;
    window_y_ = s.window_y;
    window_w_ = s.window_w;
    window_h_ = s.window_h;
    window_maximized_ = s.maximized;
    theme_mode_ = s.theme_mode;
    // Quick palette: never decodes the wallpaper synchronously before the first frame. The
    // host refreshes the wallpaper tint asynchronously after the window is shown.
    theme_ = load_theme_quick(theme_mode_);
    terminal_last_output_ms_ = 0;
    nav_font_size_ = std::clamp(s.nav_font_size, 12, 14);
    main_font_size_ = std::clamp(s.main_font_size, 12, 15);
    menu_font_size_ = std::clamp(s.menu_font_size, 13, 15);
    chrome_font_size_ = std::clamp(s.chrome_font_size, 12, 15);
    // Always start collapsed: the disk-usage worker must only start when the user explicitly
    // expands the drawer in the current session (height persists, open state does not auto-run).
    usage_open_ = false;
    usage_height_ = std::clamp(s.thispc_usage_height, 140, 520);
    fonts_ = make_fonts(dpi_);
    apply_font_sizes();
    show_hidden_ = s.show_hidden;
    show_extensions_ = s.show_extensions;
    hide_os_files_ = s.hide_os_files;
    always_show_icons_ = s.always_show_icons;
    single_click_ = s.single_click;
    open_new_window_ = s.open_new_window;
    full_path_title_ = s.full_path_title;
    folder_options_active_ = false;
    folder_options_tab_ = 0;
    folder_options_focus_ = -1;
    folder_options_focus_visible_ = false;
    show_nav_pane_ = s.show_nav_pane;
    compact_view_ = s.compact_view;
    item_check_boxes_ = s.item_check_boxes;
    context_menu_modern_ = s.context_menu_modern;
    show_in_explorer_entry_ = s.show_in_explorer_entry;
    preview_pane_ = s.preview_pane;
    details_pane_ = s.details_pane && !preview_pane_;
    show_in_taskbar_ = s.show_in_taskbar;
    restore_tabs_on_startup_ = s.restore_tabs_on_startup;
    desktop_shortcut_ = platform_.app_shortcut_present(true);
    start_menu_shortcut_ = platform_.app_shortcut_present(false);
    nav_width_ = std::clamp(s.nav_pane_width, kNavMinW, kNavMaxW);
    pane_width_ = std::clamp(s.pane_width, 220, 640);
    preview_width_ = std::clamp(s.preview_pane_width, 220, 640);
    preview_focus_ = false;
    pane_resize_active_ = false;
    disable_preview_state();
    columns_ = s.columns;
    columns_dialog_active_ = false;
    columns_pending_.clear();
    column_resize_active_ = false;
    header_press_active_ = false;
    header_drag_active_ = false;
    detail_h_scroll_ = 0;
    hscroll_drag_active_ = false;
    release_shell_context();
    // Embedded terminal pane: never restored on startup; per-mode backend objects exist but no
    // process starts until the user opens a terminal.
    stop_all_terminal_sessions();
    terminal_pane_ = false;
    terminal_focus_ = false;
    terminal_mode_ = TerminalMode::PowerShell;
    for (int i = 0; i < 4; ++i) {
        terminal_sessions_[i].vt.reset(80, 24);
        terminal_sessions_[i].started = false;
        terminal_sessions_[i].exited = false;
        terminal_sessions_[i].error.clear();
    }
    ensure_terminal_backends();

    pinned_.clear();
    removed_defaults_.clear();
    nav_scroll_ = 0;
    if (s.quick_model) {
        pinned_ = s.pinned;
        removed_defaults_ = s.quick_removed_defaults;
    } else if (!s.pinned.empty()) {
        pinned_ = s.pinned;
    } else {
        for (int i = 0; i < static_cast<int>(core::KnownFolder::Count); ++i)
            pinned_.push_back(platform_.known_folder(static_cast<core::KnownFolder>(i)));
    }
    const bool quick_changed_on_load = sanitize_quick_model();

    tabs_.clear();
    auto apply_defaults = [&](TabState& t) {
        t.view = static_cast<core::ViewMode>(std::clamp(s.view_mode, 0, static_cast<int>(core::ViewMode::Count) - 1));
        t.sort = static_cast<core::SortField>(std::clamp(s.sort_field, 0, static_cast<int>(core::SortField::Count) - 1));
        t.dir = s.sort_dir == 1 ? core::SortDirection::Descending : core::SortDirection::Ascending;
        t.group = static_cast<core::GroupField>(std::clamp(s.group_field, 0, static_cast<int>(core::GroupField::Count) - 1));
    };
    if (fresh_window || !restore_tabs_on_startup_ || s.tabs.empty()) {
        // Explicit new window / picker / disabled session restore starts at This PC; a normal
        // fresh launch restores the persisted tabs + active tab when the setting is ON.
        TabState t;
        apply_defaults(t);
        t.path = core::kThisPcPath;
        tabs_.push_back(std::move(t));
    } else {
        for (const auto& path : s.tabs) {
            if (tabs_.size() >= 24)
                break;
            TabState t;
            apply_defaults(t);
            std::wstring p = core::is_this_pc(path) ? std::wstring(core::kThisPcPath)
                                                    : core::canonical_nav_path(core::normalize_path_lexical(path));
            if (!core::is_this_pc(p) && !core::is_recycle_bin_path(p) && !platform_.dir_exists(p))
                p = core::kThisPcPath;
            t.path = p;
            tabs_.push_back(std::move(t));
        }
        if (tabs_.empty()) {
            TabState t;
            apply_defaults(t);
            tabs_.push_back(std::move(t));
        }
    }
    active_ = (fresh_window || !restore_tabs_on_startup_)
                  ? 0
                  : std::clamp(s.active_tab, 0, static_cast<int>(tabs_.size()) - 1);
    drives_.clear();
    pending_select_.clear();
    pending_new_rename_path_.clear();
    closed_tabs_.clear();
    menus_.clear();
    hover_ = Hit{};
    rename_path_.clear();
    rename_item_ = -1;
    rename_active_ = false;
    relayout();
    load_tab(active_);
    if (quick_changed_on_load)
        platform_.save_settings(current_settings());
    if (!core::is_this_pc(tab().path)) {
        platform_.request_drives([this](std::vector<core::DriveInfo> d) {
            drives_ = std::move(d);
            relayout();
            invalidate();
        });
    }
}

void ExplorerApp::set_dpi(int dpi)
{
    if (dpi <= 0)
        dpi = 96;
    if (dpi == dpi_)
        return;
    dpi_ = dpi;
    fonts_ = make_fonts(dpi_);
    apply_font_sizes();
    cancel_pending_thumbs();
    clear_thumb_cache();
    thumb_pending_.clear();
    thumb_tokens_.clear();
    icon_requested_.clear();
    relayout();
    invalidate();
}

void ExplorerApp::set_size(int width, int height)
{
    client_w_ = std::max(320, width);
    client_h_ = std::max(240, height);
    relayout();
    invalidate();
}

void ExplorerApp::system_theme_changed()
{
    // Re-derive immediately with the cached/fallback tint; the host re-samples the wallpaper
    // off-thread afterwards so a theme change never blocks the UI thread on WIC/disk.
    theme_ = load_theme_quick(theme_mode_);
    invalidate();
}

uint64_t ExplorerApp::menu_clock_now() const
{
    return animation_clock_ ? animation_clock_() : static_cast<uint64_t>(GetTickCount64());
}

uint64_t ExplorerApp::menu_hover_delay_ms() const
{
    return core::kSubmenuHoverDelayMs;
}

int ExplorerApp::menu_close_target_at(int x, int y) const
{
    if (menus_.size() <= 1)
        return -1;
    bool inside_any = false;
    for (const auto& m : menus_) {
        if (x >= m.rect.left && x < m.rect.right && y >= m.rect.top && y < m.rect.bottom) {
            inside_any = true;
            break;
        }
    }
    // Leaving every popup panel never closes anything (native menu behavior: click/Esc does).
    if (!inside_any)
        return -1;
    const Hit h = hit_test(x, y);
    bool kept[32]{};
    const size_t count = std::min<size_t>(menus_.size(), 32);
    kept[0] = true;
    for (size_t k = 1; k < count; ++k) {
        const Menu& child = menus_[k];
        const bool inside_child =
            x >= child.rect.left && x < child.rect.right && y >= child.rect.top && y < child.rect.bottom;
        bool on_origin_row = false;
        const int parent_level = static_cast<int>(k) - 1;
        if (parent_level == 0 && h.kind == Hit::Kind::MenuItem)
            on_origin_row = h.index == child.parent_row;
        else if (parent_level > 0 && h.kind == Hit::Kind::SubMenuItem && h.level == parent_level)
            on_origin_row = h.index == child.parent_row;
        kept[k] = inside_child || on_origin_row;
    }
    return core::submenu_close_parent_level(static_cast<int>(count), kept);
}

double ExplorerApp::menu_open_progress(const Menu& menu) const
{
    if (!menu.animating || menu.anim_duration_ms <= 0)
        return 1.0;
    const uint64_t now = menu_clock_now();
    const uint64_t elapsed = now > menu.anim_start_ms ? now - menu.anim_start_ms : 0;
    if (elapsed >= static_cast<uint64_t>(menu.anim_duration_ms))
        return 1.0;
    const double t = static_cast<double>(elapsed) / static_cast<double>(menu.anim_duration_ms);
    const double inv = 1.0 - t;
    return 1.0 - inv * inv;  // gentle ease-out (crisp, no rubbery cubic snap)
}

bool ExplorerApp::menu_animating() const
{
    if (pending_submenu_kind_ != MenuKind::None || pending_close_level_ >= 0)
        return true;
    if (marquee_autoscroll_ready())
        return true;
    for (const auto& m : menus_)
        if (menu_open_progress(m) < 1.0)
            return true;
    if (animations_enabled_ && (tab_open_index_ >= 0 || tab_close_anim_) &&
        menu_clock_now() < tab_anim_start_ms_ + static_cast<uint64_t>(core::kUiAnimMs))
        return true;
    return false;
}

void ExplorerApp::animation_tick()
{
    bool opened_pending = false;
    const uint64_t now = menu_clock_now();
    if (marquee_active_)
        marquee_autoscroll_step();
    if (pending_submenu_kind_ != MenuKind::None) {
        if (now >= pending_submenu_since_ &&
            now - pending_submenu_since_ >= pending_submenu_delay_ms_) {
            const MenuKind kind = pending_submenu_kind_;
            const int row = pending_submenu_row_;
            const int level = pending_submenu_level_;
            pending_submenu_kind_ = MenuKind::None;
            if (level >= 0 && static_cast<size_t>(level) < menus_.size()) {
                open_submenu(kind, false, row, level);
                opened_pending = true;
            }
        }
    }
    if (pending_close_level_ >= 0 && now >= pending_close_since_ &&
        now - pending_close_since_ >= core::kSubmenuCloseGraceMs) {
        const int level = pending_close_level_;
        pending_close_level_ = -1;
        if (level >= 0 && menus_.size() > static_cast<size_t>(level) + 1 &&
            menu_close_target_at(mouse_.x, mouse_.y) == level) {
            while (menus_.size() > static_cast<size_t>(level) + 1)
                menus_.pop_back();
            position_menus();
            relayout();
            invalidate();
        }
    }
    // While only waiting for the hover dwell no visual frame changes. Animations repaint only
    // the menu panels (not the whole window), and the tick that crosses the duration emits one
    // final settled frame before the host stops the timer (never leaves a half-faded popup).
    bool animating_visual = false;
    bool settled_now = false;
    for (auto& m : menus_) {
        if (m.animating && m.anim_duration_ms > 0 &&
            now >= m.anim_start_ms + static_cast<uint64_t>(m.anim_duration_ms)) {
            m.animating = false;
            settled_now = true;
        }
        if (menu_open_progress(m) < 1.0)
            animating_visual = true;
    }
    if (opened_pending || animating_visual || settled_now)
        invalidate_menus_area();
    const bool tab_anim_done = animations_enabled_ &&
                               (tab_open_index_ >= 0 || tab_close_anim_) &&
                               now >= tab_anim_start_ms_ + static_cast<uint64_t>(core::kUiAnimMs);
    if (tab_anim_done || (animations_enabled_ && (tab_open_index_ >= 0 || tab_close_anim_) &&
                          now < tab_anim_start_ms_ + static_cast<uint64_t>(core::kUiAnimMs))) {
        if (tab_anim_done) {
            tab_open_index_ = -1;
            tab_close_anim_ = false;
        }
        const RECT strip{ 0, 0, client_w_, S(kTabStripH + 12) };
        if (on_invalidate_rect_)
            on_invalidate_rect_(strip);
        else
            invalidate();
    }
}

void ExplorerApp::finish_menu_animations()
{
    for (auto& m : menus_)
        m.animating = false;
    tab_open_index_ = -1;
    tab_close_anim_ = false;
}

void ExplorerApp::clear_notice()
{
    if (notice_.empty() && !notice_error_)
        return;
    notice_.clear();
    notice_error_ = false;
    invalidate();
}

void ExplorerApp::set_window_state(int x, int y, int w, int h, bool maximized)
{
    window_x_ = x;
    window_y_ = y;
    window_w_ = w;
    window_h_ = h;
    window_maximized_ = maximized;
}

core::Settings ExplorerApp::current_settings() const
{
    core::Settings s;
    s.window_x = window_x_;
    s.window_y = window_y_;
    s.window_w = window_w_;
    s.window_h = window_h_;
    s.maximized = window_maximized_;
    s.show_hidden = show_hidden_;
    s.show_extensions = show_extensions_;
    s.hide_os_files = hide_os_files_;
    s.always_show_icons = always_show_icons_;
    s.single_click = single_click_;
    s.open_new_window = open_new_window_;
    s.full_path_title = full_path_title_;
    s.show_nav_pane = show_nav_pane_;
    s.compact_view = compact_view_;
    s.item_check_boxes = item_check_boxes_;
    s.context_menu_modern = context_menu_modern_;
    s.show_in_explorer_entry = show_in_explorer_entry_;
    s.details_pane = details_pane_;
    s.preview_pane = preview_pane_;
    s.show_in_taskbar = show_in_taskbar_;
    s.restore_tabs_on_startup = restore_tabs_on_startup_;
    s.nav_font_size = nav_font_size_;
    s.main_font_size = main_font_size_;
    s.menu_font_size = menu_font_size_;
    s.chrome_font_size = chrome_font_size_;
    s.thispc_usage_open = usage_open_;
    s.thispc_usage_height = usage_height_;
    s.nav_pane_width = nav_width_;
    s.pane_width = pane_width_;
    s.preview_pane_width = preview_width_;
    s.theme_mode = theme_mode_;
    s.pinned = pinned_;
    s.quick_removed_defaults = removed_defaults_;
    s.quick_model = true;
    s.active_tab = active_;
    s.columns = columns_;
    if (!tabs_.empty()) {
        const TabState& t = tab();
        s.view_mode = static_cast<int>(t.view);
        s.sort_field = static_cast<int>(t.sort);
        s.sort_dir = t.dir == core::SortDirection::Descending ? 1 : 0;
        s.group_field = static_cast<int>(t.group);
        for (const auto& tab_item : tabs_)
            s.tabs.push_back(tab_item.path);
    }
    core::settings_clamp(s);
    return s;
}

void ExplorerApp::shutdown()
{
    DIAG_INFO("lifecycle", "app_shutdown", L"tabs=%zu active=%d thumbs_cached=%zu pending_thumbs=%zu",
              tabs_.size(), active_, thumb_cache_.size(), thumb_pending_.size());
    // Closing the app kills every embedded terminal process tree (never leave any orphaned).
    stop_all_terminal_sessions();
    terminal_pane_ = false;
    terminal_focus_ = false;
    release_shell_context();
    for (auto& t : tabs_) {
        if (t.enum_token) {
            platform_.cancel_enum(t.enum_token);
            t.enum_token.reset();
        }
        if (t.search_token) {
            platform_.cancel_search(t.search_token);
            t.search_token.reset();
        }
        std::vector<core::FileEntry>().swap(t.search_results);
        t.search_preserve.clear();
    }
    cancel_pending_thumbs();
    cancel_pending_folder_sizes(true);
    clear_thumb_cache();
    disable_preview_state();
    platform_.invalidate_search_cache(std::wstring());
    if (picker_mode_ == 0)
        platform_.save_settings(current_settings());
    // Do not leave a live-looking LightLink snapshot behind (DEV never wrote one).
    if (picker_mode_ == 0 && !platform_.is_dev() && lightlink_ever_published_)
        platform_.lightlink_clear_state();
    lightlink_ever_published_ = false;
    lightlink_last_state_.clear();
}

void ExplorerApp::content_metadata(const core::FileEntry& entry, std::wstring& left,
                                   std::wstring& right) const
{
    left.clear();
    right.clear();
    if (entry.is_drive) {
        left = std::wstring(L"Free space: ") + core::format_size(entry.drive_free) + L" of " +
               core::format_size(entry.size);
        right = entry.type_name;
        return;
    }
    if (entry.is_dir) {
        const std::wstring when = entry.mtime ? core::format_filetime(entry.mtime) : std::wstring();
        left = std::wstring(L"Date modified: ") + (when.empty() ? L"\u2014" : when);
        return;
    }
    left = std::wstring(L"Type: ") +
           (entry.type_name.empty() ? std::wstring(L"File") : entry.type_name);
    if (entry.is_image) {
        int iw = entry.image_w;
        int ih = entry.image_h;
        if ((iw <= 0 || ih <= 0) && !entry.path.empty()) {
            const std::wstring key = core::thumb_cache_key(entry.path, entry.mtime, S(kContentIcon));
            auto it = thumb_cache_.find(key);
            if (it != thumb_cache_.end() && it->second.value.ok) {
                iw = it->second.value.image_w;
                ih = it->second.value.image_h;
            }
        }
        if (iw > 0 && ih > 0) {
            left += L"   Dimensions: " + std::to_wstring(iw) + L" x " + std::to_wstring(ih);
        }
    }
    right = L"Size: " + core::format_size(entry.size);
}

std::wstring ExplorerApp::folder_title() const
{
    if (tabs_.empty())
        return L"This PC";
    const TabState& t = tab();
    if (core::is_this_pc(t.path))
        return L"This PC";
    if (core::is_recycle_bin_path(t.path))
        return L"Recycle Bin";
    if (core::is_drive_root(t.path))
        return drive_display_for(t.path);
    const std::wstring n = core::file_name(t.path);
    return n.empty() ? t.path : n;
}

bool ExplorerApp::in_recycle_bin() const
{
    return !tabs_.empty() && core::is_recycle_bin_path(tab().path);
}

void ExplorerApp::reset_pointer_state()
{
    hover_ = Hit{};
    pressed_ = Hit{};
    mouse_ = { -1, -1 };
    hover_select_armed_ = false;
    marquee_active_ = false;
    marquee_right_ = false;
    marquee_base_.clear();
    marquee_additive_ = false;
    marquee_xor_ = false;
    header_press_active_ = false;
    header_drag_active_ = false;
    header_drop_index_ = -1;
    nav_resize_active_ = false;
    pane_resize_active_ = false;
    column_resize_active_ = false;
    hscroll_drag_active_ = false;
    scroll_drag_active_ = false;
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
    nav_drag_pending_ = false;
    nav_drag_active_ = false;
    nav_drag_path_.clear();
    nav_drop_index_ = -1;
    nav_drop_y_ = -1;
    columns_dialog_pressed_ = Hit{};
    if (!tabs_.empty()) {
        for (auto& t : tabs_)
            t.hover_item = -1;
    }
}

void ExplorerApp::cancel_item_drag()
{
    if (!item_drag_pending_ && !item_drag_active_)
        return;
    // Restore the pre-gesture selection captured when the drag was armed.
    if (!tabs_.empty() && !item_drag_base_selection_.empty()) {
        TabState& t = tab();
        t.selected = item_drag_base_selection_;
        t.selected.resize(t.arrangement.items.size(), 0);
        t.anchor = item_drag_base_anchor_;
        update_preview_text();
    }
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
    relayout();
    invalidate();
}

void ExplorerApp::window_deactivated()
{
    // Menus/popups must never stay painted over an inactive window (Alt+Tab, click-away),
    // including picker mode where the filter/organize dropdowns are also in-window popups.
    close_menus();
    cancel_item_drag();
    cancel_nav_drag();
    reset_pointer_state();
    invalidate();
}

bool ExplorerApp::nchittest_client_only() const
{
    return !menus_.empty() || columns_dialog_active_ || settings_active_ || folder_options_active_ ||
           (picker_mode_ != 0 && (picker_overwrite_active_ || picker_help_active_));
}

void ExplorerApp::clear_hover_state()
{
    hover_ = Hit{};
    hover_select_armed_ = false;
    for (auto& t : tabs_)
        t.hover_item = -1;
}

void ExplorerApp::refresh_hover_after_scroll()
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    hover_select_armed_ = false;
    if (mouse_.x < 0 || mouse_.y < 0)
        return;
    const Hit h = hit_test(mouse_.x, mouse_.y);
    const int new_hover = h.kind == Hit::Kind::Item ? h.index : -1;
    const bool changed = t.hover_item != new_hover || hover_.kind != h.kind ||
                         hover_.index != h.index || hover_.level != h.level;
    t.hover_item = new_hover;
    hover_ = h;
    if (changed)
        invalidate();
}

bool ExplorerApp::wants_hand_cursor_for(Hit::Kind hit_kind) const
{
    if (!single_click_ || tabs_.empty() || picker_mode_ != 0)
        return false;
    if (menus_.size() || settings_active_ || columns_dialog_active_ || folder_options_active_ ||
        rename_active_ || path_edit_active_ || search_focus_)
        return false;
    if (mouse_.x < 0 || mouse_.y < 0)
        return false;
    return hit_kind == Hit::Kind::Item;
}

bool ExplorerApp::wants_hand_cursor() const
{
    if (!single_click_ || tabs_.empty() || picker_mode_ != 0)
        return false;
    if (menus_.size() || settings_active_ || columns_dialog_active_ || folder_options_active_ ||
        rename_active_ || path_edit_active_ || search_focus_)
        return false;
    if (mouse_.x < 0 || mouse_.y < 0)
        return false;
    return wants_hand_cursor_for(hit_test(mouse_.x, mouse_.y).kind);
}

bool ExplorerApp::wants_ibeam_cursor_for(POINT pt, Hit::Kind hit_kind) const
{
    if (tabs_.empty() || menus_.size() || settings_active_ || columns_dialog_active_ ||
        folder_options_active_ || pt.x < 0 || pt.y < 0)
        return false;
    if (picker_mode_ != 0 && (picker_overwrite_active_ || picker_help_active_))
        return false;
    auto inside = [&](const RECT& r) {
        return pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom;
    };
    if (rename_active_)
        return inside(rename_edit_rect());
    if (path_edit_active_)
        return inside(layout_.address);
    if (picker_mode_ != 0 && picker_field_focus_)
        return inside(layout_.picker_field);
    return hit_kind == Hit::Kind::Address || hit_kind == Hit::Kind::Search ||
           hit_kind == Hit::Kind::PickerField;
}

bool ExplorerApp::wants_ibeam_cursor() const
{
    if (tabs_.empty() || menus_.size() || settings_active_ || columns_dialog_active_ ||
        folder_options_active_ || mouse_.x < 0 || mouse_.y < 0)
        return false;
    return wants_ibeam_cursor_for(mouse_, hit_test(mouse_.x, mouse_.y).kind);
}

void ExplorerApp::invalidate()
{
    if (on_invalidate_)
        on_invalidate_();
}

void ExplorerApp::invalidate_rect(const RECT& rect)
{
    if (rect.right <= rect.left || rect.bottom <= rect.top)
        return;
    if (on_invalidate_rect_) {
        on_invalidate_rect_(rect);
        return;
    }
    invalidate();
}

bool ExplorerApp::hit_bounds(const Hit& h, RECT& out) const
{
    out = RECT{ 0, 0, 0, 0 };
    switch (h.kind) {
    case Hit::Kind::None:
        return true;
    case Hit::Kind::Tab:
        if (h.index >= 0 && static_cast<size_t>(h.index) < layout_.tab_rects.size())
            out = layout_.tab_rects[static_cast<size_t>(h.index)];
        return true;
    case Hit::Kind::TabClose:
        if (h.index >= 0 && static_cast<size_t>(h.index) < layout_.tab_close_rects.size())
            out = layout_.tab_close_rects[static_cast<size_t>(h.index)];
        return true;
    case Hit::Kind::NewTab: out = layout_.new_tab; return true;
    case Hit::Kind::Back: out = layout_.back; return true;
    case Hit::Kind::Forward: out = layout_.forward; return true;
    case Hit::Kind::Up: out = layout_.up; return true;
    case Hit::Kind::Refresh: out = layout_.refresh; return true;
    case Hit::Kind::Address: out = layout_.address; return true;
    case Hit::Kind::Search: out = layout_.search; return true;
    case Hit::Kind::SearchClear: out = layout_.search_clear; return true;
    case Hit::Kind::SearchGo: out = layout_.search_go; return true;
    case Hit::Kind::Crumb:
        if (h.index >= 0 && static_cast<size_t>(h.index) < layout_.crumbs.size())
            out = layout_.crumbs[static_cast<size_t>(h.index)].rect;
        return true;
    case Hit::Kind::CaptionMin: out = layout_.caption_min; return true;
    case Hit::Kind::CaptionMax: out = layout_.caption_max; return true;
    case Hit::Kind::CaptionClose: out = layout_.caption_close; return true;
    case Hit::Kind::CmdNew: out = layout_.btn_new; return true;
    case Hit::Kind::CmdCut: out = layout_.btn_cut; return true;
    case Hit::Kind::CmdCopy: out = layout_.btn_copy; return true;
    case Hit::Kind::CmdPaste: out = layout_.btn_paste; return true;
    case Hit::Kind::CmdRename: out = layout_.btn_rename; return true;
    case Hit::Kind::CmdShare: out = layout_.btn_share; return true;
    case Hit::Kind::CmdDelete: out = layout_.btn_delete; return true;
    case Hit::Kind::CmdEmptyBin: out = layout_.btn_empty_bin; return true;
    case Hit::Kind::CmdRestoreAll: out = layout_.btn_restore_all; return true;
    case Hit::Kind::CmdSetBg: out = layout_.btn_set_bg; return true;
    case Hit::Kind::CmdRotateLeft: out = layout_.btn_rotate_left; return true;
    case Hit::Kind::CmdRotateRight: out = layout_.btn_rotate_right; return true;
    case Hit::Kind::CmdExtractAll: out = layout_.btn_extract_all; return true;
    case Hit::Kind::CmdSort: out = layout_.btn_sort; return true;
    case Hit::Kind::CmdView: out = layout_.btn_view; return true;
    case Hit::Kind::CmdMore: out = layout_.btn_more; return true;
    case Hit::Kind::CmdPreview: out = layout_.btn_preview; return true;
    case Hit::Kind::CmdTerminal: out = layout_.btn_terminal; return true;
    case Hit::Kind::TerminalClose: out = layout_.terminal_close; return true;
    case Hit::Kind::NavRow:
        if (h.index >= 0 && static_cast<size_t>(h.index) < layout_.nav_rows.size())
            out = layout_.nav_rows[static_cast<size_t>(h.index)].rect;
        return true;
    case Hit::Kind::NavChevron:
        if (h.index >= 0 && static_cast<size_t>(h.index) < layout_.nav_rows.size())
            out = layout_.nav_rows[static_cast<size_t>(h.index)].chevron;
        return true;
    case Hit::Kind::StatusDetails: out = layout_.status_details_toggle; return true;
    case Hit::Kind::StatusLarge: out = layout_.status_large_toggle; return true;
    case Hit::Kind::PreviewPrev: out = layout_.preview_prev; return true;
    case Hit::Kind::PreviewNext: out = layout_.preview_next; return true;
    case Hit::Kind::VScrollbar: out = layout_.scrollbar_track; return true;
    case Hit::Kind::DetailHScroll: out = layout_.detail_hscroll_track; return true;
    case Hit::Kind::DetailHeader:
    case Hit::Kind::DetailDivider: out = layout_.details_header; return true;
    case Hit::Kind::PickerSelect: out = layout_.picker_select; return true;
    case Hit::Kind::PickerCancel: out = layout_.picker_cancel; return true;
    case Hit::Kind::PickerOrganize: out = layout_.picker_organize; return true;
    case Hit::Kind::PickerNewFolder: out = layout_.picker_new_folder; return true;
    case Hit::Kind::PickerView: out = layout_.picker_view; return true;
    case Hit::Kind::PickerHelp: out = layout_.picker_help; return true;
    case Hit::Kind::PickerField: out = layout_.picker_field; return true;
    case Hit::Kind::PickerFilter: out = layout_.picker_filter; return true;
    case Hit::Kind::Item: {
        const Visual* v = visual_for(h.index);
        if (!v || tabs_.empty())
            return false;
        const RECT vp = layout_.content_viewport;
        const int scroll = tab().scroll_y;
        out = RECT{ static_cast<int>(vp.left + v->rect.left),
                    static_cast<int>(vp.top + v->rect.top) - scroll,
                    static_cast<int>(vp.left + v->rect.right),
                    static_cast<int>(vp.top + v->rect.bottom) - scroll };
        return true;
    }
    default:
        return false;
    }
}

void ExplorerApp::invalidate_hit_change(const Hit& old_hit, const Hit& new_hit)
{
    if (!menus_.empty() || old_hit.kind == Hit::Kind::MenuItem ||
        old_hit.kind == Hit::Kind::SubMenuItem || new_hit.kind == Hit::Kind::MenuItem ||
        new_hit.kind == Hit::Kind::SubMenuItem) {
        invalidate_menus_area();
        return;
    }
    RECT a{}, b{};
    if (!hit_bounds(old_hit, a) || !hit_bounds(new_hit, b)) {
        invalidate();
        return;
    }
    invalidate_rect(a);
    invalidate_rect(b);
}

RECT ExplorerApp::caret_rect() const
{
    if (tabs_.empty())
        return RECT{ 0, 0, 0, 0 };
    if (rename_active_)
        return rename_edit_rect();
    if (path_edit_active_)
        return layout_.address;
    if (picker_mode_ != 0 && picker_field_focus_)
        return layout_.picker_field;
    if (search_focus_)
        return layout_.search;
    return RECT{ 0, 0, 0, 0 };
}

void ExplorerApp::invalidate_caret()
{
    // The embedded terminal cursor uses the same caret timer/blink phase as the edit fields.
    if (terminal_cursor_blinking()) {
        const RECT r = terminal_cursor_rect();
        if (r.right > r.left && r.bottom > r.top) {
            invalidate_rect(r);
            return;
        }
    }
    invalidate_rect(caret_rect());
}

void ExplorerApp::invalidate_menus_area()
{
    if (menus_.empty()) {
        invalidate();
        return;
    }
    bool any = false;
    RECT u{ 0, 0, 0, 0 };
    for (const Menu& m : menus_) {
        if (m.rect.right <= m.rect.left || m.rect.bottom <= m.rect.top)
            continue;
        if (!any) {
            u = m.rect;
            any = true;
        } else {
            u.left = std::min(u.left, m.rect.left);
            u.top = std::min(u.top, m.rect.top);
            u.right = std::max(u.right, m.rect.right);
            u.bottom = std::max(u.bottom, m.rect.bottom);
        }
    }
    if (!any) {
        invalidate();
        return;
    }
    const int pad = S(24);  // diffuse modern shadow + 22 px animation layer pad + slide offset
    u.left -= pad;
    u.top -= pad;
    u.right += pad;
    u.bottom += pad;
    invalidate_rect(u);
}

void ExplorerApp::invalidate_async()
{
    if (on_invalidate_async_) {
        on_invalidate_async_();
        return;
    }
    invalidate();
}

void ExplorerApp::request_icon_async(const core::FileEntry& e, int px)
{
    if (!icons_ || px <= 0)
        return;
    const std::wstring key = core::icon_path_based(e) ? core::path_icon_cache_key(e.path, e.mtime, px)
                                                      : core::ext_icon_cache_key(e.name, px);
    if (!icon_requested_.insert(key).second)
        return;
    // Keep the key until navigation/resize so failed or pending lookups are not re-requested
    // on every paint while the worker resolves it (provider cache still drives the draw).
    icons_->request_icon(e, px, [this]() { invalidate_async(); });
}

void ExplorerApp::set_notice(const std::wstring& text, bool error)
{
    if (error)
        DIAG_WARN("ui", "notice_error", L"text=\"%ls\"", text.c_str());
    notice_ = text;
    notice_error_ = error;
    invalidate();
}

void ExplorerApp::report_operation_error(const std::wstring& title, const std::wstring& detail)
{
    const std::wstring message = detail.empty() ? title : detail;
    DIAG_ERROR("ui", "operation_error", L"title=\"%ls\" detail=\"%ls\"", title.c_str(), message.c_str());
    platform_.show_error_dialog(title, message);
    // Keep the details in the status trail, but never as a red one-liner only: the native
    // Win11-style task dialog is the primary error surface.
    notice_ = title + L": " + message;
    notice_error_ = false;
    invalidate();
}

// ---- data / state ----

void ExplorerApp::load_tab(int tab_index)
{
    if (tab_index < 0 || static_cast<size_t>(tab_index) >= tabs_.size())
        return;
    TabState& t = tabs_[static_cast<size_t>(tab_index)];
    if (tab_index == active_) {
        rename_active_ = false;
        rename_item_ = -1;
        rename_path_.clear();
    }
    t.needs_reload = false;
    release_shell_context();
    reset_pointer_state();
    if (t.enum_token) {
        platform_.cancel_enum(t.enum_token);
        t.enum_token.reset();
    }
    cancel_pending_thumbs();
    cancel_pending_folder_sizes(false);  // navigation cancels in-flight folder-size scans
    cancel_tab_search(t);
    // Drop the recursive search index for the folder we are leaving so large trees are not
    // retained after navigating away; result/cache buffers release their capacity too.
    if (!t.search_folder.empty())
        platform_.invalidate_search_cache(t.search_folder);
    std::vector<core::FileEntry>().swap(t.search_results);
    std::vector<std::wstring>().swap(t.search_preserve);
    clear_typeahead();
    ++t.search_generation;
    t.search_active = false;
    t.search_loading = false;
    t.search_folder.clear();
    const uint64_t gen = next_generation_++;
    t.generation = gen;
    t.loading = true;
    t.loaded = false;
    t.entries_dirty = false;
    t.enum_error.clear();
    std::vector<core::FileEntry>().swap(t.all_entries);
    std::vector<core::FileEntry>().swap(t.entries);
    t.arrangement = {};
    t.selected.clear();
    t.anchor = -1;
    t.hover_item = -1;
    // In-place reloads (refresh, shell verb, hidden toggle, file operations) keep the current
    // view position; navigation resets scroll_y before calling load_tab.
    t.pending_scroll_y = std::max(0, t.scroll_y);
    t.scroll_y = 0;
    std::wstring().swap(t.preview_text);
    t.preview_text_path.clear();
    t.preview_index = 0;
    preview_focus_ = false;
    if (preview_pane_)
        cancel_pending_previews();
    else
        clear_preview_settle();
    t.drives.clear();
    icon_requested_.clear();

    if (core::is_this_pc(t.path)) {
        platform_.request_drives([this, tab_index, gen](std::vector<core::DriveInfo> d) {
            on_drives_done(tab_index, gen, std::move(d));
        });
    } else {
        // Let the enum worker validate the path: probing with dir_exists() here blocks the UI
        // thread on cold/network storage and stalls rapid reveal requests.
        t.enum_token = platform_.request_enum(gen, t.path, show_hidden_,
                                              [this, tab_index, gen](core::EnumResult r) {
                                                  on_enum_done(tab_index, gen, std::move(r));
                                              });
        if (!t.loading)
            t.enum_token.reset();
    }
    if (tab_index == active_) {
        relayout();
        invalidate();
    }
}

void ExplorerApp::on_enum_done(int tab_index, uint64_t generation, core::EnumResult result)
{
    if (tab_index < 0 || static_cast<size_t>(tab_index) >= tabs_.size())
        return;
    TabState& t = tabs_[static_cast<size_t>(tab_index)];
    if (t.generation != generation || result.cancelled)
        return;
    if (result.partial) {
        if (!t.loading)
            return;
        t.all_entries.insert(t.all_entries.end(), std::make_move_iterator(result.entries.begin()),
                             std::make_move_iterator(result.entries.end()));
        t.entries_dirty = true;
        // Coalesce bursts of progressive batches into one arrange + repaint (arrange happens at
        // the start of paint so a burst of queued batches costs a single O(n log n) pass).
        invalidate_async();
        return;
    }
    t.loading = false;
    t.loaded = true;
    t.entries_dirty = false;
    if (!result.error.empty()) {
        t.enum_error = result.error;
        t.all_entries.clear();
    } else {
        t.enum_error.clear();
        t.all_entries.insert(t.all_entries.end(), std::make_move_iterator(result.entries.begin()),
                             std::make_move_iterator(result.entries.end()));
    }
    const bool use_pending = tab_index == active_ && !pending_select_.empty();
    rebuild_items(tab_index, !use_pending, false);
    if (!result.error.empty())
        DIAG_WARN("async", "enum_error", L"tab=%d path=\"%ls\" error=\"%ls\"", tab_index, t.path.c_str(),
                  result.error.c_str());
    else
        DIAG_INFO("async", "enum_done", L"tab=%d path=\"%ls\" entries=%zu", tab_index, t.path.c_str(),
                  t.entries.size());
    if (tab_index == active_ && !pending_reveal_path_.empty())
        reveal_pending_path();
}

void ExplorerApp::reveal_pending_path()
{
    if (tabs_.empty() || (pending_reveal_path_.empty() && pending_reveal_paths_.empty()))
        return;
    core::diag_log(L"reveal_pending_path pending=\"%ls\" loaded=%d loading=%d items=%zu",
                   pending_reveal_path_.c_str(), tab().loaded ? 1 : 0, tab().loading ? 1 : 0,
                   tab().entries.size());
    std::vector<std::wstring> targets = pending_reveal_paths_;
    if (targets.empty() && !pending_reveal_path_.empty())
        targets.push_back(pending_reveal_path_);
    TabState& t = tab();
    std::vector<int> matched;
    for (size_t i = 0; i < t.arrangement.items.size(); ++i) {
        const int entry_index = t.arrangement.items[i].index;
        if (entry_index < 0 || static_cast<size_t>(entry_index) >= t.entries.size())
            continue;
        const std::wstring& ep = t.entries[static_cast<size_t>(entry_index)].path;
        for (const auto& target : targets) {
            if (same_reveal_path(ep, target)) {
                matched.push_back(static_cast<int>(i));
                break;
            }
        }
    }
    if (matched.empty()) {
        core::diag_log(L"reveal_pending_path NO MATCH pending=\"%ls\" path=\"%ls\"",
                       pending_reveal_path_.c_str(), tab().path.c_str());
        return;
    }
    core::diag_log(L"reveal_pending_path MATCH primary=%d path=\"%ls\"", matched.front(),
                   tab().path.c_str());
    pending_reveal_path_.clear();
    pending_reveal_paths_.clear();

    std::fill(t.selected.begin(), t.selected.end(), 0);
    for (int idx : matched) {
        if (idx >= 0 && static_cast<size_t>(idx) < t.selected.size())
            t.selected[static_cast<size_t>(idx)] = 1;
    }
    const int primary = matched.front();
    t.anchor = primary;
    update_preview_text();
    const Visual* visual = visual_for(primary);
    if (!visual) {
        relayout();
        visual = visual_for(primary);
    }
    if (visual) {
        const int viewport_h = std::max(0, static_cast<int>(layout_.content_viewport.bottom -
                                                           layout_.content_viewport.top));
        const int center = static_cast<int>((visual->rect.top + visual->rect.bottom) / 2);
        t.scroll_y = std::clamp(center - viewport_h / 2, 0, std::max(0, scroll_max_));
    }
    relayout();
    invalidate();
}

void ExplorerApp::on_drives_done(int tab_index, uint64_t generation, std::vector<core::DriveInfo> drives)
{
    if (tab_index < 0 || static_cast<size_t>(tab_index) >= tabs_.size())
        return;
    TabState& t = tabs_[static_cast<size_t>(tab_index)];
    if (t.generation != generation)
        return;
    t.drives = drives;
    drives_ = std::move(drives);
    t.all_entries.clear();
    for (const auto& d : t.drives) {
        core::FileEntry e;
        e.name = d.display_name;
        e.path = d.root;
        e.is_dir = true;
        e.is_drive = true;
        e.size = d.total;
        e.drive_free = d.free;
        e.type_name = d.type_name;
        e.attrs = 0x10;
        t.all_entries.push_back(std::move(e));
    }
    t.loading = false;
    t.loaded = true;
    t.enum_error.clear();
    if (tab_index == active_) {
        rebuild_items(tab_index, false);
        if (!pending_reveal_path_.empty())
            reveal_pending_path();
    } else {
        invalidate();
    }
}

void ExplorerApp::rebuild_items(int tab_index, bool keep_selection, bool partial)
{
    if (tab_index < 0 || static_cast<size_t>(tab_index) >= tabs_.size())
        return;
    TabState& t = tabs_[static_cast<size_t>(tab_index)];
    std::vector<std::wstring> want;
    if (keep_selection)
        want = selected_paths_for(t);
    else if (tab_index == active_) {
        want = pending_select_;
        pending_select_.clear();
    }

    const bool recycle_bin = core::is_recycle_bin_path(t.path);
    const bool recursive_search = !t.search.empty() && !core::is_this_pc(t.path) && !recycle_bin;
    const std::vector<core::FileEntry>& source = recursive_search ? t.search_results : t.all_entries;
    const bool has_filter = !recursive_search && !t.search.empty();
    std::vector<core::FileEntry> filtered;
    filtered.reserve(source.size());
    for (const auto& e : source) {
        const bool reveal_target = !pending_reveal_path_.empty() &&
                                   same_reveal_path(e.path, pending_reveal_path_);
        if (!recycle_bin && !show_hidden_ && e.is_hidden && !reveal_target)
            continue;
        if (!recycle_bin && hide_os_files_ && (e.attrs & FILE_ATTRIBUTE_SYSTEM) != 0 && !reveal_target)
            continue;
        if (picker_mode_ == static_cast<int>(core::PickerMode::PickFolder) && !e.is_dir)
            continue;
        if (picker_mode_ != 0 && core::picker_mode_allows_filters(picker_mode_) &&
            !picker_request_.filters.empty()) {
            const int fi = std::clamp(picker_filter_index_, 0,
                                      static_cast<int>(picker_request_.filters.size()) - 1);
            if (!core::picker_entry_allowed(e.name, e.is_dir, picker_request_.filters[static_cast<size_t>(fi)].pattern))
                continue;
        }
        if (has_filter && !core::matches_filter(e, t.search, show_extensions_))
            continue;
        filtered.push_back(e);
    }
    t.entries = std::move(filtered);
    if (core::is_this_pc(t.path) && t.group == core::GroupField::None && t.sort == core::SortField::Name &&
        t.dir == core::SortDirection::Ascending) {
        std::stable_sort(t.entries.begin(), t.entries.end(), [](const core::FileEntry& a, const core::FileEntry& b) {
            return core::natural_less(a.path, b.path);
        });
        t.arrangement.groups.clear();
        t.arrangement.items.clear();
        for (size_t i = 0; i < t.entries.size(); ++i)
            t.arrangement.items.push_back(core::OrderedItem{ static_cast<int>(i), -1 });
    } else {
        const auto folder_size_resolver = [this](const core::FileEntry& e, uint64_t& bytes) {
            if (e.is_drive) {
                bytes = e.drive_free;
                return true;
            }
            return folder_size_ready(e.path, bytes);
        };
        t.arrangement = core::arrange_entries(t.entries, t.sort, t.dir, t.group, show_extensions_, 0,
                                              folder_size_resolver);
    }
    const int count = static_cast<int>(t.arrangement.items.size());
    t.selected.assign(static_cast<size_t>(count), 0);
    t.anchor = -1;
    t.hover_item = -1;
    if (tab_index == active_) {
        if (hover_.kind == Hit::Kind::Item)
            hover_ = Hit{};
        hover_select_armed_ = false;
    }
    if (!want.empty() && count > 0) {
        std::unordered_set<std::wstring> want_set;
        want_set.reserve(want.size() * 2);
        for (const auto& w : want)
            want_set.insert(core::to_lower(w));
        int first = -1;
        for (int i = 0; i < count; ++i) {
            const auto& e = t.entries[static_cast<size_t>(t.arrangement.items[static_cast<size_t>(i)].index)];
            if (want_set.find(core::to_lower(e.path)) != want_set.end()) {
                t.selected[static_cast<size_t>(i)] = 1;
                if (first < 0)
                    first = i;
            }
        }
        t.anchor = first;
    }
    if (picker_single_select() && t.anchor >= 0) {
        for (size_t i = 0; i < t.selected.size(); ++i)
            t.selected[i] = (static_cast<int>(i) == t.anchor) ? 1 : 0;
    }
    if (tab_index == active_ && !partial && !pending_new_rename_path_.empty()) {
        const std::wstring created = pending_new_rename_path_;
        pending_new_rename_path_.clear();
        for (int i = 0; i < count; ++i) {
            const int idx = t.arrangement.items[static_cast<size_t>(i)].index;
            if (idx < 0 || static_cast<size_t>(idx) >= t.entries.size() ||
                !core::iequals(t.entries[static_cast<size_t>(idx)].path, created))
                continue;
            std::fill(t.selected.begin(), t.selected.end(), 0);
            t.selected[static_cast<size_t>(i)] = 1;
            t.anchor = i;
            begin_rename();  // Explorer enters inline rename right after creating an item
            break;
        }
    }
    if (tab_index == active_ && rename_active_) {
        // Rebind the active rename edit to the original file identity; cancel it if the file
        // vanished from the rebuilt arrangement (never retarget another row).
        int bound = -1;
        if (!rename_path_.empty()) {
            for (int i = 0; i < count; ++i) {
                const int idx = t.arrangement.items[static_cast<size_t>(i)].index;
                if (idx >= 0 && static_cast<size_t>(idx) < t.entries.size() &&
                    core::iequals(t.entries[static_cast<size_t>(idx)].path, rename_path_)) {
                    bound = i;
                    break;
                }
            }
        }
        if (bound < 0) {
            rename_active_ = false;
            rename_item_ = -1;
            rename_path_.clear();
        } else {
            rename_item_ = bound;
        }
    }
    if (tab_index == active_ && !partial) {
        if (t.pending_scroll_y >= 0) {
            t.scroll_y = t.pending_scroll_y;
            t.pending_scroll_y = -1;
        }
        update_preview_text();
        relayout();
        update_folder_size_requests();
        if (tab_open_index_ >= static_cast<int>(tabs_.size()))
            tab_open_index_ = -1;
    }
    if (!partial)
        invalidate();
}

std::vector<std::wstring> ExplorerApp::selected_paths_for(const TabState& t) const
{
    std::vector<std::wstring> out;
    const size_t n = std::min(t.arrangement.items.size(), t.selected.size());
    for (size_t i = 0; i < n; ++i) {
        if (!t.selected[i])
            continue;
        const int idx = t.arrangement.items[i].index;
        if (idx >= 0 && static_cast<size_t>(idx) < t.entries.size())
            out.push_back(t.entries[static_cast<size_t>(idx)].path);
    }
    return out;
}

std::vector<std::wstring> ExplorerApp::selected_paths() const
{
    if (tabs_.empty())
        return {};
    return selected_paths_for(tab());
}

int ExplorerApp::rename_target_index() const
{
    if (tabs_.empty() || rename_path_.empty())
        return -1;
    const TabState& t = tab();
    const int count = static_cast<int>(t.arrangement.items.size());
    if (rename_item_ >= 0 && rename_item_ < count) {
        const int idx = t.arrangement.items[static_cast<size_t>(rename_item_)].index;
        if (idx >= 0 && static_cast<size_t>(idx) < t.entries.size() &&
            core::iequals(t.entries[static_cast<size_t>(idx)].path, rename_path_))
            return rename_item_;
    }
    for (int i = 0; i < count; ++i) {
        const int idx = t.arrangement.items[static_cast<size_t>(i)].index;
        if (idx >= 0 && static_cast<size_t>(idx) < t.entries.size() &&
            core::iequals(t.entries[static_cast<size_t>(idx)].path, rename_path_))
            return i;
    }
    return -1;
}

std::vector<const core::FileEntry*> ExplorerApp::selected_entries() const
{
    std::vector<const core::FileEntry*> out;
    if (tabs_.empty())
        return out;
    const TabState& t = tab();
    const size_t n = std::min(t.arrangement.items.size(), t.selected.size());
    for (size_t i = 0; i < n; ++i) {
        if (!t.selected[i])
            continue;
        const int idx = t.arrangement.items[i].index;
        if (idx >= 0 && static_cast<size_t>(idx) < t.entries.size())
            out.push_back(&t.entries[static_cast<size_t>(idx)]);
    }
    return out;
}

std::vector<std::wstring> ExplorerApp::current_names() const
{
    std::vector<std::wstring> names;
    if (tabs_.empty())
        return names;
    for (const auto& e : tab().all_entries)
        names.push_back(e.name);
    return names;
}

uint64_t ExplorerApp::preview_now() const
{
    return preview_clock_ ? preview_clock_() : GetTickCount64();
}

void ExplorerApp::clear_preview_settle()
{
    std::wstring().swap(preview_settle_key_);
    std::wstring().swap(preview_settle_path_);
    preview_settle_mtime_ = 0;
    preview_settle_size_ = 0;
    preview_settle_w_ = 0;
    preview_settle_h_ = 0;
    preview_settle_deadline_ = 0;
}

uint64_t ExplorerApp::preview_settle_remaining_ms() const
{
    if (preview_settle_key_.empty())
        return 0;
    const uint64_t now = preview_now();
    return now >= preview_settle_deadline_ ? 0 : preview_settle_deadline_ - now;
}

void ExplorerApp::disable_preview_state()
{
    cancel_pending_previews();
    clear_preview_cache();
    clear_preview_settle();
    preview_focus_ = false;
    for (TabState& t : tabs_) {
        std::wstring().swap(t.preview_text);
        t.preview_text_path.clear();
        t.preview_index = 0;
    }
}

void ExplorerApp::update_preview_text()
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    t.preview_index = 0;
    preview_focus_ = false;
    if (!preview_pane_)
        return;  // preview disabled: no preview work/cancels/cache touches
    if (!t.preview_text.empty())
        std::wstring().swap(t.preview_text);
    t.preview_text_path.clear();
    // Selection changed: any in-flight decode/settle for the previous selection is cancelled
    // (stale completions ignored; cached assets stay keyed by source path+mtime+size).
    cancel_pending_previews();
}

const core::FileEntry* ExplorerApp::active_preview_entry() const
{
    if (tabs_.empty())
        return nullptr;
    const auto entries = selected_entries();
    if (entries.empty())
        return nullptr;
    const size_t idx = std::min(tab().preview_index, entries.size() - 1);
    return entries[idx];
}

void ExplorerApp::step_preview(int delta)
{
    if (!preview_pane_ || tabs_.empty())
        return;
    const int count = preview_count();
    if (count <= 1 || delta == 0)
        return;
    TabState& t = tab();
    const int cur = std::clamp(static_cast<int>(t.preview_index), 0, count - 1);
    int next = (cur + delta) % count;
    if (next < 0)
        next += count;
    t.preview_index = static_cast<size_t>(next);
    preview_focus_ = true;
    cancel_pending_previews();
    if (!t.preview_text.empty())
        std::wstring().swap(t.preview_text);
    t.preview_text_path.clear();
    invalidate();
}

void ExplorerApp::step_preview_internal(int delta)
{
    step_preview(delta);
}

void ExplorerApp::cancel_pending_previews()
{
    for (auto& kv : preview_tokens_) {
        if (kv.second)
            platform_.cancel_preview(kv.second);
    }
    std::map<std::wstring, std::shared_ptr<core::CancelToken>>().swap(preview_tokens_);
    std::map<std::wstring, uint64_t>().swap(preview_pending_);
    clear_preview_settle();
}

void ExplorerApp::clear_preview_cache()
{
    // Free all retained preview pixels/text/archive listings and bucket allocations.
    std::unordered_map<std::wstring, PreviewCacheSlot>().swap(preview_cache_);
    std::list<std::wstring>().swap(preview_order_);
    preview_cache_bytes_ = 0;
}

void ExplorerApp::trim_preview_cache()
{
    constexpr size_t kMaxEntries = 16;
    constexpr size_t kMaxBytes = 32u * 1024u * 1024u;
    while (!preview_cache_.empty() && (preview_cache_.size() > kMaxEntries || preview_cache_bytes_ > kMaxBytes)) {
        const std::wstring oldest = preview_order_.back();
        preview_order_.pop_back();
        auto it = preview_cache_.find(oldest);
        if (it == preview_cache_.end())
            continue;
        preview_cache_bytes_ = preview_cache_bytes_ > it->second.bytes ? preview_cache_bytes_ - it->second.bytes : 0;
        preview_cache_.erase(it);
    }
}

void ExplorerApp::schedule_preview_settle(const core::FileEntry& entry, int max_w, int max_h)
{
    const std::wstring key = core::preview_cache_key(entry.path, entry.mtime, entry.size);
    // A render for this exact source/target is already in flight: keep it instead of
    // cancelling/restarting it from every repaint that still sees the lower-res cache.
    if (preview_pending_.find(key) != preview_pending_.end())
        return;
    if (preview_settle_key_ == key && preview_settle_w_ == max_w && preview_settle_h_ == max_h)
        return;  // same target already debouncing; keep original deadline
    // Cancel any superseded in-flight vector render for this key; keep showing the cached image.
    auto tit = preview_tokens_.find(key);
    if (tit != preview_tokens_.end()) {
        if (tit->second)
            platform_.cancel_preview(tit->second);
        preview_tokens_.erase(tit);
    }
    preview_settle_key_ = key;
    preview_settle_path_ = entry.path;
    preview_settle_mtime_ = entry.mtime;
    preview_settle_size_ = entry.size;
    preview_settle_w_ = max_w;
    preview_settle_h_ = max_h;
    preview_settle_deadline_ = preview_now() + preview_settle_duration_ms_;
}

void ExplorerApp::start_preview_request(const core::FileEntry& entry, int max_w, int max_h)
{
    const std::wstring key = core::preview_cache_key(entry.path, entry.mtime, entry.size);
    auto pit = preview_pending_.find(key);
    if (pit != preview_pending_.end()) {
        auto tit = preview_tokens_.find(key);
        if (tit != preview_tokens_.end() && tit->second)
            platform_.cancel_preview(tit->second);
        preview_tokens_.erase(key);
        preview_pending_.erase(pit);
    }
    const uint64_t request_id = ++preview_request_seq_;
    preview_pending_[key] = request_id;
    ++preview_render_count_;
    auto token = platform_.request_preview(entry.path, max_w, max_h,
                                           [this, key, request_id](core::PreviewResult r) {
                                               on_preview_done(key, request_id, std::move(r));
                                           });
    auto pending_it = preview_pending_.find(key);
    if (pending_it != preview_pending_.end() && pending_it->second == request_id && token)
        preview_tokens_[key] = std::move(token);
}

bool ExplorerApp::preview_tick()
{
    if (!preview_pane_) {
        clear_preview_settle();
        return false;
    }
    if (preview_settle_key_.empty())
        return false;
    if (preview_now() < preview_settle_deadline_)
        return false;
    const std::wstring path = preview_settle_path_;
    const uint64_t mtime = preview_settle_mtime_;
    const uint64_t size = preview_settle_size_;
    const int w = preview_settle_w_;
    const int h = preview_settle_h_;
    clear_preview_settle();
    core::FileEntry e;
    e.path = path;
    e.name = core::file_name(path);
    e.mtime = mtime;
    e.size = size;
    start_preview_request(e, w, h);
    return true;
}

const core::PreviewResult* ExplorerApp::preview_for(const core::FileEntry& entry, int max_w, int max_h)
{
    if (!preview_pane_ || max_w <= 0 || max_h <= 0 || entry.path.empty() || entry.is_dir)
        return nullptr;
    const std::wstring key = core::preview_cache_key(entry.path, entry.mtime, entry.size);
    auto it = preview_cache_.find(key);
    if (it != preview_cache_.end()) {
        preview_order_.splice(preview_order_.begin(), preview_order_, it->second.order_it);
        if (!it->second.value.ok)
            return nullptr;
        const core::PreviewResult& cached = it->second.value;
        if (cached.vector_source && cached.w > 0 && cached.h > 0) {
            const double scale = std::min(static_cast<double>(max_w) / cached.w,
                                          static_cast<double>(max_h) / cached.h);
            if (scale > 1.02) {
                // Cached render is now smaller than the display fit target: keep painting it
                // scaled and debounce one higher-res re-render after the resize settles.
                schedule_preview_settle(entry, max_w, max_h);
            } else {
                if (preview_settle_key_ == key)
                    clear_preview_settle();
                auto pit = preview_pending_.find(key);
                if (pit != preview_pending_.end()) {
                    auto tit = preview_tokens_.find(key);
                    if (tit != preview_tokens_.end() && tit->second)
                        platform_.cancel_preview(tit->second);
                    preview_tokens_.erase(key);
                    preview_pending_.erase(pit);
                }
            }
        }
        return &cached;
    }
    if (preview_pending_.count(key))
        return nullptr;
    start_preview_request(entry, max_w, max_h);
    it = preview_cache_.find(key);
    if (it != preview_cache_.end() && it->second.value.ok)
        return &it->second.value;
    return nullptr;
}

void ExplorerApp::on_preview_done(const std::wstring& key, uint64_t request_id, core::PreviewResult result)
{
    auto pending_it = preview_pending_.find(key);
    if (pending_it == preview_pending_.end() || pending_it->second != request_id)
        return;  // superseded/cancelled request: ignore stale completion
    preview_pending_.erase(pending_it);
    preview_tokens_.erase(key);
    if (result.cancelled || !preview_pane_)
        return;
    const bool needs_image = result.kind != core::PreviewKind::Text && result.kind != core::PreviewKind::Archive;
    if (result.kind == core::PreviewKind::Text) {
        result.ok = true;
    } else if (result.ok && needs_image && (result.bgra.empty() || result.w <= 0 || result.h <= 0)) {
        result.ok = false;
        result.w = result.h = 0;
        result.bgra.clear();
    }
    auto existing = preview_cache_.find(key);
    if (existing != preview_cache_.end() && existing->second.value.ok && !result.ok) {
        // Keep a previously good cached preview if a debounced vector refresh fails.
        return;
    }
    if (existing != preview_cache_.end()) {
        preview_cache_bytes_ =
            preview_cache_bytes_ > existing->second.bytes ? preview_cache_bytes_ - existing->second.bytes : 0;
        preview_order_.erase(existing->second.order_it);
        preview_cache_.erase(existing);
    }
    size_t bytes = result.bgra.size() * sizeof(uint32_t) + result.text.size() * sizeof(wchar_t) +
                   result.message.size() * sizeof(wchar_t) + key.size() * sizeof(wchar_t) + 256;
    for (const core::ArchiveEntry& ae : result.archive_entries)
        bytes += ae.name.size() * sizeof(wchar_t) + 64;
    preview_order_.push_front(key);
    preview_cache_.emplace(key, PreviewCacheSlot{ std::move(result), preview_order_.begin(), bytes });
    preview_cache_bytes_ += bytes;
    trim_preview_cache();
    invalidate_async();
}

void ExplorerApp::prepare_navigation()
{
    close_menus();
    cancel_rename();
    path_edit_active_ = false;
    path_edit_replace_ = false;
    search_focus_ = false;
    search_replace_ = false;
    pending_new_rename_path_.clear();
}

void ExplorerApp::refresh_with_selection()
{
    if (tabs_.empty())
        return;
    prepare_navigation();
    pending_select_ = selected_paths();
    load_tab(active_);
}

void ExplorerApp::open_folder_target(const std::wstring& path)
{
    if (open_new_window_ && picker_mode_ == 0 && !core::is_this_pc(path)) {
        platform_.open_new_window(path);
        relayout();
        invalidate();
        return;
    }
    navigate(path);
}

void ExplorerApp::invalidate_inactive_tabs_enumeration(int active_index)
{
    for (int i = 0; i < static_cast<int>(tabs_.size()); ++i) {
        if (i == active_index)
            continue;
        TabState& o = tabs_[static_cast<size_t>(i)];
        if (o.enum_token) {
            platform_.cancel_enum(o.enum_token);
            o.enum_token.reset();
        }
        cancel_tab_search(o);
        ++o.generation;
        ++o.search_generation;
        o.loading = false;
        o.loaded = false;
        o.needs_reload = true;
        o.entries_dirty = false;
        o.search_active = false;
        o.search_loading = false;
        o.search_folder.clear();
        o.all_entries.clear();
        o.entries.clear();
        o.arrangement = {};
        o.selected.clear();
        o.anchor = -1;
        o.hover_item = -1;
        std::vector<core::FileEntry>().swap(o.search_results);
        std::vector<std::wstring>().swap(o.search_preserve);
    }
}

const Visual* ExplorerApp::visual_for(int arrangement_item) const
{
    if (arrangement_item < 0 || static_cast<size_t>(arrangement_item) >= visual_index_.size())
        return nullptr;
    const int index = visual_index_[static_cast<size_t>(arrangement_item)];
    if (index < 0 || static_cast<size_t>(index) >= visuals_.size())
        return nullptr;
    return &visuals_[static_cast<size_t>(index)];
}

bool ExplorerApp::item_checkbox_contains(const RECT& abs_item, int x, int y) const
{
    if (!item_check_boxes_ || tabs_.empty())
        return false;
    const TabState& t = tab();
    const bool row_view = t.view == core::ViewMode::Details || t.view == core::ViewMode::List ||
                          t.view == core::ViewMode::Content;
    const RECT box = item_checkbox_rect(abs_item, row_view);
    return x >= box.left && x < box.right && y >= box.top && y < box.bottom;
}

int ExplorerApp::item_at(int x, int y) const
{
    if (tabs_.empty())
        return -1;
    const RECT vp = layout_.content_viewport;
    if (x < vp.left || x >= vp.right || y < vp.top || y >= vp.bottom)
        return -1;
    const TabState& t = tab();
    const int lx = x - vp.left;
    const int ly = y - vp.top + t.scroll_y;
    if (t.view == core::ViewMode::Details && !layout_.detail_cols.empty()) {
        // Empty space to the right of the last column is background (marquee), like Explorer.
        int cols_right = static_cast<int>(vp.left);
        for (const auto& col : layout_.detail_cols)
            cols_right = std::max(cols_right, static_cast<int>(col.rect.right));
        if (x >= cols_right)
            return -1;
    }
    // Visuals are laid out top-to-bottom with non-decreasing rect.top/rect.bottom, so binary
    // search the first candidate at/below ly instead of scanning every item on each move.
    size_t lo = 0;
    size_t hi = visuals_.size();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (visuals_[mid].rect.bottom <= ly)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (size_t i = lo; i < visuals_.size(); ++i) {
        const Visual& v = visuals_[i];
        if (v.rect.top > ly)
            break;
        if (v.header || v.item < 0)
            continue;
        if (lx >= v.rect.left && lx < v.rect.right && ly >= v.rect.top && ly < v.rect.bottom)
            return v.item;
    }
    return -1;
}

void ExplorerApp::add_detail_hot_text(int item, const UiFont& font, const std::wstring& s,
                                      const RECT& cell, UINT fmt) const
{
    if (s.empty())
        return;
    const SIZE sz = text_measure(font, s);
    const LONG avail = cell.right - cell.left;
    if (sz.cx <= 0 || avail <= 0)
        return;
    const LONG w = std::min<LONG>(sz.cx, avail);
    RECT r = cell;
    if (fmt & DT_RIGHT) {
        r.left = r.right - w;
    } else if (fmt & DT_CENTER) {
        r.left += (avail - w) / 2;
        r.right = r.left + w;
    } else {
        r.right = r.left + w;
    }
    add_detail_hot(item, r);
}

void ExplorerApp::add_detail_content_rects(int item, const RECT& row, const core::FileEntry& entry) const
{
    const int isz = S(16);
    const int shift = item_check_boxes_ ? S(kItemCheckboxShift) : 0;
    if (item_check_boxes_)
        add_detail_hot(item, item_checkbox_rect(row, true));
    for (const DetailCol& col : layout_.detail_cols) {
        const int col_x = col.body_rect.left;
        const int col_w = col.body_rect.right - col.body_rect.left;
        if (col_x >= row.right || col_x + col_w <= row.left)
            continue;
        if (col.id == core::ColumnId::Name) {
            const int ix = col_x + S(kColNameIconX) + shift;
            const int iy = row.top + ((row.bottom - row.top) - isz) / 2;
            add_detail_hot(item, RECT{ ix, iy, ix + isz, iy + isz });
            const int text_l = col_x + S(kColNameTextOffset) + shift;
            const int text_r = col_x + col_w - S(kColPadRight);
            if (text_r > text_l) {
                add_detail_hot_text(
                    item, fonts_.item, core::display_name(entry.name, entry.is_dir, show_extensions_),
                    RECT{ text_l, row.top, text_r, row.bottom }, DT_LEFT | DT_END_ELLIPSIS);
            }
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
        const RECT cell{ cell_l, row.top, cell_r, row.bottom };
        add_detail_hot_text(item, fonts_.sub, value, cell,
                            (col.right_align ? DT_RIGHT : DT_LEFT) | DT_END_ELLIPSIS);
    }
}

bool ExplorerApp::on_detail_content(int item, int x, int y) const
{
    bool measured = false;
    auto scan = [&]() {
        for (const auto& entry : detail_hot_) {
            if (entry.first != item)
                continue;
            measured = true;
            if (PtInRect(&entry.second, POINT{ x, y }))
                return true;
        }
        return false;
    };
    if (scan())
        return true;
    if (measured)
        return false;
    // Not painted yet (first interaction or harness): compute the same content boxes now.
    if (tabs_.empty())
        return true;
    const TabState& t = tab();
    if (item < 0 || static_cast<size_t>(item) >= t.arrangement.items.size())
        return true;
    const int entry_index = t.arrangement.items[static_cast<size_t>(item)].index;
    if (entry_index < 0 || static_cast<size_t>(entry_index) >= t.entries.size())
        return true;
    const Visual* vis = nullptr;
    for (const auto& v : visuals_) {
        if (!v.header && v.item == item) {
            vis = &v;
            break;
        }
    }
    const RECT vp = layout_.content_viewport;
    const RECT row{ static_cast<int>(vp.left + (vis ? vis->rect.left : 0)),
                    static_cast<int>(vp.top + (vis ? vis->rect.top : 0)) - t.scroll_y,
                    static_cast<int>(vp.left + (vis ? vis->rect.right : 0)),
                    static_cast<int>(vp.top + (vis ? vis->rect.bottom : 0)) - t.scroll_y };
    add_detail_content_rects(item, row, t.entries[static_cast<size_t>(entry_index)]);
    return scan() ? true : !measured;
}

void ExplorerApp::ensure_visible(int arrangement_item)
{
    if (tabs_.empty())
        return;
    const Visual* v = visual_for(arrangement_item);
    if (!v)
        return;
    TabState& t = tab();
    const int vp = layout_.content_viewport.bottom - layout_.content_viewport.top;
    int top_inset = 0;
    if (t.view == core::ViewMode::Details)
        top_inset = S(kDetailsHeaderH);
    else if (core::is_this_pc(t.path) && t.search.empty())
        top_inset = S(kThisPcHeaderH) + S(10);
    const int vis_top = t.scroll_y + top_inset;
    const int vis_bottom = t.scroll_y + vp;
    if (v->rect.top < vis_top)
        t.scroll_y = std::max(0, static_cast<int>(v->rect.top) - top_inset);
    else if (v->rect.bottom > vis_bottom)
        t.scroll_y += static_cast<int>(v->rect.bottom) - vis_bottom;
    clamp_scroll(t);
    relayout();
}

void ExplorerApp::select_arrangement_item(int index, bool ctrl, bool shift)
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    const int count = static_cast<int>(t.arrangement.items.size());
    if (index < 0 || index >= count)
        return;  // stale hover/click index from a previous view can never select anything
    if (picker_single_select()) {
        ctrl = false;
        shift = false;
    }
    core::apply_click_selection(t.selected, count, index, ctrl, shift, t.anchor);
    if (picker_mode_ != 0 && !picker_field_focus_)
        picker_update_field_from_selection();
    update_preview_text();
    relayout();
    invalidate();
}

void ExplorerApp::move_selection(int dx, int dy, bool extend)
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    const int count = static_cast<int>(t.arrangement.items.size());
    if (count <= 0)
        return;
    if (picker_single_select())
        extend = false;
    const bool this_pc = core::is_this_pc(t.path);
    const RECT vp = layout_.content_viewport;
    const int vp_w = std::max(1, static_cast<int>(vp.right - vp.left));
    int cols = 1;
    if (this_pc && t.view != core::ViewMode::Details) {
        const int gap = S(kCardGap);
        cols = std::max(1, (vp_w + gap) / (S(kCardW) + gap));
    } else if (is_grid_view(t.view)) {
        cols = std::max(1, vp_w / S(grid_spec(t.view).cell_w));
    } else if (t.view == core::ViewMode::Tiles) {
        const int gap = S(kTileGap);
        cols = std::max(1, (vp_w + gap) / (S(kTileCellW) + gap));
    } else if (t.view == core::ViewMode::Content) {
        cols = 1;
    }

    int cur = t.anchor >= 0 ? t.anchor : core::first_selected(t.selected);
    int target = cur < 0 ? 0 : cur;
    if (dy != 0) {
        target = (cur < 0 ? 0 : cur) + dy * cols;
    } else if (dx != 0) {
        if (cols <= 1)
            return;
        target = (cur < 0 ? 0 : cur) + dx;
        if (cur >= 0) {
            if (target < 0 || target >= count)
                return;
            if (std::abs((target % cols) - (cur % cols)) > 1)
                return;
        }
    }
    if (dy == 0 && dx == 0)
        return;
    target = std::clamp(target, 0, count - 1);
    if (extend && t.anchor >= 0) {
        std::fill(t.selected.begin(), t.selected.end(), 0);
        const int a = std::min(t.anchor, target);
        const int b = std::max(t.anchor, target);
        for (int i = a; i <= b; ++i)
            t.selected[static_cast<size_t>(i)] = 1;
    } else {
        std::fill(t.selected.begin(), t.selected.end(), 0);
        t.selected[static_cast<size_t>(target)] = 1;
        t.anchor = target;
    }
    update_preview_text();
    ensure_visible(target);
    invalidate();
}

// ---- navigation / tabs ----

void ExplorerApp::navigate(const std::wstring& path, const std::wstring& select_path)
{
    if (tabs_.empty())
        return;
    // External/direct navigation (WM_COPYDATA / forwarded path) closes any in-window modal
    // overlay first so it never navigates behind a stale dialog/menu.
    if (folder_options_active_)
        close_folder_options();
    if (settings_active_)
        close_settings();
    if (columns_dialog_active_)
        close_columns_dialog();
    TabState& t = tab();
    std::wstring target = (path.empty() || core::is_this_pc(path))
                              ? std::wstring(core::kThisPcPath)
                              : core::canonical_nav_path(core::normalize_path_lexical(path));
    DIAG_INFO("nav", "navigate", L"tab=%d from=\"%ls\" to=\"%ls\" select=\"%ls\"", active_, t.path.c_str(),
              target.c_str(), select_path.c_str());
    if (!core::is_this_pc(target) && !core::is_recycle_bin_path(target) &&
        !platform_.dir_exists(target)) {
        DIAG_WARN("nav", "navigate_missing", L"path=\"%ls\"", target.c_str());
        set_notice(L"Windows cannot find that path. Check the spelling and try again.", true);
        return;
    }
    if (!select_path.empty())
        core::diag_log(L"navigate path=\"%ls\" select=\"%ls\"", target.c_str(), select_path.c_str());
    pending_reveal_path_ = select_path.empty() ? std::wstring() : core::normalize_path_lexical(select_path);
    pending_reveal_paths_.clear();
    if (!pending_reveal_path_.empty())
        pending_reveal_paths_.push_back(pending_reveal_path_);
    if (core::iequals(t.path, target)) {
        if (!pending_reveal_path_.empty()) {
            prepare_navigation();
            if (t.loaded && !t.loading) {
                // Fast path: folder is already loaded — select and center immediately without
                // re-enumerating from disk (prevents stalls/flicker on rapid Reveal in Explorer).
                reveal_pending_path();
                if (pending_reveal_path_.empty())
                    return;
            } else if (t.loading) {
                pending_select_.assign(1, pending_reveal_path_);
                return;
            }
            pending_select_.assign(1, pending_reveal_path_);
            load_tab(active_);
        } else {
            refresh_with_selection();
        }
        return;
    }
    prepare_navigation();
    t.back.push_back(t.path);
    if (t.back.size() > 64)
        t.back.erase(t.back.begin());
    t.forward.clear();
    t.path = target;
    t.scroll_y = 0;
    t.search.clear();
    notice_.clear();
    notice_error_ = false;
    pending_select_.clear();
    if (!select_path.empty())
        pending_select_.push_back(select_path);
    if (picker_mode_ != 0 && picker_field_focus_) {
        picker_field_focus_ = false;
        picker_field_replace_ = false;
    }
    load_tab(active_);
    if (picker_mode_ != 0)
        picker_navigate_field();
}

void ExplorerApp::reveal_items(const std::wstring& folder, const std::vector<std::wstring>& item_paths,
                               bool deselect_others)
{
    core::diag_log(L"reveal_items folder=\"%ls\" item=\"%ls\" count=%zu deselect=%d",
                   folder.c_str(), item_paths.empty() ? L"" : item_paths.front().c_str(),
                   item_paths.size(), deselect_others ? 1 : 0);
    if (tabs_.empty())
        return;
    if (folder_options_active_)
        close_folder_options();
    if (settings_active_)
        close_settings();
    if (columns_dialog_active_)
        close_columns_dialog();
    prepare_navigation();

    const std::wstring target = (folder.empty() || core::is_this_pc(folder))
                                    ? std::wstring(core::kThisPcPath)
                                    : core::canonical_nav_path(core::normalize_path_lexical(folder));
    // Do NOT call dir_exists() here — it blocks the UI thread (can hold the message pump
    // for hundreds of ms on cold/network paths) and causes rapid reveal calls from VS Code
    // and other tools to time out and spawn extra windows. The enum worker validates the
    // path; a bad path produces an enum error shown in the content area, which is fine.

    std::vector<std::wstring> normalized_items;
    normalized_items.reserve(item_paths.size());
    for (const auto& p : item_paths) {
        if (!p.empty())
            normalized_items.push_back(core::normalize_path_lexical(p));
    }

    // If another open tab already displays this folder, switch straight to it.
    if (!core::iequals(tab().path, target)) {
        for (int i = 0; i < static_cast<int>(tabs_.size()); ++i) {
            if (core::iequals(tabs_[static_cast<size_t>(i)].path, target)) {
                activate_tab(i);
                break;
            }
        }
    }

    // Keep prior selection when SHOpenFolderAndSelectItems adds items (no SVSI_DESELECTOTHERS).
    if (!deselect_others && !normalized_items.empty() && core::iequals(tab().path, target)) {
        TabState& t = tab();
        if (t.loaded && !t.loading) {
            int first_added = -1;
            for (const auto& ip : normalized_items) {
                for (size_t i = 0; i < t.arrangement.items.size(); ++i) {
                    const int entry_index = t.arrangement.items[i].index;
                    if (entry_index >= 0 && static_cast<size_t>(entry_index) < t.entries.size() &&
                        same_reveal_path(t.entries[static_cast<size_t>(entry_index)].path, ip)) {
                        if (i < t.selected.size())
                            t.selected[i] = 1;
                        if (first_added < 0)
                            first_added = static_cast<int>(i);
                        break;
                    }
                }
            }
            if (first_added >= 0) {
                t.anchor = first_added;
                update_preview_text();
                relayout();
                invalidate();
                return;
            }
        } else {
            // Folder is loading — append to pending so on_enum_done handles them.
            for (const auto& ip : normalized_items) {
                pending_reveal_paths_.push_back(ip);
                pending_select_.push_back(ip);
            }
            if (!normalized_items.empty())
                pending_reveal_path_ = normalized_items.front();  // always use latest item
            return;
        }
    }

    if (normalized_items.empty()) {
        if (!core::iequals(tab().path, target))
            navigate(target);
        return;
    }

    // Always overwrite pending with the latest request — the last reveal wins.
    pending_reveal_path_ = normalized_items.front();
    pending_reveal_paths_ = normalized_items;
    pending_select_ = normalized_items;

    if (core::iequals(tab().path, target)) {
        TabState& t = tab();
        if (t.loaded && !t.loading) {
            reveal_pending_path();
            if (pending_reveal_path_.empty())
                return;
            // Item not yet visible (hidden/system or newly created) — reload with bypass.
            load_tab(active_);
            return;
        }
        // t.loading or not yet loaded: pending_* set above, on_enum_done will handle them.
        return;
    }
    // Different folder: navigate directly without dir_exists() on the UI thread.
    // dir_exists() can block for hundreds of ms on cold/network paths and prevents
    // rapid reveal calls from forwarding correctly via SendMessageTimeout.
    // The enum worker validates the path; a missing folder produces an enum error.
    TabState& t2 = tab();
    prepare_navigation();
    t2.back.push_back(t2.path);
    if (t2.back.size() > 64)
        t2.back.erase(t2.back.begin());
    t2.forward.clear();
    t2.path = target;
    t2.scroll_y = 0;
    t2.search.clear();
    notice_.clear();
    notice_error_ = false;
    // pending_* already set above before this branch
    load_tab(active_);
    if (picker_mode_ != 0)
        picker_navigate_field();
}

void ExplorerApp::go_back()
{
    if (tabs_.empty())
        return;
    if (folder_options_active_)
        close_folder_options();
    if (settings_active_)
        close_settings();
    if (columns_dialog_active_)
        close_columns_dialog();
    TabState& t = tab();
    if (t.back.empty())
        return;
    const std::wstring target = t.back.back();
    t.back.pop_back();
    t.forward.push_back(t.path);
    t.path = target;
    t.scroll_y = 0;
    t.search.clear();
    prepare_navigation();
    pending_select_.clear();
    load_tab(active_);
    DIAG_INFO("nav", "go_back", L"tab=%d path=\"%ls\" back=%zu forward=%zu", active_, target.c_str(),
              t.back.size(), t.forward.size());
    if (picker_mode_ != 0)
        picker_navigate_field();
}

void ExplorerApp::go_forward()
{
    if (tabs_.empty())
        return;
    if (folder_options_active_)
        close_folder_options();
    if (settings_active_)
        close_settings();
    if (columns_dialog_active_)
        close_columns_dialog();
    TabState& t = tab();
    if (t.forward.empty())
        return;
    const std::wstring target = t.forward.back();
    t.forward.pop_back();
    t.back.push_back(t.path);
    t.path = target;
    t.scroll_y = 0;
    t.search.clear();
    prepare_navigation();
    pending_select_.clear();
    load_tab(active_);
    DIAG_INFO("nav", "go_forward", L"tab=%d path=\"%ls\" back=%zu forward=%zu", active_, target.c_str(),
              t.back.size(), t.forward.size());
    if (picker_mode_ != 0)
        picker_navigate_field();
}

void ExplorerApp::go_up()
{
    if (tabs_.empty())
        return;
    const std::wstring from = tab().path;
    if (core::is_recycle_bin_path(from)) {
        navigate(core::kThisPcPath);
        return;
    }
    const std::wstring parent = core::parent_path(from);
    if (parent.empty())
        return;
    // Explorer selects the folder we just came from after going up.
    navigate(parent, from);
}

void ExplorerApp::refresh()
{
    if (tabs_.empty())
        return;
    if (folder_options_active_)
        close_folder_options();
    DIAG_INFO("nav", "refresh", L"tab=%d path=\"%ls\"", active_, tab().path.c_str());
    prepare_navigation();
    cancel_pending_folder_sizes(true);  // Refresh invalidates the session folder-size cache
    // Files may have changed on disk: drop cached search indexes for this folder/ancestors.
    platform_.invalidate_search_cache(tab().path);
    platform_.request_drives([this](std::vector<core::DriveInfo> d) {
        drives_ = std::move(d);
        relayout();
        invalidate();
    });
    refresh_with_selection();
    if (!tab().search.empty())
        apply_search_change();
}

void ExplorerApp::mark_inactive_tabs_stale()
{
    for (size_t i = 0; i < tabs_.size(); ++i) {
        if (static_cast<int>(i) != active_)
            tabs_[i].needs_reload = true;
    }
}

void ExplorerApp::mark_inactive_tabs_for_change(core::FileChangeKind kind, const std::wstring& item1,
                                                const std::wstring& item2)
{
    for (size_t i = 0; i < tabs_.size(); ++i) {
        if (static_cast<int>(i) == active_)
            continue;
        if (core::file_change_affects_folder(kind, item1, item2, tabs_[i].path))
            tabs_[i].needs_reload = true;
    }
}

void ExplorerApp::new_tab()
{
    if (tabs_.empty())
        return;
    close_menus();
    cancel_rename();
    path_edit_active_ = false;
    search_focus_ = false;
    const TabState& cur = tab();
    TabState nt;
    nt.path = core::kThisPcPath;
    nt.view = cur.view;
    nt.sort = cur.sort;
    nt.dir = cur.dir;
    nt.group = cur.group;
    if (tabs_.size() >= 24) {
        set_notice(L"Tab limit reached.", false);
        return;
    }
    tabs_.insert(tabs_.begin() + active_ + 1, std::move(nt));
    ++active_;
    tab_open_index_ = active_;
    tab_close_anim_ = false;
    tab_anim_start_ms_ = menu_clock_now();
    pending_select_.clear();
    pending_new_rename_path_.clear();
    load_tab(active_);
    relayout();
    invalidate();
}

void ExplorerApp::reopen_closed_tab()
{
    if (tabs_.empty() || picker_mode_ != 0)
        return;
    if (closed_tabs_.empty())
        return;
    if (tabs_.size() >= 24) {
        set_notice(L"Tab limit reached.", false);
        return;
    }
    ClosedTabRecord rec = closed_tabs_.back();
    closed_tabs_.pop_back();
    if (!core::is_this_pc(rec.path) && !platform_.dir_exists(rec.path)) {
        set_notice(L"Windows cannot find that folder anymore.", true);
        return;
    }
    close_menus();
    cancel_rename();
    path_edit_active_ = false;
    search_focus_ = false;
    TabState nt;
    nt.path = core::is_this_pc(rec.path) ? std::wstring(core::kThisPcPath) : rec.path;
    nt.view = rec.view;
    nt.sort = rec.sort;
    nt.dir = rec.dir;
    nt.group = rec.group;
    tabs_.insert(tabs_.begin() + active_ + 1, std::move(nt));
    ++active_;
    tab_open_index_ = active_;
    tab_close_anim_ = false;
    tab_anim_start_ms_ = menu_clock_now();
    pending_select_.clear();
    pending_new_rename_path_.clear();
    load_tab(active_);
    relayout();
    invalidate();
}

void ExplorerApp::open_in_new_tab(const std::wstring& path)
{
    if (tabs_.empty())
        return;
    close_menus();
    cancel_rename();
    path_edit_active_ = false;
    search_focus_ = false;
    const std::wstring target = (path.empty() || core::is_this_pc(path))
                                    ? std::wstring(core::kThisPcPath)
                                    : core::normalize_path_lexical(path);
    if (!core::is_this_pc(target) && !platform_.dir_exists(target)) {
        set_notice(L"Windows cannot find that path. Check the spelling and try again.", true);
        return;
    }
    if (tabs_.size() >= 24) {
        set_notice(L"Tab limit reached.", false);
        return;
    }
    const TabState& cur = tab();
    TabState nt;
    nt.path = target;
    nt.view = cur.view;
    nt.sort = cur.sort;
    nt.dir = cur.dir;
    nt.group = cur.group;
    tabs_.insert(tabs_.begin() + active_ + 1, std::move(nt));
    ++active_;
    tab_open_index_ = active_;
    tab_close_anim_ = false;
    tab_anim_start_ms_ = menu_clock_now();
    pending_select_.clear();
    pending_new_rename_path_.clear();
    load_tab(active_);
    relayout();
    invalidate();
}

bool ExplorerApp::close_tab(int index)
{
    if (index < 0 || static_cast<size_t>(index) >= tabs_.size())
        return false;
    if (tabs_.size() == 1) {
        close_requested_ = true;
        if (on_close_)
            on_close_();
        return false;
    }
    if (tabs_[static_cast<size_t>(index)].enum_token) {
        platform_.cancel_enum(tabs_[static_cast<size_t>(index)].enum_token);
        tabs_[static_cast<size_t>(index)].enum_token.reset();
    }
    if (picker_mode_ == 0) {
        const TabState& closed = tabs_[static_cast<size_t>(index)];
        closed_tabs_.push_back(ClosedTabRecord{ closed.path, closed.view, closed.sort, closed.dir, closed.group });
        if (closed_tabs_.size() > 16)
            closed_tabs_.erase(closed_tabs_.begin());
    }
    const bool was_active = index == active_;
    if (animations_enabled_ && static_cast<size_t>(index) < layout_.tab_rects.size()) {
        const TabState& closed = tabs_[static_cast<size_t>(index)];
        tab_close_rect_ = layout_.tab_rects[static_cast<size_t>(index)];
        tab_close_title_ = core::tab_title_for(closed.path, closed.drives.empty() ? drives_ : closed.drives);
        tab_close_anim_ = true;
        tab_open_index_ = -1;
        tab_anim_start_ms_ = menu_clock_now();
    }
    if (tab_open_index_ >= 0) {
        if (index < tab_open_index_)
            --tab_open_index_;
        else if (index == tab_open_index_)
            tab_open_index_ = -1;
    }
    DIAG_INFO("nav", "close_tab", L"index=%d tabs_before=%zu", index, tabs_.size());
    tabs_.erase(tabs_.begin() + index);
    if (index < active_)
        --active_;
    else if (index == active_ && active_ >= static_cast<int>(tabs_.size()))
        active_ = static_cast<int>(tabs_.size()) - 1;
    close_menus();
    cancel_rename();
    path_edit_active_ = false;
    search_focus_ = false;
    pending_new_rename_path_.clear();
    if (was_active) {
        pending_select_.clear();
        load_tab(active_);
    }
    relayout();
    invalidate();
    return true;
}

void ExplorerApp::activate_tab(int index)
{
    if (index < 0 || static_cast<size_t>(index) >= tabs_.size() || index == active_)
        return;
    close_menus();
    cancel_rename();
    path_edit_active_ = false;
    search_focus_ = false;
    pending_new_rename_path_.clear();
    DIAG_INFO("nav", "activate_tab", L"index=%d tabs=%zu path=\"%ls\"", index, tabs_.size(),
              tabs_[static_cast<size_t>(index)].path.c_str());
    active_ = index;
    preview_focus_ = false;
    reset_pointer_state();
    cancel_pending_folder_sizes(false);  // old tab's pending folder-size scans
    TabState& t = tab();
    if (t.needs_reload) {
        t.needs_reload = false;
        const bool had_search = !t.search.empty();
        load_tab(active_);
        if (had_search && !tabs_.empty())
            apply_search_change();
    } else if (!t.loaded && !t.loading) {
        load_tab(active_);
    }
    update_preview_text();
    update_folder_size_requests();
    relayout();
    invalidate();
}

void ExplorerApp::open_item(int arrangement_index)
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    if (arrangement_index < 0 || static_cast<size_t>(arrangement_index) >= t.arrangement.items.size())
        return;
    const int idx = t.arrangement.items[static_cast<size_t>(arrangement_index)].index;
    if (idx < 0 || static_cast<size_t>(idx) >= t.entries.size())
        return;
    const core::FileEntry entry = t.entries[static_cast<size_t>(idx)];
    if (core::is_recycle_bin_path(t.path)) {
        set_notice(L"Restore this item to open it.");
        return;
    }
    if (entry.is_dir) {
        // Folder Options > "Open each folder in its own window": launch a fresh window at the
        // folder through the platform seam (normal same-window navigation stays the default).
        const bool same_window = !(open_new_window_ && picker_mode_ == 0);
        open_folder_target(entry.path);
        if (same_window && picker_mode_ == static_cast<int>(core::PickerMode::SaveFile))
            picker_field_text_ = entry.name;
        return;
    }
    if (picker_mode_ != 0) {
        // Open/Save: double-clicking a file fills the field and confirms the picker.
        picker_field_text_ = entry.name;
        picker_field_replace_ = false;
        picker_field_focus_ = false;
        picker_confirm();
        return;
    }
    const core::OpResult r = platform_.open_path(entry.path);
    if (!r.ok) {
        report_operation_error(L"Unable to open item",
                               r.error.empty() ? L"Windows could not open this item." : r.error);
    }
}

void ExplorerApp::open_selected()
{
    if (tabs_.empty() || core::is_recycle_bin_path(tab().path))
        return;
    if (picker_mode_ != 0) {
        const int first = core::first_selected(tab().selected);
        if (first >= 0)
            open_item(first);
        return;
    }
    // Explorer opens every selected item (files through their default app, folders in the
    // current window / their own window according to Folder Options). Copy the paths first
    // because opening a folder navigates and rebuilds the tab entry array.
    struct Target {
        std::wstring path;
        bool is_dir = false;
    };
    std::vector<Target> targets;
    for (const auto* e : selected_entries()) {
        if (e && !e->path.empty())
            targets.push_back(Target{ e->path, e->is_dir });
    }
    for (const Target& target : targets) {
        if (target.is_dir) {
            open_folder_target(target.path);
        } else {
            const core::OpResult r = platform_.open_path(target.path);
            if (!r.ok) {
                report_operation_error(L"Unable to open item",
                                       r.error.empty() ? L"Windows could not open this item." : r.error);
            }
        }
    }
}

// ---- path edit / search ----

void ExplorerApp::begin_path_edit()
{
    if (tabs_.empty())
        return;
    close_menus();
    cancel_rename();
    search_focus_ = false;
    search_replace_ = false;
    path_edit_active_ = true;
    reset_caret_clock();
    path_edit_text_ = core::is_this_pc(tab().path) ? L"This PC" : tab().path;
    path_edit_replace_ = true;
    relayout();
    invalidate();
}

void ExplorerApp::commit_path_edit()
{
    if (!path_edit_active_)
        return;
    std::wstring text = core::trim(path_edit_text_);
    if (text.size() >= 2 && text.front() == L'"' && text.back() == L'"')
        text = text.substr(1, text.size() - 2);
    if (text.empty()) {
        cancel_path_edit();
        return;
    }
    if (core::iequals(text, L"this pc") || core::iequals(text, L"::thispc")) {
        path_edit_active_ = false;
        navigate(core::kThisPcPath);
        return;
    }
    const std::wstring norm = core::normalize_path_lexical(text);
    if (platform_.dir_exists(norm)) {
        path_edit_active_ = false;
        open_folder_target(norm);
    } else {
        set_notice(L"Windows cannot find that path. Check the spelling and try again.", true);
        invalidate();
    }
}

void ExplorerApp::cancel_path_edit()
{
    if (!path_edit_active_)
        return;
    path_edit_active_ = false;
    relayout();
    invalidate();
}

void ExplorerApp::cancel_tab_search(TabState& t)
{
    if (t.search_token) {
        platform_.cancel_search(t.search_token);
        t.search_token.reset();
    }
}

void ExplorerApp::apply_search_change()
{
    if (tabs_.empty())
        return;
    const int tab_index = active_;
    TabState& t = tab();
    const std::wstring prev_search_folder = t.search_folder;
    search_pending_ = false;
    cancel_tab_search(t);
    std::vector<core::FileEntry>().swap(t.search_results);
    t.search_active = false;
    t.search_loading = false;
    t.search_folder.clear();
    t.search_preserve = selected_paths();
    t.scroll_y = 0;
    t.pending_scroll_y = -1;
    const uint64_t gen = next_generation_++;
    t.search_generation = gen;
    if (t.search.empty() || core::is_this_pc(t.path)) {
        t.search_preserve.clear();
        if (!prev_search_folder.empty())
            platform_.invalidate_search_cache(prev_search_folder);
        rebuild_items(tab_index, false);
        return;
    }
    t.search_active = true;
    t.search_loading = true;
    t.search_folder = t.path;
    // Keep the current selection while typing/filtering (Windows search does not clear it
    // until results without that item arrive).
    rebuild_items(tab_index, false);  // shows "Searching..." until first batch
    t.search_token = platform_.request_search(
        t.path, t.search, show_hidden_, gen,
        [this, tab_index, gen](core::SearchResult r) { on_search_batch(tab_index, gen, std::move(r)); });
}

void ExplorerApp::on_search_batch(int tab_index, uint64_t generation, core::SearchResult result)
{
    if (tab_index < 0 || static_cast<size_t>(tab_index) >= tabs_.size())
        return;
    TabState& t = tabs_[static_cast<size_t>(tab_index)];
    if (t.search_generation != generation || result.cancelled)
        return;
    if (t.search.empty() || !t.search_active || !core::iequals(result.folder, t.search_folder))
        return;
    if (!result.entries.empty()) {
        if (t.search_results.capacity() < t.search_results.size() + result.entries.size())
            t.search_results.reserve(t.search_results.size() + result.entries.size() + 64);
        t.search_results.insert(t.search_results.end(), std::make_move_iterator(result.entries.begin()),
                                std::make_move_iterator(result.entries.end()));
    }
    if (result.done)
        t.search_loading = false;
    if (!result.entries.empty() || result.done) {
        if (!t.search_preserve.empty() && tab_index == active_) {
            pending_select_ = std::move(t.search_preserve);
            t.search_preserve.clear();
            rebuild_items(tab_index, false, false);
        } else {
            rebuild_items(tab_index, true, false);
        }
        if (tab_index == active_)
            relayout();
    }
}

int ExplorerApp::caret_blink_ms() const
{
    if (caret_blink_override_ >= 0)
        return caret_blink_override_;
    // GetCaretBlinkTime() reads the user's Windows caret blink setting (ms; INFINITE = solid).
    const UINT raw = GetCaretBlinkTime();
    return core::caret_blink_interval_ms(static_cast<uint32_t>(raw));
}

bool ExplorerApp::any_text_edit_focused() const
{
    // Single place listing every in-window editable field.
    return search_focus_ || path_edit_active_ || rename_active_ || picker_field_focus_;
}

bool ExplorerApp::caret_blinking() const
{
    return any_text_edit_focused() || terminal_cursor_blinking();
}

void ExplorerApp::reset_caret_clock()
{
    caret_epoch_ms_ = menu_clock_now();
}

bool ExplorerApp::caret_visible() const
{
    if (!any_text_edit_focused())
        return false;
    return core::caret_visible_at(menu_clock_now(), caret_epoch_ms_, caret_blink_ms());
}

void ExplorerApp::clear_typeahead()
{
    typeahead_buffer_.clear();
    typeahead_last_ms_ = 0;
    typeahead_start_index_ = 0;
}

void ExplorerApp::apply_typeahead(wchar_t ch)
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    const int count = static_cast<int>(t.arrangement.items.size());
    if (count <= 0)
        return;
    constexpr uint64_t kTypeAheadIdleMs = 1000;
    const uint64_t now = menu_clock_now();
    const bool new_session = typeahead_buffer_.empty() || now < typeahead_last_ms_ ||
                             now - typeahead_last_ms_ > kTypeAheadIdleMs;
    const wchar_t lower = static_cast<wchar_t>(std::towlower(ch));
    const int cur = core::first_selected(t.selected);
    const int current = cur >= 0 ? cur : t.anchor;
    bool cycle = false;
    if (new_session) {
        typeahead_buffer_.assign(1, lower);
        typeahead_start_index_ = current >= 0 ? current : 0;
    } else if (typeahead_buffer_.size() == 1 && lower == typeahead_buffer_[0]) {
        // Same letter again (including auto-repeat): move to the next matching item.
        cycle = true;
        typeahead_start_index_ = current >= 0 ? (current + 1) % count : 0;
    } else {
        typeahead_buffer_.push_back(lower);
    }
    typeahead_last_ms_ = now;

    auto starts_with = [&](const core::FileEntry& e, const std::wstring& prefix) {
        if (prefix.empty())
            return false;
        const std::wstring shown = core::to_lower(core::display_name(e.name, e.is_dir, show_extensions_));
        const std::wstring actual = core::to_lower(e.name);
        return shown.rfind(prefix, 0) == 0 || actual.rfind(prefix, 0) == 0;
    };
    auto find_match = [&](std::wstring prefix, int start) -> int {
        if (prefix.empty())
            return -1;
        const int begin = ((start % count) + count) % count;
        for (int step = 0; step < count; ++step) {
            const int i = (begin + step) % count;
            const int idx = t.arrangement.items[static_cast<size_t>(i)].index;
            if (idx < 0 || static_cast<size_t>(idx) >= t.entries.size())
                continue;
            if (starts_with(t.entries[static_cast<size_t>(idx)], prefix))
                return i;
        }
        return -1;
    };
    const int start = ((typeahead_start_index_ % count) + count) % count;
    int found = find_match(typeahead_buffer_, start);
    if (found < 0 && typeahead_buffer_.size() > 1) {
        // Multi-letter prefix with no match: fall back to the last typed letter (Explorer-like).
        typeahead_buffer_.assign(1, lower);
        found = find_match(typeahead_buffer_, start);
    }
    (void)cycle;
    if (found < 0)
        return;
    select_arrangement_item(found, false, false);
    ensure_visible(found);
    relayout();
    invalidate();
}

void ExplorerApp::begin_search()
{
    if (tabs_.empty())
        return;
    close_menus();
    cancel_rename();
    path_edit_active_ = false;
    path_edit_replace_ = false;
    // Focusing search (click, Ctrl+E/F, F3) selects any existing query so typing replaces it,
    // matching Chrome/Explorer; an empty query simply starts fresh.
    search_replace_ = !tab().search.empty();
    search_focus_ = true;
    reset_caret_clock();
    relayout();
    invalidate();
}

void ExplorerApp::end_search_focus(bool clear_query)
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    if (clear_query && !t.search.empty()) {
        t.search.clear();
        t.scroll_y = 0;
        apply_search_change();
    }
    search_focus_ = false;
    search_replace_ = false;
    relayout();
    invalidate();
}

// ---- rename ----

void ExplorerApp::begin_rename()
{
    if (tabs_.empty() || core::is_this_pc(tab().path) || core::is_recycle_bin_path(tab().path))
        return;
    close_menus();
    TabState& t = tab();
    const int first = core::first_selected(t.selected);
    if (first < 0 || core::selected_count(t.selected) != 1)
        return;
    const int idx = t.arrangement.items[static_cast<size_t>(first)].index;
    if (idx < 0 || static_cast<size_t>(idx) >= t.entries.size())
        return;
    const core::FileEntry& e = t.entries[static_cast<size_t>(idx)];
    if (e.is_drive)
        return;
    rename_active_ = true;
    rename_item_ = first;
    rename_path_ = e.path;
    rename_original_ = e.name;
    // Explorer-style rename text: with extensions hidden the box edits only the visible base
    // name (the original extension is kept on commit); with extensions shown the full name is
    // visible and only the base part before the extension is pre-selected.
    rename_text_ = core::display_name(e.name, e.is_dir, show_extensions_);
    rename_target_is_dir_ = e.is_dir;
    size_t base_len = rename_text_.size();
    if (show_extensions_ && !e.is_dir) {
        const std::wstring ext = file_extension_with_dot(rename_text_);
        base_len = rename_text_.size() - ext.size();
    }
    rename_sel_len_ = base_len;
    rename_replace_ = !rename_text_.empty() && rename_sel_len_ > 0;
    rename_cursor_ = rename_text_.size();
    reset_caret_clock();
    search_focus_ = false;
    search_replace_ = false;
    path_edit_active_ = false;
    path_edit_replace_ = false;
    relayout();
    invalidate();
}

bool ExplorerApp::commit_rename()
{
    if (!rename_active_)
        return false;
    const std::wstring original = rename_original_;
    const std::wstring old_path = rename_path_;
    const bool was_dir = rename_target_is_dir_;
    std::wstring text = core::trim(rename_text_);
    rename_active_ = false;
    rename_item_ = -1;
    rename_path_.clear();
    rename_replace_ = false;
    rename_sel_len_ = 0;
    rename_cursor_ = 0;
    if (!text.empty() && !show_extensions_ && !was_dir) {
        // Extensions hidden: keep the original extension unless the user already typed it
        // (e.g. "Bay" -> "Bay.jpg", "Bay.jpg" stays "Bay.jpg").
        const std::wstring ext = file_extension_with_dot(original);
        if (!ext.empty() && !ends_with_ci(text, ext))
            text += ext;
    }
    if (text.empty() || text == original || old_path.empty()) {
        relayout();
        invalidate();
        return false;
    }
    const core::OpResult r = platform_.rename_item(old_path, text);
    if (r.ok) {
        pending_select_.clear();
        if (!r.path.empty())
            pending_select_.push_back(r.path);
        load_tab(active_);
        return true;
    }
    report_operation_error(L"Rename failed",
                           r.error.empty() ? L"The item could not be renamed." : r.error);
    relayout();
    invalidate();
    return false;
}

void ExplorerApp::cancel_rename()
{
    if (!rename_active_)
        return;
    rename_active_ = false;
    rename_item_ = -1;
    rename_path_.clear();
    rename_replace_ = false;
    rename_sel_len_ = 0;
    rename_cursor_ = 0;
    relayout();
    invalidate();
}

// ---- delete ----

void ExplorerApp::request_delete(bool permanent)
{
    if (tabs_.empty() || core::is_this_pc(tab().path) || core::is_recycle_bin_path(tab().path))
        return;
    const auto entries = selected_entries();
    std::vector<std::wstring> paths;
    for (const auto* e : entries) {
        if (!e->is_drive)
            paths.push_back(e->path);
    }
    if (paths.empty())
        return;
    close_menus();
    cancel_rename();
    path_edit_active_ = false;
    search_focus_ = false;
    // Production: Windows shows the single native Win11 IFileOperation confirmation dialog
    // (no in-app confirmation step/overlay).
    hover_ = Hit{};
    perform_delete(paths, permanent);
}

void ExplorerApp::perform_delete(const std::vector<std::wstring>& paths, bool permanent)
{
    const size_t count = paths.size();
    const core::OpResult r = platform_.delete_items(paths, permanent);
    if (r.cancelled) {
        set_notice(L"Delete canceled.");
    } else if (!r.ok) {
        report_operation_error(L"Delete failed",
                               r.error.empty() ? L"The selected items could not be deleted." : r.error);
        load_tab(active_);
    } else {
        const std::wstring items = count == 1 ? L"1 item" : std::to_wstring(count) + L" items";
        set_notice(permanent ? L"Permanently deleted " + items
                             : L"Moved " + items + L" to the Recycle Bin");
        pending_select_.clear();
        load_tab(active_);
    }
    relayout();
    invalidate();
}

// ---- clipboard / shell verbs ----

void ExplorerApp::copy_selection(bool cut)
{
    if (tabs_.empty() || core::is_this_pc(tab().path) || core::is_recycle_bin_path(tab().path))
        return;
    const auto entries = selected_entries();
    std::vector<std::wstring> paths;
    for (const auto* e : entries) {
        if (!e->is_drive)
            paths.push_back(e->path);
    }
    if (paths.empty())
        return;
    clipboard_paths_ = paths;
    clipboard_cut_ = cut;
    has_clipboard_ = true;
    platform_.set_clipboard_files(paths, cut);
    clipboard_seq_ = platform_.clipboard_sequence();
    const std::wstring items = paths.size() == 1 ? L"1 item" : std::to_wstring(paths.size()) + L" items";
    set_notice((cut ? L"Cut " : L"Copied ") + items);
    relayout();
}

std::wstring* ExplorerApp::active_edit_text_ptr()
{
    if (rename_active_)
        return &rename_text_;
    if (path_edit_active_)
        return &path_edit_text_;
    if (picker_mode_ != 0 && picker_field_focus_)
        return &picker_field_text_;
    if (search_focus_ && !tabs_.empty())
        return &tab().search;
    return nullptr;
}

bool* ExplorerApp::active_edit_replace_ptr()
{
    if (rename_active_)
        return &rename_replace_;
    if (path_edit_active_)
        return &path_edit_replace_;
    if (picker_mode_ != 0 && picker_field_focus_)
        return &picker_field_replace_;
    if (search_focus_ && !tabs_.empty())
        return &search_replace_;
    return nullptr;
}

bool ExplorerApp::active_edit_has_text() const
{
    if (rename_active_)
        return !rename_text_.empty();
    if (path_edit_active_)
        return !path_edit_text_.empty();
    if (picker_mode_ != 0 && picker_field_focus_)
        return !picker_field_text_.empty();
    if (search_focus_ && !tabs_.empty())
        return !tab().search.empty();
    return false;
}

bool ExplorerApp::active_edit_selection_active() const
{
    if (rename_active_)
        return rename_replace_ && rename_sel_len_ > 0 && !rename_text_.empty();
    if (path_edit_active_)
        return path_edit_replace_ && !path_edit_text_.empty();
    if (picker_mode_ != 0 && picker_field_focus_)
        return picker_field_replace_ && !picker_field_text_.empty();
    if (search_focus_ && !tabs_.empty())
        return search_replace_ && !tab().search.empty();
    return false;
}

bool ExplorerApp::edit_select_all()
{
    std::wstring* text = active_edit_text_ptr();
    bool* selected = active_edit_replace_ptr();
    if (!text || !selected || text->empty())
        return false;
    *selected = true;
    if (rename_active_) {
        rename_sel_len_ = rename_text_.size();
        rename_cursor_ = rename_text_.size();
    }
    reset_caret_clock();
    relayout();
    invalidate();
    return true;
}

bool ExplorerApp::edit_copy_or_cut(bool cut)
{
    std::wstring* text = active_edit_text_ptr();
    bool* selected = active_edit_replace_ptr();
    if (!text || !selected || !*selected || text->empty())
        return false;
    const bool rename_edit = rename_active_ && text == &rename_text_;
    if (rename_edit && rename_sel_len_ == 0)
        return false;
    const size_t sel_len = rename_edit ? std::min(rename_sel_len_, text->size()) : text->size();
    if (sel_len == 0)
        return false;
    const std::wstring payload = text->substr(0, sel_len);
    if (!platform_.set_clipboard_text(payload))
        return false;
    if (cut) {
        const bool was_search = search_focus_ && !rename_active_ && !path_edit_active_ &&
                                !(picker_mode_ != 0 && picker_field_focus_);
        if (rename_edit) {
            text->erase(0, sel_len);
            rename_sel_len_ = 0;
            rename_cursor_ = 0;
        } else {
            text->clear();
        }
        *selected = false;
        if (was_search && !tabs_.empty())
            apply_search_change();
        reset_caret_clock();
        relayout();
        invalidate();
    }
    return true;
}

bool ExplorerApp::paste_text_field(std::wstring& target, bool& replace_flag)
{
    std::wstring clip;
    if (!platform_.get_clipboard_text(clip))
        return false;
    const std::wstring clean = clean_single_line_text(clip);
    if (clean.empty())
        return false;
    if (replace_flag) {
        target.clear();
        replace_flag = false;
    }
    target += clean;
    return true;
}

bool ExplorerApp::paste_text_into_active_edit()
{
    if (rename_active_) {
        std::wstring clip;
        if (!platform_.get_clipboard_text(clip))
            return false;
        const std::wstring clean = clean_single_line_text(clip);
        if (clean.empty())
            return false;
        if (rename_replace_ && rename_sel_len_ > 0) {
            const size_t sel_len = std::min(rename_sel_len_, rename_text_.size());
            rename_text_.erase(0, sel_len);
            rename_text_.insert(0, clean);
            rename_replace_ = false;
            rename_sel_len_ = 0;
            rename_cursor_ = clean.size();
        } else {
            if (rename_cursor_ > rename_text_.size())
                rename_cursor_ = rename_text_.size();
            rename_text_.insert(rename_cursor_, clean);
            rename_cursor_ += clean.size();
        }
        reset_caret_clock();
        invalidate();
        return true;
    }
    if (path_edit_active_) {
        const bool pasted = paste_text_field(path_edit_text_, path_edit_replace_);
        reset_caret_clock();
        relayout();
        invalidate();
        return pasted;
    }
    if (picker_mode_ != 0 && picker_field_focus_) {
        const bool pasted = paste_text_field(picker_field_text_, picker_field_replace_);
        picker_field_edited_ = true;
        reset_caret_clock();
        invalidate();
        return pasted;
    }
    if (search_focus_ && !tabs_.empty()) {
        if (!paste_text_field(tab().search, search_replace_))
            return false;
        tab().scroll_y = 0;
        reset_caret_clock();
        invalidate();
        return true;
    }
    return false;
}

void ExplorerApp::paste_clipboard()
{
    if (tabs_.empty() || core::is_this_pc(tab().path) || core::is_recycle_bin_path(tab().path))
        return;
    std::vector<std::wstring> paths;
    bool cut = false;
    const uint32_t seq = platform_.clipboard_sequence();
    if (has_clipboard_ && !clipboard_paths_.empty() && seq == clipboard_seq_) {
        paths = clipboard_paths_;
        cut = clipboard_cut_;
    } else {
        // Clipboard changed outside the app (or cache empty): drop the stale internal cache and
        // read the live OS clipboard so the real current content is pasted.
        clipboard_paths_.clear();
        clipboard_cut_ = false;
        has_clipboard_ = false;
        if (!platform_.get_clipboard_files(paths, cut) || paths.empty()) {
            set_notice(L"There is nothing to paste.");
            return;
        }
        clipboard_paths_ = paths;
        clipboard_cut_ = cut;
        has_clipboard_ = true;
        clipboard_seq_ = platform_.clipboard_sequence();
    }
    const core::OpResult r = platform_.copy_items(paths, tab().path, cut);
    if (!r.ok) {
        report_operation_error(cut ? L"Move failed" : L"Paste failed",
                               r.error.empty() ? L"Could not paste the items." : r.error);
        return;
    }
    const size_t count = paths.size();
    const std::wstring items = count == 1 ? L"1 item" : std::to_wstring(count) + L" items";
    if (cut) {
        clipboard_paths_.clear();
        clipboard_cut_ = false;
        has_clipboard_ = false;
        platform_.set_clipboard_files({}, false);
        set_notice(L"Moved " + items);
    } else {
        set_notice(L"Pasted " + items);
    }
    pending_select_.clear();
    load_tab(active_);
}

void ExplorerApp::open_with_selected()
{
    const auto entries = selected_entries();
    if (entries.size() == 1 && !entries[0]->is_dir)
        platform_.open_with(entries[0]->path);
}

void ExplorerApp::properties_selected()
{
    if (!tabs_.empty() && core::is_recycle_bin_path(tab().path)) {
        set_notice(L"Properties are not available for Recycle Bin items.");
        return;
    }
    const auto entries = selected_entries();
    if (!entries.empty()) {
        platform_.show_properties(entries[0]->path);
    } else if (!tabs_.empty() && !core::is_this_pc(tab().path)) {
        platform_.show_properties(tab().path);
    }
}

void ExplorerApp::show_in_explorer_selected()
{
    if (tabs_.empty())
        return;
    const auto entries = selected_entries();
    if (!entries.empty())
        platform_.show_in_explorer(entries[0]->path);
    else
        platform_.show_in_explorer(tab().path);
}

void ExplorerApp::set_background_selected()
{
    const auto entries = selected_entries();
    if (entries.size() != 1 || !entries[0]->is_image)
        return;
    const core::OpResult r = platform_.set_as_background(entries[0]->path);
    if (r.ok)
        set_notice(L"Desktop background updated.");
    else
        report_operation_error(L"Background change failed",
                               r.error.empty() ? L"Could not set the desktop background." : r.error);
}

void ExplorerApp::rotate_selected(bool left)
{
    const auto entries = selected_entries();
    if (entries.size() != 1 || !entries[0]->is_image)
        return;
    const std::wstring path = entries[0]->path;
    const core::OpResult r = platform_.rotate_image(path, left);
    if (!r.ok) {
        report_operation_error(L"Rotate failed",
                               r.error.empty() ? L"Could not rotate the image." : r.error);
        return;
    }
    clear_thumb_cache();
    thumb_pending_.clear();
    set_notice(left ? L"Rotated left." : L"Rotated right.");
    pending_select_.clear();
    pending_select_.push_back(path);
    load_tab(active_);
}

// ---- new items ----

void ExplorerApp::cmd_new_folder()
{
    if (core::is_this_pc(tab().path) || core::is_recycle_bin_path(tab().path)) {
        set_notice(L"Items cannot be created here.", true);
        return;
    }
    const std::wstring name = core::default_new_folder_name(current_names());
    const core::OpResult r = platform_.create_folder(tab().path, name);
    if (r.ok) {
        pending_select_.clear();
        pending_select_.push_back(r.path);
        pending_new_rename_path_ = r.path;
        load_tab(active_);
    } else {
        report_operation_error(L"New folder failed",
                               r.error.empty() ? L"Could not create the folder." : r.error);
    }
}

void ExplorerApp::cmd_new_text()
{
    if (core::is_this_pc(tab().path) || core::is_recycle_bin_path(tab().path)) {
        set_notice(L"Items cannot be created here.", true);
        return;
    }
    const std::wstring name = core::default_new_text_name(current_names());
    const core::OpResult r = platform_.create_text_file(tab().path, name);
    if (r.ok) {
        pending_select_.clear();
        pending_select_.push_back(r.path);
        pending_new_rename_path_ = r.path;
        load_tab(active_);
    } else {
        report_operation_error(L"New document failed",
                               r.error.empty() ? L"Could not create the document." : r.error);
    }
}

void ExplorerApp::cmd_new_bitmap()
{
    if (core::is_this_pc(tab().path) || core::is_recycle_bin_path(tab().path)) {
        set_notice(L"Items cannot be created here.", true);
        return;
    }
    const std::wstring name = core::default_new_bitmap_name(current_names());
    const core::OpResult r = platform_.create_bitmap_file(tab().path, name);
    if (r.ok) {
        pending_select_.clear();
        pending_select_.push_back(r.path);
        pending_new_rename_path_ = r.path;
        load_tab(active_);
    } else {
        report_operation_error(L"New image failed",
                               r.error.empty() ? L"Could not create the image." : r.error);
    }
}

void ExplorerApp::cmd_new_shortcut()
{
    if (core::is_this_pc(tab().path) || core::is_recycle_bin_path(tab().path)) {
        set_notice(L"Items cannot be created here.", true);
        return;
    }
    std::wstring target = tab().path;
    const auto entries = selected_entries();
    if (!entries.empty())
        target = entries[0]->path;
    const std::wstring name = core::default_new_shortcut_name(current_names(), target);
    const core::OpResult r = platform_.create_shortcut(tab().path, target, name);
    if (r.ok) {
        pending_select_.clear();
        pending_select_.push_back(r.path);
        load_tab(active_);
    } else {
        report_operation_error(L"New shortcut failed",
                               r.error.empty() ? L"Could not create the shortcut." : r.error);
    }
}

void ExplorerApp::cmd_new_zip_folder()
{
    if (core::is_this_pc(tab().path) || core::is_recycle_bin_path(tab().path)) {
        set_notice(L"Items cannot be created here.", true);
        return;
    }
    const std::wstring name = core::unique_child_name(current_names(), L"New Compressed (zipped) Folder", L".zip");
    const core::OpResult r = platform_.create_zip_file(tab().path, name);
    if (r.ok) {
        pending_select_.clear();
        pending_select_.push_back(r.path);
        pending_new_rename_path_ = r.path;
        load_tab(active_);
    } else {
        report_operation_error(L"New compressed folder failed",
                               r.error.empty() ? L"Could not create the compressed folder." : r.error);
    }
}

void ExplorerApp::cmd_compress_selected()
{
    if (tabs_.empty() || core::is_this_pc(tab().path))
        return;
    const auto entries = selected_entries();
    std::vector<std::wstring> paths;
    for (const auto* e : entries) {
        if (!e->is_drive)
            paths.push_back(e->path);
    }
    if (paths.empty()) {
        set_notice(L"Select the items to compress.", true);
        return;
    }
    std::wstring base = L"Archive";
    if (paths.size() == 1)
        base = core::strip_extension(core::file_name(paths[0]));
    const std::wstring zip_name = core::unique_child_name(current_names(), base, L".zip");
    const core::OpResult r = platform_.compress_to_zip(paths, tab().path, zip_name);
    if (r.ok) {
        const std::wstring items = paths.size() == 1 ? L"1 item" : std::to_wstring(paths.size()) + L" items";
        set_notice(L"Compressed " + items + L" to " + zip_name);
        pending_select_.clear();
        pending_select_.push_back(r.path);
        load_tab(active_);
    } else {
        report_operation_error(L"Compress failed",
                               r.error.empty() ? L"Could not create the ZIP archive." : r.error);
    }
}

void ExplorerApp::cmd_extract_selected()
{
    if (tabs_.empty() || core::is_this_pc(tab().path))
        return;
    const auto entries = selected_entries();
    if (entries.size() != 1 || entries[0]->is_dir || !core::is_archive_file(entries[0]->name))
        return;
    const std::wstring zip_path = entries[0]->path;
    std::wstring base = core::strip_extension(entries[0]->name);
    if (base.empty())
        base = L"Extracted";
    const std::wstring dest_name = core::unique_child_name(current_names(), base, L"");
    const std::wstring dest = core::join_path(tab().path, dest_name);
    const core::OpResult r = platform_.extract_archive(zip_path, dest);
    if (r.ok) {
        set_notice(L"Extracted to " + dest_name);
        pending_select_.clear();
        pending_select_.push_back(r.path);
        load_tab(active_);
    } else {
        report_operation_error(L"Extract failed",
                               r.error.empty() ? L"Could not extract the archive." : r.error);
    }
}

void ExplorerApp::cmd_extract_here()
{
    if (tabs_.empty() || core::is_this_pc(tab().path))
        return;
    const auto entries = selected_entries();
    if (entries.size() != 1 || entries[0]->is_dir || !core::is_archive_file(entries[0]->name))
        return;
    const core::OpResult r = platform_.extract_archive(entries[0]->path, tab().path);
    if (r.ok) {
        set_notice(L"Extracted to the current folder.");
        pending_select_.clear();
        load_tab(active_);
    } else {
        report_operation_error(L"Extract failed",
                               r.error.empty() ? L"Could not extract the archive." : r.error);
    }
}

void ExplorerApp::cmd_edit_notepad()
{
    const auto entries = selected_entries();
    if (entries.size() != 1 || entries[0]->is_dir)
        return;
    platform_.open_in_notepad(entries[0]->path);
}

void ExplorerApp::cmd_send_to(core::KnownFolder folder)
{
    if (tabs_.empty())
        return;
    std::vector<std::wstring> paths;
    for (const auto* e : selected_entries()) {
        if (!e->is_drive)
            paths.push_back(e->path);
    }
    if (paths.empty())
        return;
    const bool desktop = folder == core::KnownFolder::Desktop;
    const wchar_t* label = desktop ? L"Desktop" : L"Documents";
    const std::wstring dest = platform_.known_folder(folder);
    if (dest.empty()) {
        report_operation_error(L"Send to failed", L"Could not find the destination folder.");
        return;
    }
    const core::OpResult r = platform_.copy_items(paths, dest, false);
    if (r.ok) {
        const std::wstring items = paths.size() == 1 ? L"1 item" : std::to_wstring(paths.size()) + L" items";
        set_notice(L"Sent " + items + L" to " + label + L".");
    } else {
        report_operation_error(L"Send to failed",
                               r.error.empty() ? L"Could not send the items." : r.error);
    }
}

void ExplorerApp::release_shell_context()
{
    shell_menu_active_ = false;
    shell_menu_paths_.clear();
    shell_menu_folder_.clear();
    last_shell_prefetch_key_.clear();
    shell_prefetch_dirty_ = true;
    std::vector<core::ShellMenuEntry>().swap(shell_entries_);
    platform_.release_shell_context_menu();
}

void ExplorerApp::prewarm_shell_context()
{
    user_interacted_ = true;
    schedule_shell_context_prefetch(true);
}

void ExplorerApp::suspend_shell_context()
{
    if (usage_scanning_)
        cancel_usage_scan();
    if (shell_menu_active_ || !menus_.empty())
        return;
    release_shell_context();
    platform_.suspend_shell_context_menu();
}

void ExplorerApp::refresh_usage_drives()
{
    std::vector<std::wstring> drives;
    if (!tabs_.empty()) {
        for (const core::FileEntry& e : tab().entries) {
            if (!e.is_drive || e.path.empty())
                continue;
            std::wstring p = e.path;
            if (p.size() == 2 && p[1] == L':')
                p += L'\\';
            bool dup = false;
            for (const auto& d : drives)
                if (core::iequals(d, p)) { dup = true; break; }
            if (!dup)
                drives.push_back(p);
        }
    }
    if (drives.empty())
        drives.push_back(L"C:\\");
    usage_drives_ = std::move(drives);
    if (usage_drive_index_ < 0 || usage_drive_index_ >= static_cast<int>(usage_drives_.size()))
        usage_drive_index_ = 0;
}

void ExplorerApp::sync_usage_visibility()
{
    const bool visible_now = !tabs_.empty() && picker_mode_ == 0 && core::is_this_pc(tab().path);
    if (!visible_now || !usage_open_) {
        if (usage_scanning_)
            cancel_usage_scan();
        return;
    }
    if (!usage_has_result_ && !usage_scanning_)
        start_usage_scan();
}

void ExplorerApp::start_usage_scan()
{
    refresh_usage_drives();
    const std::wstring root = usage_drives_.empty()
                                  ? L"C:\\"
                                  : usage_drives_[static_cast<size_t>(usage_drive_index_)];
    usage_current_root_ = root;
    // Session cache per drive: revisiting a drive (C -> D -> E -> F -> C) shows the completed
    // result instantly and keeps the worker off; Rescan explicitly invalidates one drive.
    auto cit = usage_cache_.find(root);
    if (cit != usage_cache_.end() && cit->second) {
        if (usage_scanning_)
            cancel_usage_scan();
        usage_tree_ = cit->second;
        usage_has_result_ = true;
        usage_entries_ = usage_tree_->entries;
        usage_bytes_ = usage_tree_->total_bytes;
        usage_scanning_ = false;
        relayout();
        invalidate();
        return;
    }
    usage_tree_.reset();
    usage_cells_.clear();
    usage_cell_rects_.clear();
    usage_has_result_ = false;
    usage_entries_ = 0;
    usage_bytes_ = 0;
    usage_scanning_ = true;
    const uint64_t gen = ++usage_gen_;
    platform_.start_disk_usage_scan(
        root, gen,
        [this, gen](uint64_t entries, uint64_t bytes) {
            if (gen != usage_gen_ || !usage_scanning_)
                return;
            usage_entries_ = entries;
            usage_bytes_ = bytes;
            invalidate();
        },
        [this, gen](core::DiskUsageTree tree) {
            if (gen != usage_gen_)
                return;
            usage_scanning_ = false;
            if (tree.ok && !tree.cancelled) {
                auto shared = std::make_shared<core::DiskUsageTree>(std::move(tree));
                usage_tree_ = shared;
                usage_has_result_ = true;
                usage_entries_ = shared->entries;
                usage_bytes_ = shared->total_bytes;
                usage_cache_[shared->root] = shared;
                while (usage_cache_.size() > 4)
                    usage_cache_.erase(usage_cache_.begin());
            } else {
                usage_tree_.reset();
                usage_has_result_ = false;
            }
            relayout();
            invalidate();
        });
}

void ExplorerApp::cancel_usage_scan()
{
    if (!usage_scanning_)
        return;
    ++usage_gen_;
    usage_scanning_ = false;
    platform_.cancel_disk_usage_scan();
    invalidate();
}

void ExplorerApp::toggle_usage_drawer()
{
    usage_open_ = !usage_open_;
    usage_drag_active_ = false;
    if (usage_open_) {
        // Reopen uses the cached result for this drive when available; otherwise starts once.
        refresh_usage_drives();
        const std::wstring root = usage_drives_.empty()
                                      ? L"C:\\"
                                      : usage_drives_[static_cast<size_t>(usage_drive_index_)];
        usage_current_root_ = root;
        auto cit = usage_cache_.find(root);
        if (cit != usage_cache_.end() && cit->second) {
            usage_tree_ = cit->second;
            usage_has_result_ = true;
            usage_entries_ = usage_tree_->entries;
            usage_bytes_ = usage_tree_->total_bytes;
        } else if (!usage_scanning_) {
            usage_has_result_ = false;
            start_usage_scan();
        }
    } else {
        // Collapsed = worker off. Keep completed cache entries (no reads happen while hidden).
        if (usage_scanning_)
            cancel_usage_scan();
        usage_tree_.reset();
        usage_has_result_ = false;
        usage_cells_.clear();
        usage_cell_rects_.clear();
    }
    platform_.save_settings(current_settings());
    relayout();
    invalidate();
}

void ExplorerApp::toggle_usage_legend()
{
    usage_legend_open_ = !usage_legend_open_;
    relayout();
    invalidate();
}

void ExplorerApp::toggle_usage_legend_mode()
{
    usage_legend_mode_ = (usage_legend_mode_ + 1) % 3;
    invalidate();
}

void ExplorerApp::cycle_usage_drive()
{
    refresh_usage_drives();
    if (usage_drives_.size() <= 1)
        return;
    usage_drive_index_ = (usage_drive_index_ + 1) % static_cast<int>(usage_drives_.size());
    if (usage_scanning_)
        cancel_usage_scan();
    usage_tree_.reset();
    usage_has_result_ = false;
    usage_cells_.clear();
    usage_cell_rects_.clear();
    relayout();
    if (usage_open_)
        start_usage_scan();
    invalidate();
}

void ExplorerApp::rescan_usage()
{
    refresh_usage_drives();
    const std::wstring root = usage_drives_.empty()
                                  ? L"C:\\"
                                  : usage_drives_[static_cast<size_t>(usage_drive_index_)];
    usage_cache_.erase(root);
    if (usage_scanning_)
        cancel_usage_scan();
    usage_tree_.reset();
    usage_has_result_ = false;
    usage_cells_.clear();
    usage_cell_rects_.clear();
    usage_entries_ = 0;
    usage_bytes_ = 0;
    relayout();
    if (usage_open_)
        start_usage_scan();
    invalidate();
}

void ExplorerApp::layout_usage_cells()
{
    layout_.usage_cell_rects.clear();
    usage_cells_.clear();
    usage_cell_rects_.clear();
    if (!usage_open_ || !usage_visible_ || !usage_has_result_ || !usage_tree_ ||
        layout_.usage_body.right <= layout_.usage_body.left ||
        layout_.usage_body.bottom <= layout_.usage_body.top)
        return;
    const int bw = std::max(1, static_cast<int>(layout_.usage_body.right - layout_.usage_body.left));
    const int bh = std::max(1, static_cast<int>(layout_.usage_body.bottom - layout_.usage_body.top));
    usage_cells_ = core::treemap_layout(*usage_tree_, bw, bh, 240);
    usage_cell_rects_.reserve(usage_cells_.size());
    for (const core::TreemapCell& cell : usage_cells_) {
        RECT r{ layout_.usage_body.left + cell.left, layout_.usage_body.top + cell.top,
                layout_.usage_body.left + cell.right, layout_.usage_body.top + cell.bottom };
        usage_cell_rects_.push_back(r);
        layout_.usage_cell_rects.push_back(r);
    }
}

void ExplorerApp::schedule_shell_context_prefetch(bool force)
{
    // Lazy pre-warm: never spawn the shell-menu helper on launch/settled paint alone; wait for
    // a real pointer/keyboard interaction so an idle window keeps zero helper RAM.
    if (!user_interacted_)
        return;
    if (!force && !shell_prefetch_dirty_)
        return;  // hover/async repaint: selection/folder unchanged, skip key-string rebuild
    if (tabs_.empty() || picker_mode_ != 0 || !menus_.empty() || settings_active_ ||
        folder_options_active_ || columns_dialog_active_ || rename_active_ || path_edit_active_)
        return;
    const TabState& t = tab();
    if (t.loading && !force)
        return;
    shell_prefetch_dirty_ = false;
    std::vector<std::wstring> paths;
    for (const auto* e : selected_entries()) {
        if (e && !e->is_drive)
            paths.push_back(e->path);
    }
    const std::wstring folder = core::is_this_pc(t.path) ? std::wstring() : t.path;
    if (paths.empty() && folder.empty())
        return;
    std::wstring key = L"sel|" + core::to_lower(folder) + L"|";
    for (const auto& p : paths) {
        key += core::to_lower(p);
        key += L";";
    }
    if (key == last_shell_prefetch_key_)
        return;
    last_shell_prefetch_key_ = key;
    const bool include_icons = !context_menu_modern_;
    // Never spawn/enumerate the shell context-menu helper synchronously with a hover frame:
    // even the first pre-warm waits for a short dwell so mouse sweeps stay smooth.
    const int delay_ms = first_shell_prefetch_ ? 350 : 180;
    first_shell_prefetch_ = false;
    platform_.prefetch_shell_context_menu(paths, folder, delay_ms, include_icons);
}

void ExplorerApp::schedule_hover_context_prefetch(const Hit& h)
{
    if (tabs_.empty() || picker_mode_ != 0 || !menus_.empty() || settings_active_ ||
        folder_options_active_ || columns_dialog_active_ || rename_active_ || path_edit_active_) {
        if (!last_hover_prefetch_key_.empty()) {
            last_hover_prefetch_key_.clear();
            platform_.cancel_pending_shell_context_prefetch();
        }
        return;
    }
    const TabState& t = tab();
    if (t.loading || t.entries_dirty || t.search_loading) {
        if (!last_hover_prefetch_key_.empty()) {
            last_hover_prefetch_key_.clear();
            platform_.cancel_pending_shell_context_prefetch();
        }
        return;
    }
    const std::wstring folder = core::is_this_pc(t.path) ? std::wstring() : t.path;
    std::vector<std::wstring> paths;
    std::wstring key;
    if (h.kind == Hit::Kind::Item && h.index >= 0 &&
        static_cast<size_t>(h.index) < t.arrangement.items.size()) {
        const int idx = t.arrangement.items[static_cast<size_t>(h.index)].index;
        if (idx >= 0 && static_cast<size_t>(idx) < t.entries.size()) {
            const core::FileEntry& e = t.entries[static_cast<size_t>(idx)];
            if (e.is_drive || core::is_this_pc(e.path))
                return;
            paths.push_back(e.path);
            key = L"hover|" + core::to_lower(folder) + L"|" + core::to_lower(e.path);
        }
    } else if (h.kind == Hit::Kind::None && folder.empty() == false) {
        key = L"hover-bg|" + core::to_lower(folder);
    }
    if (key.empty()) {
        if (!last_hover_prefetch_key_.empty()) {
            last_hover_prefetch_key_.clear();
            platform_.cancel_pending_shell_context_prefetch();
        }
        return;
    }
    if (key == last_hover_prefetch_key_)
        return;
    last_hover_prefetch_key_ = key;
    // Long stationary-hover debounce: moving the pointer across rows cancels/reschedules the
    // request before it fires, so hover never spawns/enumerates the shell helper continuously
    // (the old 90 ms hover window caused real-mouse stutter on shell-heavy files like MP3s).
    constexpr int kHoverContextPrefetchDelayMs = 600;
    platform_.prefetch_shell_context_menu(paths, folder, kHoverContextPrefetchDelayMs,
                                          !context_menu_modern_);
}

void ExplorerApp::refresh_shell_context_menu(bool force_classic)
{
    release_shell_context();
    if (tabs_.empty())
        return;
    for (const auto* e : selected_entries()) {
        if (!e->is_drive)
            shell_menu_paths_.push_back(e->path);
    }
    shell_menu_folder_ = core::is_this_pc(tab().path) ? std::wstring() : tab().path;
    std::vector<core::ShellMenuEntry> entries;
    const bool include_icons = !context_menu_modern_ || force_classic;
    if (!platform_.enumerate_shell_context_menu(shell_menu_paths_, shell_menu_folder_, entries,
                                                include_icons))
        return;
    bool has_item = false;
    for (const auto& e : entries) {
        if (!e.separator) {
            has_item = true;
            break;
        }
    }
    if (!has_item)
        return;
    shell_entries_ = std::move(entries);
    shell_menu_active_ = true;
}

int ExplorerApp::known_folder_kind_for_path(const std::wstring& path) const
{
    if (path.empty())
        return -1;
    const std::wstring norm = core::normalize_path_lexical(core::trim(path));
    for (int i = 0; i < static_cast<int>(core::KnownFolder::Count); ++i) {
        const std::wstring kf =
            core::normalize_path_lexical(platform_.known_folder(static_cast<core::KnownFolder>(i)));
        if (!kf.empty() && core::iequals(kf, norm))
            return i;
    }
    return -1;
}

bool ExplorerApp::quick_path_available(const std::wstring& path, const std::wstring& onedrive) const
{
    if (known_folder_kind_for_path(path) >= 0)
        return true;
    if (platform_.dir_exists(path) || platform_.file_exists(path))
        return true;
    // Keep cloud/OneDrive placeholders even while not hydrated/offline.
    return !onedrive.empty() && core::path_under_folder(path, onedrive);
}

bool ExplorerApp::quick_default_removed(int folder_kind) const
{
    return std::find(removed_defaults_.begin(), removed_defaults_.end(), folder_kind) !=
           removed_defaults_.end();
}

bool ExplorerApp::sanitize_quick_model()
{
    const std::wstring onedrive = platform_.onedrive_folder();
    const int kinds = static_cast<int>(core::KnownFolder::Count);
    std::vector<std::wstring> next;
    bool changed = false;
    for (const auto& raw : pinned_) {
        const std::wstring norm = core::normalize_path_lexical(core::trim(raw));
        if (norm.empty() || core::is_this_pc(norm)) {
            changed = true;
            continue;
        }
        if (!quick_path_available(norm, onedrive)) {
            changed = true;
            continue;
        }
        if (std::any_of(next.begin(), next.end(),
                        [&](const std::wstring& q) { return core::iequals(q, norm); })) {
            changed = true;
            continue;
        }
        next.push_back(norm);
        if (norm != raw)
            changed = true;
    }
    if (next.size() > 24) {
        next.resize(24);
        changed = true;
    }
    pinned_ = std::move(next);

    std::vector<int> removed;
    for (int k : removed_defaults_) {
        if (k < 0 || k >= kinds)
            continue;
        if (std::find(removed.begin(), removed.end(), k) != removed.end())
            continue;
        removed.push_back(k);
    }
    std::sort(removed.begin(), removed.end());
    // Pinned (visible) defaults win over a stale removed entry; defaults that are neither
    // visible nor listed as removed are remembered as removed (never silently resurrected).
    for (int k = 0; k < kinds; ++k) {
        const std::wstring kf =
            core::normalize_path_lexical(platform_.known_folder(static_cast<core::KnownFolder>(k)));
        const bool visible =
            !kf.empty() && std::any_of(pinned_.begin(), pinned_.end(),
                                       [&](const std::wstring& q) { return core::iequals(q, kf); });
        if (visible) {
            removed.erase(std::remove(removed.begin(), removed.end(), k), removed.end());
        } else if (std::find(removed.begin(), removed.end(), k) == removed.end()) {
            removed.push_back(k);
        }
    }
    std::sort(removed.begin(), removed.end());
    if (removed != removed_defaults_)
        changed = true;
    removed_defaults_ = std::move(removed);
    return changed;
}

void ExplorerApp::persist_settings()
{
    if (picker_mode_ == 0) {
        platform_.save_settings(current_settings());
        return;
    }
    // The compact picker shares Quick access pins and the sidebar width with the main window,
    // without overwriting the main window's tabs/columns/view prefs.
    core::Settings s = platform_.load_settings();
    s.nav_pane_width = nav_width_;
    s.pinned = pinned_;
    s.quick_removed_defaults = removed_defaults_;
    s.quick_model = true;
    core::settings_clamp(s);
    platform_.save_settings(s);
}

void ExplorerApp::add_pinned_path(const std::wstring& path)
{
    if (path.empty() || core::is_this_pc(path))
        return;
    const std::wstring norm = core::normalize_path_lexical(core::trim(path));
    if (norm.empty())
        return;
    for (const auto& p : pinned_) {
        if (core::iequals(p, norm))
            return;
    }
    const int kind = known_folder_kind_for_path(norm);
    if (kind >= 0) {
        removed_defaults_.erase(std::remove(removed_defaults_.begin(), removed_defaults_.end(), kind),
                                removed_defaults_.end());
    }
    // Right-click "Pin to Quick access" appends at the end of the user's Quick access order.
    pinned_.push_back(norm);
    if (pinned_.size() > 24)
        pinned_.resize(24);
    persist_settings();
    relayout();
    invalidate();
}

void ExplorerApp::unpin_path(const std::wstring& path)
{
    if (path.empty())
        return;
    const std::wstring norm = core::normalize_path_lexical(core::trim(path));
    const size_t before = pinned_.size();
    pinned_.erase(std::remove_if(pinned_.begin(), pinned_.end(),
                                 [&](const std::wstring& p) { return core::iequals(p, norm); }),
                  pinned_.end());
    if (pinned_.size() == before)
        return;
    const int kind = known_folder_kind_for_path(norm);
    if (kind >= 0 && std::find(removed_defaults_.begin(), removed_defaults_.end(), kind) ==
                         removed_defaults_.end()) {
        removed_defaults_.push_back(kind);
        std::sort(removed_defaults_.begin(), removed_defaults_.end());
    }
    persist_settings();
    relayout();
    invalidate();
    set_notice(L"Unpinned from Quick access.");
}

int ExplorerApp::restore_quick_access_defaults()
{
    const int kinds = static_cast<int>(core::KnownFolder::Count);
    std::vector<std::wstring> missing;
    for (int k = 0; k < kinds; ++k) {
        const std::wstring kf = platform_.known_folder(static_cast<core::KnownFolder>(k));
        if (kf.empty())
            continue;
        const bool present = std::any_of(pinned_.begin(), pinned_.end(),
                                         [&](const std::wstring& q) { return core::iequals(q, kf); });
        if (!present)
            missing.push_back(core::normalize_path_lexical(kf));
    }
    if (missing.empty()) {
        set_notice(L"Quick access defaults are already shown.");
        return 0;
    }
    // Restore in default order (Desktop..Videos) ahead of the default block / pinned items.
    size_t insert_at = pinned_.size();
    for (size_t i = 0; i < pinned_.size(); ++i) {
        if (known_folder_kind_for_path(pinned_[i]) >= 0) {
            insert_at = i;
            break;
        }
    }
    for (size_t i = 0; i < missing.size(); ++i)
        pinned_.insert(pinned_.begin() + static_cast<long long>(insert_at + i), missing[i]);
    if (pinned_.size() > 24)
        pinned_.resize(24);
    // Every default is present again after restoring, so the removed list is empty.
    removed_defaults_.clear();
    persist_settings();
    relayout();
    invalidate();
    set_notice(L"Restored Quick access defaults.");
    return static_cast<int>(missing.size());
}

int ExplorerApp::pin_paths(const std::vector<std::wstring>& paths, int drop_index)
{
    const std::wstring onedrive = platform_.onedrive_folder();
    std::vector<std::wstring> next;
    bool changed = false;
    // Prune pins whose local path disappeared (known folders and cloud roots are preserved).
    for (const auto& p : pinned_) {
        const std::wstring norm = core::normalize_path_lexical(core::trim(p));
        if (norm.empty() || core::is_this_pc(norm)) {
            changed = true;
            continue;
        }
        if (!quick_path_available(norm, onedrive)) {
            changed = true;
            continue;
        }
        if (std::any_of(next.begin(), next.end(), [&](const std::wstring& q) { return core::iequals(q, norm); })) {
            changed = true;
            continue;
        }
        next.push_back(norm);
        if (norm != p)
            changed = true;
    }
    std::vector<std::wstring> added;
    for (const auto& raw : paths) {
        std::wstring p = core::normalize_path_lexical(core::trim(raw));
        if (p.empty() || core::is_this_pc(p))
            continue;
        if (std::any_of(next.begin(), next.end(),
                        [&](const std::wstring& q) { return core::iequals(q, p); }))
            continue;
        if (std::any_of(added.begin(), added.end(),
                        [&](const std::wstring& q) { return core::iequals(q, p); }))
            continue;
        added.push_back(std::move(p));
    }
    const int added_count = static_cast<int>(added.size());
    if (!added.empty()) {
        size_t at = drop_index < 0 ? next.size()
                                   : static_cast<size_t>(std::clamp(drop_index, 0,
                                                                    static_cast<int>(next.size())));
        for (size_t i = 0; i < added.size(); ++i) {
            next.insert(next.begin() + static_cast<long long>(at + i), added[i]);
            const int kind = known_folder_kind_for_path(added[i]);
            if (kind >= 0) {
                removed_defaults_.erase(
                    std::remove(removed_defaults_.begin(), removed_defaults_.end(), kind),
                    removed_defaults_.end());
            }
        }
        changed = true;
    }
    if (next.size() > 24) {
        next.resize(24);
        changed = true;
    }
    if (changed) {
        pinned_ = std::move(next);
        persist_settings();
        relayout();
        invalidate();
    }
    if (added_count > 0) {
        set_notice(added_count == 1
                       ? std::wstring(L"Pinned to Quick access.")
                       : L"Pinned " + std::to_wstring(added_count) + L" items to Quick access.");
    } else if (!paths.empty()) {
        set_notice(L"Already pinned to Quick access.");
    }
    return added_count;
}

int ExplorerApp::quick_drop_index_for_y(int y, const std::wstring& exclude_path, int* out_line_y) const
{
    // Visible Quick access rows are the single source for the insertion slot (defaults + pins).
    std::vector<const NavRow*> rows;
    for (const auto& row : layout_.nav_rows) {
        if (row.kind != NavRow::Kind::Quick)
            continue;
        if (!exclude_path.empty() && core::iequals(row.path, exclude_path))
            continue;
        rows.push_back(&row);
    }
    int slot = 0;
    for (const NavRow* row : rows) {
        const int mid = (row->rect.top + row->rect.bottom) / 2;
        if (y >= mid)
            ++slot;
    }
    if (out_line_y) {
        if (rows.empty()) {
            int top = layout_.content_top + S(kNavTop);
            for (const auto& row : layout_.nav_rows) {
                if (row.kind == NavRow::Kind::Quick) {
                    top = row.rect.top;
                    break;
                }
            }
            *out_line_y = top;
        } else if (slot <= 0) {
            *out_line_y = rows.front()->rect.top;
        } else {
            *out_line_y = rows[static_cast<size_t>(slot - 1)]->rect.bottom;
        }
    }
    return slot;
}

bool ExplorerApp::nav_recycle_row_at(int x, int y) const
{
    if (tabs_.empty() || !show_nav_pane_ || picker_mode_ != 0)
        return false;
    const RECT nav = layout_.nav_pane;
    if (x < nav.left || x >= nav.right || y < nav.top || y >= nav.bottom)
        return false;
    for (const auto& row : layout_.nav_rows) {
        if (row.kind != NavRow::Kind::Recycle)
            continue;
        return x >= row.rect.left && x < row.rect.right && y >= row.rect.top && y < row.rect.bottom;
    }
    return false;
}

bool ExplorerApp::drop_target_is_recycle_at(int x, int y) const
{
    if (nav_recycle_row_at(x, y))
        return true;
    if (tabs_.empty() || picker_mode_ != 0)
        return false;
    if (!core::is_recycle_bin_path(tab().path))
        return false;
    const RECT vp = layout_.content_viewport;
    if (x < vp.left || x >= vp.right || y < vp.top || y >= vp.bottom)
        return false;
    const RECT hdr = layout_.details_header;
    if (hdr.right > hdr.left && hdr.bottom > hdr.top && x >= hdr.left && x < hdr.right &&
        y >= hdr.top && y < hdr.bottom)
        return false;
    return true;
}

ExplorerApp::NavDropMode ExplorerApp::nav_drop_target_at(int x, int y,
                                                        std::wstring* folder) const
{
    if (tabs_.empty() || !show_nav_pane_ || picker_mode_ != 0)
        return NavDropMode::None;
    const RECT nav = layout_.nav_pane;
    if (x < nav.left || x >= nav.right || y < nav.top || y >= nav.bottom)
        return NavDropMode::None;
    if (nav_recycle_row_at(x, y))
        return NavDropMode::None;  // Recycle Bin is handled before this helper.
    const NavRow* hit = nullptr;
    for (const auto& row : layout_.nav_rows) {
        if (x >= row.rect.left && x < row.rect.right && y >= row.rect.top && y < row.rect.bottom) {
            hit = &row;
            break;
        }
    }
    if (hit) {
        const bool quick = hit->kind == NavRow::Kind::Quick;
        const int edge = std::max(S(3), S(5));
        const int top_dist = y - static_cast<int>(hit->rect.top);
        const int bottom_dist = static_cast<int>(hit->rect.bottom) - 1 - y;
        if (quick && (top_dist <= edge || bottom_dist <= edge))
            return NavDropMode::Pin;
        const bool virtual_path = hit->path.size() >= 2 && hit->path[0] == L':' && hit->path[1] == L':';
        const bool folder_row = !hit->path.empty() && !core::is_this_pc(hit->path) && !virtual_path &&
                                !core::is_recycle_bin_path(hit->path) && !(quick && hit->is_file);
        if (folder_row) {
            if (folder)
                *folder = hit->path;
            return NavDropMode::Folder;
        }
        if (quick)
            return NavDropMode::Pin;  // Pinned file row: keep pin/drop-edge behavior.
        return NavDropMode::None;
    }
    return NavDropMode::Pin;  // Gap between rows/empty pane area: insertion slot.
}

bool ExplorerApp::drop_destination_at(int x, int y, std::wstring* dest) const
{
    auto in_rect = [](const RECT& r, int px, int py) {
        return px >= r.left && px < r.right && py >= r.top && py < r.bottom;
    };
    if (tabs_.empty() || picker_mode_ != 0)
        return false;
    const RECT vp = layout_.content_viewport;
    if (!in_rect(vp, x, y))
        return false;
    const RECT hdr = layout_.details_header;
    if (hdr.right > hdr.left && hdr.bottom > hdr.top && in_rect(hdr, x, y))
        return false;
    const TabState& t = tab();
    if (t.path.empty() || core::is_this_pc(t.path) || t.path.rfind(L"::", 0) == 0)
        return false;
    std::wstring folder = t.path;
    const int ai = item_at(x, y);
    if (ai >= 0 && static_cast<size_t>(ai) < t.arrangement.items.size()) {
        const int ei = t.arrangement.items[static_cast<size_t>(ai)].index;
        if (ei >= 0 && static_cast<size_t>(ei) < t.entries.size() &&
            t.entries[static_cast<size_t>(ei)].is_dir) {
            folder = t.entries[static_cast<size_t>(ei)].path;
        }
    }
    if (folder.empty())
        return false;
    if (dest)
        *dest = folder;
    return true;
}

uint32_t ExplorerApp::drop_effect_at(int x, int y, uint32_t allowed_effects, bool ctrl,
                                     bool shift, const std::vector<std::wstring>& sources,
                                     bool alt) const
{
    constexpr uint32_t kCopy = 1;
    constexpr uint32_t kMove = 2;
    constexpr uint32_t kLink = 4;
    if (tabs_.empty() || allowed_effects == 0)
        return 0;
    // Never accept a drop behind an open menu/overlay/dialog (Windows returns DROPEFFECT_NONE).
    if (!menus_.empty() || settings_active_ || columns_dialog_active_ || folder_options_active_ ||
        picker_mode_ != 0 || picker_overwrite_active_ || picker_help_active_)
        return 0;
    if (drop_target_is_recycle_at(x, y))
        return (allowed_effects & kMove) ? kMove : 0;
    std::wstring dest;
    const NavDropMode nav_mode = nav_drop_target_at(x, y, &dest);
    if (nav_mode == NavDropMode::Pin) {
        // Dropping on a Quick access insertion edge pins to Quick access: copy/link cursor.
        return (allowed_effects & kCopy) ? kCopy : 0;
    }
    if (nav_mode == NavDropMode::None) {
        // Content targets (and drop_destination_at rejections). A pointer inside the nav pane
        // without a target must not fall through to the content viewport behind it.
        const RECT nav = layout_.nav_pane;
        if (show_nav_pane_ && x >= nav.left && x < nav.right && y >= nav.top && y < nav.bottom)
            return 0;
        if (!drop_destination_at(x, y, &dest))
            return 0;
    }
    const bool can_copy = (allowed_effects & kCopy) != 0;
    const bool can_move = (allowed_effects & kMove) != 0;
    const bool can_link = (allowed_effects & kLink) != 0;
    if (!can_copy && !can_move && !can_link)
        return 0;
    if ((alt || (ctrl && shift)) && can_link)
        return kLink;
    if (ctrl && can_copy)
        return kCopy;
    if (shift && can_move)
        return kMove;
    if (can_copy && can_move) {
        auto drive_key = [](const std::wstring& path) {
            if (path.size() >= 2 && path[1] == L':')
                return core::to_lower(path.substr(0, 2));
            if (path.rfind(L"\\\\", 0) == 0) {
                // UNC: same-drive means same \\server\share root, not the whole path.
                const size_t s1 = path.find(L'\\', 2);
                if (s1 != std::wstring::npos && s1 + 1 < path.size()) {
                    const size_t s2 = path.find(L'\\', s1 + 1);
                    return core::to_lower(path.substr(0, s2 == std::wstring::npos ? path.size() : s2));
                }
            }
            return core::to_lower(path);
        };
        // Same-drive moves, cross-drive copies (Windows default); fall back to the current folder
        // when the source path list is not available (WM_DROPFILES fallback).
        const std::wstring dest_drive = drive_key(dest);
        bool same_drive = true;
        if (sources.empty()) {
            same_drive = drive_key(tab().path) == dest_drive;
        } else {
            for (const auto& s : sources) {
                if (drive_key(s) != dest_drive) {
                    same_drive = false;
                    break;
                }
            }
        }
        return same_drive ? kMove : kCopy;
    }
    return can_copy ? kCopy : (can_move ? kMove : kLink);
}

bool ExplorerApp::start_file_drag(int x, int y)
{
    if (tabs_.empty() || item_drag_paths_.empty() || picker_mode_ != 0) {
        cancel_item_drag();
        return false;
    }
    std::vector<std::wstring> paths = item_drag_paths_;
    const bool right_drag = item_drag_right_;
    const bool from_recycle = core::is_recycle_bin_path(tab().path);
    if (!item_drag_base_selection_.empty()) {
        TabState& t = tab();
        t.selected = item_drag_base_selection_;
        t.selected.resize(t.arrangement.items.size(), 0);
        t.anchor = item_drag_base_anchor_;
    }
    // Clear marquee/pin/drag transients before the modal OLE drag loop pumps messages.
    item_drag_pending_ = false;
    item_drag_active_ = false;
    item_drag_over_sidebar_ = false;
    item_drag_over_recycle_ = false;
    item_drag_item_ = -1;
    item_drag_deferred_collapse_ = false;
    item_drag_deferred_toggle_ = false;
    item_drag_single_open_ = false;
    item_drag_right_ = false;
    marquee_active_ = false;
    marquee_right_ = false;
    marquee_base_.clear();
    marquee_additive_ = false;
    marquee_xor_ = false;
    item_drop_index_ = -1;
    item_drop_y_ = -1;
    item_drag_paths_.clear();
    item_drag_base_selection_.clear();
    item_drag_base_anchor_ = -1;
    hover_ = Hit{};
    if (!tabs_.empty())
        tab().hover_item = -1;
    hover_select_armed_ = false;
    update_preview_text();
    relayout();
    invalidate();
    // Left and right drags both offer copy/move/link so Ctrl+Shift or Alt creates shortcuts
    // in other apps (Shell IDList Array advertises LINK).
    const uint32_t allowed = 1u | 2u | 4u;
    const uint32_t effect = platform_.drag_files_out_ext(paths, allowed, right_drag);
    mouse_ = { x, y };
    hover_ = hit_test(x, y);
    // Dragging a Recycle Bin item out restores/moves it out of the bin on drop; reload the bin
    // view so the item disappears immediately like Explorer instead of staying listed stale.
    // Reload even when effect == 0: an optimized move reports DROPEFFECT_NONE to the source.
    if (from_recycle && !tabs_.empty() && core::is_recycle_bin_path(tab().path)) {
        const int old_scroll = tab().scroll_y;
        load_tab(active_);
        if (!tabs_.empty()) {
            tab().pending_scroll_y = old_scroll;
            tab().scroll_y = old_scroll;
        }
    }
    relayout();
    invalidate();
    return effect != 0;
}

bool ExplorerApp::apply_drop_to_folder(const std::vector<std::wstring>& paths,
                                       const std::wstring& dest, uint32_t effect)
{
    constexpr uint32_t kCopy = 1;
    constexpr uint32_t kMove = 2;
    if ((effect & (kCopy | kMove)) == 0 || dest.empty())
        return false;
    // A single explicit bit selects the action; if both are present default to copy.
    const bool move = (effect & kMove) != 0 && (effect & kCopy) == 0;
    std::vector<std::wstring> filtered;
    for (const auto& raw : paths) {
        const std::wstring p = core::normalize_path_lexical(core::trim(raw));
        if (p.empty())
            continue;
        if (core::iequals(p, dest))
            continue;  // Dropping a folder onto itself is a no-op.
        if (move) {
            if (core::iequals(core::parent_path(p), dest))
                continue;  // Already in the destination folder.
            if (core::path_under_folder(dest, p))
                continue;  // Cannot move a folder into itself/its descendant.
        }
        filtered.push_back(p);
    }
    if (filtered.empty())
        return false;
    const core::OpResult r = platform_.copy_items(filtered, dest, move);
    if (!r.ok) {
        report_operation_error(move ? L"Unable to move items" : L"Unable to copy items",
                               r.error.empty() ? L"Windows could not complete the operation." : r.error);
        return true;
    }
    const size_t count = filtered.size();
    set_notice((move ? (count == 1 ? L"Moved 1 item." : L"Moved " + std::to_wstring(count) + L" items.")
                      : (count == 1 ? L"Copied 1 item." : L"Copied " + std::to_wstring(count) + L" items.")));
    pending_select_ = filtered;
    prepare_navigation();
    load_tab(active_);
    relayout();
    invalidate();
    return true;
}

bool ExplorerApp::recycle_drop_paths(const std::vector<std::wstring>& paths)
{
    std::vector<std::wstring> filtered;
    for (const auto& raw : paths) {
        const std::wstring p = core::normalize_path_lexical(core::trim(raw));
        if (p.empty() || core::is_this_pc(p) || p.rfind(L"::", 0) == 0)
            continue;
        filtered.push_back(p);
    }
    if (filtered.empty())
        return false;
    close_menus();
    hover_ = Hit{};
    const size_t count = filtered.size();
    const core::OpResult r = platform_.delete_items(filtered, false);
    if (r.cancelled) {
        set_notice(L"Delete canceled.");
    } else if (!r.ok) {
        report_operation_error(L"Move to Recycle Bin failed",
                               r.error.empty() ? L"The items could not be moved to the Recycle Bin."
                                               : r.error);
    } else {
        const std::wstring items = count == 1 ? L"1 item" : std::to_wstring(count) + L" items";
        set_notice(L"Moved " + items + L" to the Recycle Bin");
        pending_select_.clear();
        load_tab(active_);
    }
    relayout();
    invalidate();
    return true;
}

bool ExplorerApp::create_shortcuts_in_folder(const std::vector<std::wstring>& paths,
                                             const std::wstring& dest)
{
    if (dest.empty())
        return false;
    const bool same_tab = !tabs_.empty() && core::iequals(tab().path, dest);
    std::vector<std::wstring> existing = same_tab ? current_names() : std::vector<std::wstring>();
    int created = 0;
    int failed = 0;
    std::wstring last_error;
    for (const auto& raw : paths) {
        const std::wstring p = core::normalize_path_lexical(core::trim(raw));
        if (p.empty())
            continue;
        const std::wstring name = core::default_new_shortcut_name(existing, p);
        const core::OpResult r = platform_.create_shortcut(dest, p, name);
        if (r.ok) {
            ++created;
            existing.push_back(name);
        } else {
            ++failed;
            if (last_error.empty())
                last_error = r.error;
        }
    }
    if (created > 0) {
        set_notice(created == 1 ? L"Shortcut created."
                                : L"Created " + std::to_wstring(created) + L" shortcuts.");
        if (same_tab) {
            pending_select_.clear();
            prepare_navigation();
            load_tab(active_);
        }
    }
    if (failed > 0 && created == 0) {
        report_operation_error(L"Create shortcut failed",
                               last_error.empty() ? L"Could not create the shortcut." : last_error);
    }
    relayout();
    invalidate();
    return created > 0;
}

void ExplorerApp::show_right_drag_drop_menu(const std::vector<std::wstring>& paths, int x, int y)
{
    if (tabs_.empty() || paths.empty())
        return;
    right_drag_drop_paths_ = paths;
    right_drag_drop_dest_.clear();
    right_drag_drop_sidebar_ = false;
    right_drag_drop_recycle_ = false;
    right_drag_drop_index_ = -1;
    if (drop_target_is_recycle_at(x, y)) {
        right_drag_drop_recycle_ = true;
    } else if (show_nav_pane_ && x >= layout_.nav_pane.left && x < layout_.nav_pane.right &&
               y >= layout_.nav_pane.top && y < layout_.nav_pane.bottom) {
        std::wstring nav_dest;
        const NavDropMode nav_mode = nav_drop_target_at(x, y, &nav_dest);
        if (nav_mode == NavDropMode::Folder) {
            right_drag_drop_dest_ = nav_dest;
        } else if (nav_mode == NavDropMode::Pin) {
            int line_y = -1;
            right_drag_drop_index_ = quick_drop_index_for_y(y, std::wstring(), &line_y);
            right_drag_drop_sidebar_ = true;
        } else {
            right_drag_drop_paths_.clear();
            return;
        }
    } else {
        std::wstring dest;
        if (!drop_destination_at(x, y, &dest)) {
            right_drag_drop_paths_.clear();
            return;
        }
        right_drag_drop_dest_ = dest;
    }
    open_menu(MenuKind::RightDragDrop, POINT{ x, y }, true);
}

bool ExplorerApp::drop_external_paths_at(const std::vector<std::wstring>& paths, int x, int y,
                                         uint32_t effect)
{
    if (tabs_.empty() || paths.empty())
        return false;
    if (drop_target_is_recycle_at(x, y)) {
        if ((effect & 3u) == 0)
            return false;
        return recycle_drop_paths(paths);
    }
    if (show_nav_pane_ && x >= layout_.nav_pane.left && x < layout_.nav_pane.right &&
        y >= layout_.nav_pane.top && y < layout_.nav_pane.bottom) {
        std::wstring nav_dest;
        const NavDropMode nav_mode = nav_drop_target_at(x, y, &nav_dest);
        if (nav_mode == NavDropMode::Folder) {
            if (effect == 4u)
                return create_shortcuts_in_folder(paths, nav_dest);
            return apply_drop_to_folder(paths, nav_dest, effect);
        }
        if (nav_mode == NavDropMode::Pin) {
            int line_y = -1;
            const int slot = quick_drop_index_for_y(y, std::wstring(), &line_y);
            return pin_paths(paths, slot) > 0;
        }
        return false;
    }
    std::wstring dest;
    if (!drop_destination_at(x, y, &dest))
        return false;
    if (effect == 4u)
        return create_shortcuts_in_folder(paths, dest);
    return apply_drop_to_folder(paths, dest, effect);
}

int ExplorerApp::import_explorer_pins(std::wstring* status)
{
    const std::vector<std::wstring> incoming = platform_.read_explorer_pinned_folders();
    const std::vector<std::wstring> existing = pinned_;
    const std::vector<std::wstring> merged = core::merge_pinned_folders(existing, incoming, 24);
    std::vector<std::wstring> added;
    for (const auto& p : merged) {
        const bool was_present =
            std::any_of(existing.begin(), existing.end(),
                        [&](const std::wstring& q) { return core::iequals(q, p); });
        if (!was_present)
            added.push_back(p);
    }
    const int added_count = static_cast<int>(added.size());
    if (added_count > 0) {
        pinned_ = merged;
        for (const auto& p : added) {
            const int kind = known_folder_kind_for_path(p);
            if (kind >= 0) {
                removed_defaults_.erase(
                    std::remove(removed_defaults_.begin(), removed_defaults_.end(), kind),
                    removed_defaults_.end());
            }
        }
        platform_.save_settings(current_settings());
        relayout();
        invalidate();
    }
    std::wstring message;
    if (incoming.empty()) {
        message = L"No pinned folders found in Windows Explorer.";
    } else if (added_count == 0) {
        message = L"All pinned folders from Explorer are already in Quick access.";
    } else {
        message = L"Imported " + std::to_wstring(added_count) +
                  (added_count == 1 ? L" pinned folder from Explorer."
                                    : L" pinned folders from Explorer.");
    }
    if (status)
        *status = message;
    set_notice(message);
    return added_count;
}

void ExplorerApp::cmd_add_favorite()
{
    if (tabs_.empty() || core::is_this_pc(tab().path)) {
        set_notice(L"This location cannot be pinned to Quick access.", true);
        return;
    }
    const bool exists = std::any_of(pinned_.begin(), pinned_.end(),
                                    [&](const std::wstring& p) { return core::iequals(p, tab().path); });
    if (exists) {
        unpin_path(tab().path);
        return;
    }
    add_pinned_path(tab().path);
    set_notice(L"Pinned to Quick access.");
}

void ExplorerApp::cmd_copy_path()
{
    if (tabs_.empty())
        return;
    std::wstring text;
    const auto entries = selected_entries();
    if (entries.size() == 1) {
        text = entries[0]->path;
    } else if (!entries.empty()) {
        // Multi-selection: one path per line (Explorer's "Copy as path").
        for (size_t i = 0; i < entries.size(); ++i) {
            if (i)
                text += L"\r\n";
            text += entries[i]->path;
        }
    } else if (!core::is_this_pc(tab().path)) {
        text = tab().path;
    }
    if (text.empty())
        return;
    if (platform_.set_clipboard_text(text))
        set_notice(L"Path copied to clipboard.");
    else
        report_operation_error(L"Copy path failed", L"Could not copy the path to the clipboard.");
}

void ExplorerApp::cmd_select_none()
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    std::fill(t.selected.begin(), t.selected.end(), 0);
    t.anchor = -1;
    update_preview_text();
    relayout();
    invalidate();
}

void ExplorerApp::cmd_invert_selection()
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    for (char& c : t.selected)
        c = c ? 0 : 1;
    t.anchor = core::first_selected(t.selected);
    enforce_picker_single_selection();
    update_preview_text();
    relayout();
    invalidate();
}

void ExplorerApp::cmd_toggle_select_all()
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    const int count = static_cast<int>(t.arrangement.items.size());
    if (count <= 0)
        return;
    const size_t selected = core::selected_count(t.selected);
    if (selected == static_cast<size_t>(count)) {
        std::fill(t.selected.begin(), t.selected.end(), 0);
        t.anchor = -1;
    } else {
        core::select_all_items(t.selected, count);
        t.anchor = 0;
    }
    enforce_picker_single_selection();
    update_preview_text();
    relayout();
    invalidate();
}

void ExplorerApp::cmd_status_details()
{
    if (tabs_.empty())
        return;
    set_view(core::ViewMode::Details);
}

void ExplorerApp::cmd_status_large()
{
    if (tabs_.empty())
        return;
    set_view(core::ViewMode::Large);
}

void ExplorerApp::cmd_pin_selected()
{
    if (tabs_.empty() || core::is_this_pc(tab().path))
        return;
    std::wstring path = tab().path;
    const auto entries = selected_entries();
    if (entries.size() == 1 && !entries[0]->is_drive)
        path = entries[0]->path;  // pin the selected file or folder itself
    add_pinned_path(path);
    set_notice(L"Pinned to Quick access.");
}

void ExplorerApp::cmd_create_shortcut_selected()
{
    if (tabs_.empty() || core::is_this_pc(tab().path))
        return;
    std::wstring target = tab().path;
    const auto entries = selected_entries();
    if (!entries.empty())
        target = entries[0]->path;
    const std::wstring name = core::default_new_shortcut_name(current_names(), target);
    const core::OpResult r = platform_.create_shortcut(tab().path, target, name);
    if (r.ok) {
        set_notice(L"Shortcut created.");
        pending_select_.clear();
        pending_select_.push_back(r.path);
        load_tab(active_);
    } else {
        report_operation_error(L"Create shortcut failed",
                               r.error.empty() ? L"Could not create the shortcut." : r.error);
    }
}

void ExplorerApp::cmd_run_as_admin_selected()
{
    const auto entries = selected_entries();
    if (entries.size() != 1 || entries[0]->is_dir)
        return;
    const core::OpResult r = platform_.run_as_admin(entries[0]->path);
    if (r.ok)
        set_notice(L"Launched as administrator.");
    else
        report_operation_error(L"Run as administrator failed",
                               r.error.empty() ? L"Elevation was cancelled or could not be started." : r.error);
}

// ---- view / sort / group / panes ----

void ExplorerApp::set_view(core::ViewMode mode)
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    if (mode != t.view) {
        reset_pointer_state();
        t.view = mode;
        t.scroll_y = 0;
        t.hover_item = -1;
    }
    if (t.view == core::ViewMode::Details)
        update_folder_size_requests();
    else if (!folder_size_tokens_.empty())
        cancel_pending_folder_sizes(false);
    const int first = core::first_selected(t.selected);
    relayout();
    if (first >= 0)
        ensure_visible(first);
    invalidate();
}

void ExplorerApp::set_sort(core::SortField field)
{
    if (tabs_.empty())
        return;
    tab().sort = field;
    tab().scroll_y = 0;
    rebuild_items(active_, true);
}

void ExplorerApp::set_sort_dir(core::SortDirection dir)
{
    if (tabs_.empty())
        return;
    tab().dir = dir;
    tab().scroll_y = 0;
    rebuild_items(active_, true);
}

void ExplorerApp::set_group(core::GroupField group)
{
    if (tabs_.empty())
        return;
    tab().group = group;
    tab().scroll_y = 0;
    rebuild_items(active_, true);
}

void ExplorerApp::toggle_details_pane()
{
    // Terminal keeps its session while Details/Preview take the right-pane slot; focus follows
    // whichever pane is actually visible.
    const bool term_before = terminal_visible();
    details_pane_ = !details_pane_;
    if (details_pane_ && preview_pane_) {
        preview_pane_ = false;
        disable_preview_state();
    }
    if (details_pane_ && !preview_pane_) {
        // Details owns the slot now.
    }
    const bool term_after = terminal_visible();
    if (term_before != term_after) {
        terminal_focus_ = term_after;
        if (term_after)
            preview_focus_ = false;
    }
    if (!preview_pane_)
        preview_focus_ = false;
    relayout();
    invalidate();
}

void ExplorerApp::toggle_preview_pane()
{
    const bool term_before = terminal_visible();
    preview_pane_ = !preview_pane_;
    if (preview_pane_)
        details_pane_ = false;
    else
        disable_preview_state();
    const bool term_after = terminal_visible();
    if (term_before != term_after) {
        terminal_focus_ = term_after;
        if (term_after)
            preview_focus_ = false;
    }
    relayout();
    invalidate();
}

void ExplorerApp::toggle_hidden()
{
    show_hidden_ = !show_hidden_;
    pending_select_ = selected_paths();
    const bool had_search = !tabs_.empty() && !tab().search.empty();
    load_tab(active_);
    if (had_search)
        apply_search_change();
    invalidate_inactive_tabs_enumeration(active_);
    relayout();
    invalidate();
}

void ExplorerApp::toggle_extensions()
{
    show_extensions_ = !show_extensions_;
    for (int i = 0; i < static_cast<int>(tabs_.size()); ++i)
        rebuild_items(i, true);
}

void ExplorerApp::toggle_nav_pane()
{
    show_nav_pane_ = !show_nav_pane_;
    reset_pointer_state();
    relayout();
    invalidate();
}

void ExplorerApp::toggle_compact_view()
{
    compact_view_ = !compact_view_;
    reset_pointer_state();
    relayout();
    invalidate();
}

void ExplorerApp::toggle_item_check_boxes()
{
    item_check_boxes_ = !item_check_boxes_;
    reset_pointer_state();
    relayout();
    invalidate();
}

void ExplorerApp::toggle_context_menu_modern()
{
    context_menu_modern_ = !context_menu_modern_;
    close_menus();
    platform_.save_settings(current_settings());
    relayout();
    invalidate();
    set_notice(context_menu_modern_ ? L"Context menu: Windows 11 style."
                                    : L"Context menu: Classic style.");
}

// ---- menus ----

void ExplorerApp::set_picker_mode(int mode, const std::wstring& out_path)
{
    core::PickerRequest req;
    req.mode = mode;
    req.legacy_out_path = out_path;
    req.title = core::picker_default_title(mode);
    req.ok_label = core::picker_default_ok_label(mode);
    if (core::picker_mode_allows_filters(mode))
        req.filters.push_back(core::PickerFilter{ L"All files (*.*)", L"*.*" });
    req.multi_select = mode == static_cast<int>(core::PickerMode::OpenFiles);
    req.initial_dir = picker_initial_dir_;
    set_picker_request(req);
}

bool ExplorerApp::picker_single_select() const
{
    if (picker_mode_ == 0)
        return false;
    return picker_mode_ != static_cast<int>(core::PickerMode::OpenFiles) || !picker_request_.multi_select;
}

void ExplorerApp::enforce_picker_single_selection()
{
    if (!picker_single_select() || tabs_.empty())
        return;
    TabState& t = tab();
    const int first = core::first_selected(t.selected);
    std::fill(t.selected.begin(), t.selected.end(), 0);
    if (first >= 0 && static_cast<size_t>(first) < t.selected.size())
        t.selected[static_cast<size_t>(first)] = 1;
    if (first >= 0)
        t.anchor = first;
}

void ExplorerApp::set_picker_request(const core::PickerRequest& raw)
{
    core::PickerRequest req = raw;
    if (req.mode != static_cast<int>(core::PickerMode::PickFolder) &&
        req.mode != static_cast<int>(core::PickerMode::OpenFiles) &&
        req.mode != static_cast<int>(core::PickerMode::SaveFile))
        req.mode = static_cast<int>(core::PickerMode::OpenFiles);
    if (req.mode != static_cast<int>(core::PickerMode::OpenFiles))
        req.multi_select = false;
    if (req.filters.empty() && core::picker_mode_allows_filters(req.mode))
        req.filters.push_back(core::PickerFilter{ L"All files (*.*)", L"*.*" });
    if (req.title.empty())
        req.title = core::picker_default_title(req.mode);
    if (req.ok_label.empty())
        req.ok_label = core::picker_default_ok_label(req.mode);
    picker_request_ = std::move(req);
    picker_mode_ = picker_request_.mode;
    picker_out_ = picker_request_.legacy_out_path;
    picker_legacy_ = !picker_out_.empty();
    picker_filter_index_ = 0;
    picker_field_focus_ = false;
    picker_field_replace_ = false;
    picker_field_edited_ = false;
    picker_help_active_ = false;
    picker_overwrite_active_ = false;
    picker_overwrite_path_.clear();
    picker_result_written_ = false;
    menus_.clear();
    hover_ = Hit{};
    pressed_ = Hit{};
    release_shell_context();
    settings_active_ = false;
    columns_dialog_active_ = false;
    rename_active_ = false;
    rename_item_ = -1;
    rename_path_.clear();
    path_edit_active_ = false;
    search_focus_ = false;
    marquee_active_ = false;

    // Picker defaults: Windows 11 file dialog view, no preview/details panes, single tab,
    // navigation pane with the literal Win11 known-folder list.
    show_hidden_ = picker_request_.show_hidden;
    show_extensions_ = true;
    show_nav_pane_ = true;
    compact_view_ = false;
    item_check_boxes_ = false;
    preview_pane_ = false;
    disable_preview_state();
    details_pane_ = false;
    // Keep the user's Quick access pins (pinned_ loaded from settings) in the picker sidebar.
    columns_ = core::default_column_prefs();
    // Compact Win11 dialog column widths so Name/Date/Type/Size fit the dialog viewport
    // without a horizontal scrollbar at the default 840 px window width.
    for (auto& col : columns_) {
        switch (static_cast<core::ColumnId>(col.id)) {
        case core::ColumnId::Name: col.width = 250; break;
        case core::ColumnId::DateModified: col.width = 140; break;
        case core::ColumnId::Type: col.width = 130; break;
        case core::ColumnId::Size: col.width = 70; break;
        case core::ColumnId::DateCreated: col.width = 140; break;
        default: break;
        }
    }
    detail_h_scroll_ = 0;
    tabs_.clear();
    TabState t;
    t.view = core::ViewMode::Details;
    t.sort = core::SortField::Name;
    t.dir = core::SortDirection::Ascending;
    t.group = core::GroupField::None;
    std::wstring initial = core::trim(picker_request_.initial_dir);
    if (!initial.empty()) {
        initial = core::normalize_path_lexical(initial);
        if (!core::is_this_pc(initial) && !platform_.dir_exists(initial)) {
            const std::wstring parent = core::parent_path(initial);
            initial = (!parent.empty() && platform_.dir_exists(parent)) ? parent : std::wstring();
        }
    }
    if (initial.empty() || (!core::is_this_pc(initial) && !platform_.dir_exists(initial)))
        initial = core::kThisPcPath;
    t.path = initial;
    tabs_.push_back(std::move(t));
    active_ = 0;
    pending_select_.clear();
    if (picker_mode_ == static_cast<int>(core::PickerMode::PickFolder))
        picker_field_text_ = core::is_this_pc(initial) ? L"" : initial;
    else
        picker_field_text_ = picker_request_.filename;
    load_tab(active_);
    relayout();
    invalidate();
    if (!picker_request_.auto_result.empty())
        picker_auto_finish(picker_request_.auto_result);
}

std::wstring ExplorerApp::picker_ok_label() const
{
    if (!picker_request_.ok_label.empty())
        return picker_request_.ok_label;
    return core::picker_default_ok_label(picker_mode_);
}

void ExplorerApp::picker_update_field_from_selection()
{
    if (tabs_.empty())
        return;
    if (picker_mode_ == static_cast<int>(core::PickerMode::PickFolder)) {
        picker_field_text_ = core::is_this_pc(tab().path) ? L"" : tab().path;
        return;
    }
    const auto entries = selected_entries();
    if (!entries.empty()) {
        picker_field_text_ = entries[0]->name;
        picker_field_replace_ = false;
        picker_field_edited_ = false;
    } else if (picker_mode_ == static_cast<int>(core::PickerMode::OpenFiles)) {
        picker_field_text_.clear();
        picker_field_replace_ = false;
    }
}

void ExplorerApp::picker_navigate_field()
{
    if (tabs_.empty())
        return;
    if (picker_mode_ == static_cast<int>(core::PickerMode::PickFolder)) {
        picker_field_text_ = core::is_this_pc(tab().path) ? L"" : tab().path;
        picker_field_focus_ = false;
    } else if (picker_mode_ == static_cast<int>(core::PickerMode::OpenFiles)) {
        if (!picker_field_focus_)
            picker_field_text_.clear();
        picker_field_replace_ = false;
        picker_field_edited_ = false;
    }
}

std::wstring ExplorerApp::picker_resolve_save_path(const std::wstring& typed) const
{
    if (typed.empty() || tabs_.empty())
        return std::wstring();
    std::wstring target = typed;
    const bool absolute = (target.size() >= 2 && target[1] == L':') ||
                          target.rfind(L"\\\\", 0) == 0 || target.rfind(L"//", 0) == 0;
    if (!absolute) {
        if (core::is_this_pc(tab().path))
            return std::wstring();
        target = core::join_path(tab().path, target);
    }
    target = core::normalize_path_lexical(target);
    std::wstring ext = picker_request_.default_extension;
    while (!ext.empty() && ext.front() == L'.')
        ext.erase(ext.begin());
    if (!ext.empty() && core::extension_lower(target).empty())
        target += L"." + ext;
    return target;
}

void ExplorerApp::picker_finish_ok(const std::vector<std::wstring>& paths)
{
    if (paths.empty())
        return;
    std::vector<std::wstring> final_paths = paths;
    if (picker_single_select() && final_paths.size() > 1)
        final_paths.resize(1);
    picker_result_written_ = true;
    picker_last_paths_ = final_paths;
    if (!picker_out_.empty()) {
        // Backward-compatible LightTaskMgr legacy output: BOM + paths separated by CRLF.
        std::wstring data;
        data.push_back(static_cast<wchar_t>(0xFEFF));
        for (size_t i = 0; i < final_paths.size(); ++i) {
            if (i)
                data += L"\r\n";
            data += final_paths[i];
        }
        HANDLE file = CreateFileW(picker_out_.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(file, data.data(), static_cast<DWORD>(data.size() * sizeof(wchar_t)), &written, nullptr);
            CloseHandle(file);
        }
    }
    if (!picker_request_.result_path.empty()) {
        core::PickerResult result;
        result.status = core::PickerResult::Status::Ok;
        result.paths = final_paths;
        core::write_picker_text_file(picker_request_.result_path, core::picker_result_serialize(result));
    }
    if (!picker_request_.ready_path.empty())
        core::write_picker_text_file(picker_request_.ready_path, L"ready");
    if (on_close_)
        on_close_();
}

void ExplorerApp::picker_finish_cancel()
{
    if (picker_result_written_)
        return;
    picker_result_written_ = true;
    if (!picker_request_.result_path.empty()) {
        core::PickerResult result;
        result.status = core::PickerResult::Status::Cancel;
        core::write_picker_text_file(picker_request_.result_path, core::picker_result_serialize(result));
    }
    if (!picker_request_.ready_path.empty())
        core::write_picker_text_file(picker_request_.ready_path, L"ready");
    if (on_close_)
        on_close_();
}

void ExplorerApp::picker_finish_error(const std::wstring& message)
{
    if (picker_result_written_)
        return;
    picker_result_written_ = true;
    if (!picker_request_.result_path.empty()) {
        core::PickerResult result;
        result.status = core::PickerResult::Status::Error;
        result.error = message.empty() ? L"picker error" : message;
        core::write_picker_text_file(picker_request_.result_path, core::picker_result_serialize(result));
    }
    if (!picker_request_.ready_path.empty())
        core::write_picker_text_file(picker_request_.ready_path, L"ready");
    if (on_close_)
        on_close_();
}

void ExplorerApp::picker_auto_finish(const std::wstring& auto_result)
{
    if (picker_mode_ == 0)
        return;
    if (auto_result == L"cancel") {
        picker_finish_cancel();
    } else if (auto_result.rfind(L"ok:", 0) == 0) {
        std::vector<std::wstring> paths;
        std::wstring list = auto_result.substr(3);
        size_t start = 0;
        while (start <= list.size()) {
            size_t end = list.find(L'|', start);
            if (end == std::wstring::npos)
                end = list.size();
            const std::wstring item = list.substr(start, end - start);
            if (!item.empty())
                paths.push_back(item);
            if (end == list.size())
                break;
            start = end + 1;
        }
        picker_finish_ok(paths);
    } else if (auto_result.rfind(L"error", 0) == 0) {
        const size_t colon = auto_result.find(L':');
        picker_finish_error(colon == std::wstring::npos ? L"auto error" : auto_result.substr(colon + 1));
    }
}

bool ExplorerApp::picker_confirm()
{
    if (picker_mode_ == 0 || tabs_.empty())
        return false;
    if (picker_overwrite_active_) {
        if (picker_overwrite_path_.empty())
            return false;
        const std::wstring target = picker_overwrite_path_;
        picker_overwrite_path_.clear();
        picker_overwrite_active_ = false;
        picker_finish_ok({ target });
        return true;
    }
    const core::PickerMode mode = static_cast<core::PickerMode>(picker_mode_);
    const std::wstring typed = core::trim(picker_field_text_);
    if (mode == core::PickerMode::PickFolder) {
        std::wstring candidate;
        if (!typed.empty()) {
            const std::wstring norm = core::normalize_path_lexical(typed);
            if (platform_.dir_exists(norm))
                candidate = norm;
        }
        if (candidate.empty() && !core::is_this_pc(tab().path) && platform_.dir_exists(tab().path))
            candidate = tab().path;
        if (candidate.empty()) {
            set_notice(L"Open a folder, then select it.", false);
            return false;
        }
        picker_finish_ok({ candidate });
        return true;
    }
    if (mode == core::PickerMode::OpenFiles) {
        // Typed absolute/relative path wins when the user edited the field and it resolves.
        if (picker_field_edited_ && !typed.empty()) {
            const bool absolute = (typed.size() >= 2 && typed[1] == L':') ||
                                  typed.rfind(L"\\\\", 0) == 0 || typed.rfind(L"//", 0) == 0;
            std::wstring candidate = typed;
            if (!absolute && !core::is_this_pc(tab().path))
                candidate = core::join_path(tab().path, typed);
            candidate = core::normalize_path_lexical(candidate);
            if (platform_.dir_exists(candidate)) {
                picker_field_text_.clear();
                picker_field_focus_ = false;
                picker_field_edited_ = false;
                navigate(candidate);
                return false;
            }
            if (platform_.file_exists(candidate)) {
                picker_finish_ok({ candidate });
                return true;
            }
        }
        const auto entries = selected_entries();
        if (entries.size() == 1 && entries[0]->is_dir) {
            // Open dialog: selecting a folder and pressing Open enters it.
            const std::wstring dir = entries[0]->path;
            picker_field_text_.clear();
            picker_field_focus_ = false;
            picker_field_edited_ = false;
            navigate(dir);
            return false;
        }
        std::vector<std::wstring> paths = selected_paths();
        if (paths.empty())
            return false;
        if (picker_single_select())
            paths.resize(1);
        picker_finish_ok(paths);
        return true;
    }
    // Save mode: typed file name resolved against the current folder, default extension applied,
    // and existing files ask for overwrite confirmation before returning.
    if (typed.empty())
        return false;
    const std::wstring target = picker_resolve_save_path(typed);
    if (target.empty())
        return false;
    if (platform_.dir_exists(target)) {
        picker_field_text_.clear();
        picker_field_focus_ = false;
        picker_field_edited_ = false;
        navigate(target);
        return false;
    }
    const bool exists = platform_.file_exists(target);
    if (picker_request_.overwrite_prompt && exists) {
        picker_overwrite_active_ = true;
        picker_overwrite_path_ = target;
        relayout();
        invalidate();
        return false;
    }
    picker_finish_ok({ target });
    return true;
}

void ExplorerApp::clear_menu_ui()
{
    pending_submenu_kind_ = MenuKind::None;
    pending_close_level_ = -1;
    if (menus_.empty())
        return;
    menus_.clear();
    hover_ = Hit{};
    relayout();
    invalidate();
}

void ExplorerApp::close_menus()
{
    if (!menus_.empty())
        DIAG_DEBUG("ui", "menu_close", L"stack=%zu kind=%d", menus_.size(), static_cast<int>(menus_[0].kind));
    clear_menu_ui();
    release_shell_context();
}

void ExplorerApp::activate_menu_item(const MenuItem& item)
{
    DIAG_INFO("ui", "menu_choose", L"command=%d data=%d label=\"%ls\"", static_cast<int>(item.command),
              item.data, item.label.c_str());
    if (item.command == Command::CtxShellCommand) {
        // The live shell IContextMenu session must stay alive through InvokeCommand; clear only
        // the UI menu stack, invoke, then drop the COM session and icon buffers immediately.
        clear_menu_ui();
        execute_command(item.command, item.data);
        release_shell_context();
        return;
    }
    close_menus();
    execute_command(item.command, item.data);
}

void ExplorerApp::open_anchored_menu(MenuKind kind)
{
    if (!menus_.empty() && menus_[0].kind == kind && menus_.size() == 1) {
        close_menus();
        return;
    }
    RECT anchor_rect{};
    switch (kind) {
    case MenuKind::View: anchor_rect = picker_mode_ != 0 ? layout_.picker_view : layout_.btn_view; break;
    case MenuKind::Sort: anchor_rect = layout_.btn_sort; break;
    case MenuKind::New: anchor_rect = layout_.btn_new; break;
    case MenuKind::More: anchor_rect = layout_.btn_more; break;
    case MenuKind::TerminalMenu: anchor_rect = layout_.btn_terminal; break;
    case MenuKind::PickerOrganize: anchor_rect = layout_.picker_organize; break;
    case MenuKind::PickerFilter: anchor_rect = layout_.picker_filter; break;
    default: return;
    }
    const int y = (kind == MenuKind::More) ? S(kTopH) + S(2)
                  : (picker_mode_ != 0 ? S(kTabStripH + kNavRowH + kNavDividerH + kPickerCmdH) + S(2)
                                       : S(kTopH) + S(6));
    if (kind == MenuKind::View && anchor_rect.right <= anchor_rect.left)
        anchor_rect = RECT{ S(380), 0, S(450), 0 };
    POINT anchor{ anchor_rect.left, y };
    open_menu(kind, anchor, false);
}

void ExplorerApp::open_menu(MenuKind kind, POINT anchor, bool from_context)
{
    pending_submenu_kind_ = MenuKind::None;
    pending_close_level_ = -1;
    clear_typeahead();
    release_shell_context();
    menus_.clear();
    if (kind != MenuKind::CrumbDrop) {
        crumb_drop_paths_.clear();
        crumb_drop_current_.clear();
    }
    const bool force_classic = kind == MenuKind::Context && context_classic_override_;
    context_classic_override_ = false;
    Menu m;
    m.kind = kind;
    m.anchor = anchor;
    m.from_context = from_context;
    m.classic_style = force_classic;
    if (from_context)
        context_anchor_ = anchor;
    if (kind == MenuKind::Context)
        refresh_shell_context_menu(force_classic);
    m.items = build_menu_items(kind, force_classic);
    // Native-feeling open: dropdowns slide up from the anchor, context menus fade/scale
    // from the cursor position (~150 ms ease-out).
    m.animating = true;
    m.anim_start_ms = menu_clock_now();
    m.anim_duration_ms = kMenuOpenMs;
    m.anim_origin = anchor;
    if (from_context) {
        m.anim_dx = 0;
        m.anim_dy = 2;
        m.anim_scale = false;
    } else {
        m.anim_dx = 0;
        m.anim_dy = 2;
        m.anim_scale = false;
    }
    menus_.push_back(std::move(m));
    DIAG_INFO("ui", "menu_open", L"kind=%d from_context=%d items=%zu", static_cast<int>(kind),
              from_context ? 1 : 0, menus_.back().items.size());
    hover_ = Hit{};
    position_menus();
    invalidate();
}

void ExplorerApp::open_submenu(MenuKind kind, bool focus_first, int parent_row, int parent_level)
{
    pending_submenu_kind_ = MenuKind::None;
    pending_close_level_ = -1;
    if (kind == MenuKind::None) {
        if (menus_.size() > 1) {
            const size_t level = menus_.size() - 2;
            const int pr = menus_.back().parent_row;
            menus_.pop_back();
            position_menus();
            if (pr >= 0)
                hover_ = Hit{ level == 0 ? Hit::Kind::MenuItem : Hit::Kind::SubMenuItem, pr,
                              static_cast<int>(level) };
            invalidate();
        }
        return;
    }
    if (menus_.empty())
        return;
    if (parent_level < 0 || static_cast<size_t>(parent_level) >= menus_.size())
        parent_level = static_cast<int>(menus_.size()) - 1;
    const size_t level = static_cast<size_t>(parent_level);
    Menu& parent_menu = menus_[level];
    MenuItem* parent_item = nullptr;
    int parent_index = -1;
    if (parent_row >= 0 && static_cast<size_t>(parent_row) < parent_menu.items.size()) {
        MenuItem& it = parent_menu.items[static_cast<size_t>(parent_row)];
        if (it.kind == MenuItem::Kind::Item && it.submenu == kind) {
            parent_item = &it;
            parent_index = parent_row;
        }
    }
    if (!parent_item) {
        for (size_t i = 0; i < parent_menu.items.size(); ++i) {
            MenuItem& it = parent_menu.items[i];
            if (it.kind == MenuItem::Kind::Item && it.submenu == kind) {
                parent_item = &it;
                parent_index = static_cast<int>(i);
                break;
            }
        }
    }
    if (!parent_item)
        return;
    std::vector<MenuItem> sub_items;
    if (!parent_item->children.empty()) {
        sub_items = parent_item->children;
    } else if (kind == MenuKind::ShellSub && shell_menu_active_ && !parent_item->shell_path.empty()) {
        // Explorer parity: populate the shell submenu only when the user actually opens it.
        std::vector<core::ShellMenuEntry> raw;
        if (platform_.enumerate_shell_context_submenu(parent_item->shell_path, raw)) {
            convert_shell_menu_entries(raw, sub_items, parent_item->shell_path);
            parent_item->children = sub_items;  // cache for repeat hover
        }
    } else {
        sub_items = build_menu_items(kind, parent_menu.classic_style);
    }
    if (sub_items.empty())
        return;
    Menu sub;
    sub.kind = kind;
    sub.classic_style = parent_menu.classic_style;
    sub.parent_row = parent_index;
    sub.anchor = { static_cast<int>(parent_menu.rect.right),
                   static_cast<int>(parent_item->rect.top) };
    sub.items = std::move(sub_items);
    sub.animating = true;
    sub.anim_start_ms = menu_clock_now();
    sub.anim_duration_ms = std::min(kMenuOpenMs, 90);  // snappy cascaded submenu
    sub.anim_dx = -2;
    sub.anim_dy = 0;
    sub.anim_scale = false;
    sub.anim_origin = { sub.anchor.x, sub.anchor.y };
    while (menus_.size() > level + 1)
        menus_.pop_back();
    menus_.push_back(std::move(sub));
    position_menus();
    if (menus_.size() > level + 1) {
        const Menu& p = menus_[level];
        Menu& sm = menus_[level + 1];
        const bool flipped_left = static_cast<int>(sm.rect.right) <= static_cast<int>(p.rect.left) + S(4);
        sm.anim_dx = flipped_left ? 2 : -2;
        sm.anim_origin = { flipped_left ? static_cast<int>(sm.rect.right) : static_cast<int>(sm.rect.left),
                           static_cast<int>(sm.rect.top) };
        if (focus_first) {
            for (size_t i = 0; i < sm.items.size(); ++i) {
                const auto& it = sm.items[i];
                if (it.kind == MenuItem::Kind::Item && it.enabled) {
                    hover_ = Hit{ level + 1 == 0 ? Hit::Kind::MenuItem : Hit::Kind::SubMenuItem,
                                  static_cast<int>(i), static_cast<int>(level + 1) };
                    break;
                }
            }
        }
    }
    invalidate();
}

void ExplorerApp::menu_move_focus(int delta)
{
    if (menus_.empty() || delta == 0)
        return;
    const int level = hover_.kind == Hit::Kind::MenuItem ? 0
                      : (hover_.kind == Hit::Kind::SubMenuItem ? hover_.level : 0);
    const size_t which = static_cast<size_t>(std::clamp(level, 0, static_cast<int>(menus_.size()) - 1));
    Menu& m = menus_[which];
    std::vector<int> enabled;
    for (size_t i = 0; i < m.items.size(); ++i)
        if (m.items[i].kind == MenuItem::Kind::Item && m.items[i].enabled)
            enabled.push_back(static_cast<int>(i));
    if (enabled.empty())
        return;
    int cur = -1;
    if (hover_.kind == (which == 0 ? Hit::Kind::MenuItem : Hit::Kind::SubMenuItem))
        cur = hover_.index;
    int pos = -1;
    for (size_t i = 0; i < enabled.size(); ++i) {
        if (enabled[i] == cur) {
            pos = static_cast<int>(i);
            break;
        }
    }
    int next = 0;
    if (pos < 0)
        next = delta > 0 ? 0 : static_cast<int>(enabled.size()) - 1;
    else if (delta <= -100000)
        next = 0;  // Home
    else if (delta >= 100000)
        next = static_cast<int>(enabled.size()) - 1;  // End
    else
        next = (pos + (delta > 0 ? 1 : -1) + static_cast<int>(enabled.size())) % static_cast<int>(enabled.size());
    const int row = enabled[static_cast<size_t>(next)];
    while (menus_.size() > which + 1)
        menus_.pop_back();
    if (which + 1 < menus_.size() + 1)
        position_menus();
    hover_ = Hit{ which == 0 ? Hit::Kind::MenuItem : Hit::Kind::SubMenuItem, row,
                  static_cast<int>(which) };
    pending_submenu_kind_ = MenuKind::None;
    pending_close_level_ = -1;
    // Keep the keyboard-focused row inside the scrolled viewport.
    if (m.scrollable) {
        const int view_h = static_cast<int>(m.rect.bottom - m.rect.top);
        const int item_top = static_cast<int>(m.items[static_cast<size_t>(row)].rect.top) + m.scroll -
                             static_cast<int>(m.rect.top);
        const int item_bottom = static_cast<int>(m.items[static_cast<size_t>(row)].rect.bottom) + m.scroll -
                                static_cast<int>(m.rect.top);
        int scroll = m.scroll;
        if (item_top < scroll)
            scroll = item_top;
        else if (item_bottom > scroll + view_h)
            scroll = item_bottom - view_h;
        scroll = std::clamp(scroll, 0, std::max(0, m.content_h - view_h));
        if (scroll != m.scroll) {
            m.scroll = scroll;
            position_menus();
        }
    }
    invalidate();
}

bool ExplorerApp::menu_activate_hover()
{
    if (menus_.empty())
        return false;
    if (hover_.kind != Hit::Kind::MenuItem && hover_.kind != Hit::Kind::SubMenuItem)
        return true;
    const int level = hover_.kind == Hit::Kind::MenuItem ? 0 : hover_.level;
    if (level < 0 || static_cast<size_t>(level) >= menus_.size())
        return true;
    const int idx = hover_.index;
    if (idx < 0 || static_cast<size_t>(idx) >= menus_[static_cast<size_t>(level)].items.size())
        return true;
    const MenuItem item = menus_[static_cast<size_t>(level)].items[static_cast<size_t>(idx)];
    if (!item.enabled || item.kind != MenuItem::Kind::Item)
        return true;
    if (item.submenu != MenuKind::None) {
        open_submenu(item.submenu, true, idx, level);
        return true;
    }
    activate_menu_item(item);
    return true;
}

void ExplorerApp::open_context_menu_keyboard()
{
    if (tabs_.empty())
        return;
    if (path_edit_active_)
        cancel_path_edit();
    if (search_focus_) {
        search_focus_ = false;
        relayout();
    }
    const RECT vp = layout_.content_viewport;
    POINT anchor{ static_cast<int>(vp.left) + S(24), static_cast<int>(vp.top) + S(24) };
    const int first = core::first_selected(tab().selected);
    if (first >= 0) {
        if (const Visual* v = visual_for(first)) {
            anchor.x = static_cast<int>(vp.left + v->rect.left) + S(24);
            anchor.y = static_cast<int>(vp.top + v->rect.top) - tab().scroll_y + S(12);
        }
    }
    open_menu(MenuKind::Context, anchor, true);
}

void ExplorerApp::convert_shell_menu_entries(const std::vector<core::ShellMenuEntry>& list,
                                             std::vector<MenuItem>& dst,
                                             const std::vector<uint32_t>& base_path) const
{
    int count = 0;
    for (size_t i = 0; i < list.size(); ++i) {
        if (++count > 200 || dst.size() >= 200)
            break;
        const core::ShellMenuEntry& e = list[i];
        std::vector<uint32_t> path = base_path;
        path.push_back(e.menu_index);
        if (e.separator) {
            MenuItem it;
            it.kind = MenuItem::Kind::Separator;
            dst.push_back(std::move(it));
            continue;
        }
        if (!e.submenu.empty() && !base_path.empty()) {
            convert_shell_menu_entries(e.submenu, dst, path);  // flatten deeper nesting safely
            continue;
        }
        MenuItem it;
        it.kind = MenuItem::Kind::Item;
        for (size_t c = 0; c < e.label.size(); ++c) {
            if (e.label[c] == L'&') {
                if (c + 1 < e.label.size() && e.label[c + 1] == L'&') {
                    it.label.push_back(L'&');
                    ++c;
                }
                continue;
            }
            it.label.push_back(e.label[c]);
        }
        it.shortcut = e.shortcut;
        it.enabled = e.enabled;
        it.checked = e.checked;
        it.radio = e.radio;
        it.shell_icon_w = e.icon_w;
        it.shell_icon_h = e.icon_h;
        it.shell_icon_bgra = e.icon_bgra;
        it.shell_path = path;
        if (!e.submenu.empty() || e.has_submenu) {
            it.submenu = MenuKind::ShellSub;
            if (!e.submenu.empty())
                convert_shell_menu_entries(e.submenu, it.children, path);
        } else {
            it.command = Command::CtxShellCommand;
            it.data = static_cast<int>(e.command_id);
        }
        // Shell menus can expose the same verb twice (e.g. a context handler registered under
        // both Directory and Folder); keep the first occurrence only.
        bool duplicate = false;
        for (const MenuItem& prev : dst) {
            if (prev.kind == MenuItem::Kind::Item && prev.command == it.command &&
                prev.submenu == it.submenu && core::iequals(prev.label, it.label)) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate)
            dst.push_back(std::move(it));
    }
}

std::vector<MenuItem> ExplorerApp::build_menu_items(MenuKind kind, bool force_classic) const
{
    const bool modern_context = context_menu_modern_ && !force_classic;
    std::vector<MenuItem> items;
    auto add = [&](const wchar_t* label, Command cmd, IconId icon = IconId::None, bool checked = false,
                   bool radio = false, bool enabled = true, bool bold = false) {
        MenuItem it;
        it.kind = MenuItem::Kind::Item;
        it.label = label;
        it.command = cmd;
        it.icon = icon;
        it.checked = checked;
        it.radio = radio;
        it.enabled = enabled;
        it.bold = bold;
        items.push_back(std::move(it));
    };
    auto add_sub = [&](const wchar_t* label, MenuKind sub, IconId icon = IconId::None,
                       bool enabled = true) {
        MenuItem it;
        it.kind = MenuItem::Kind::Item;
        it.label = label;
        it.submenu = sub;
        it.icon = icon;
        it.enabled = enabled;
        items.push_back(std::move(it));
    };
    auto add_sep = [&]() {
        MenuItem it;
        it.kind = MenuItem::Kind::Separator;
        items.push_back(std::move(it));
    };
    if (tabs_.empty())
        return items;
    const TabState& t = tab();
    const bool this_pc = core::is_this_pc(t.path);
    const bool recycle_bin = core::is_recycle_bin_path(t.path);
    const int selected = static_cast<int>(core::selected_count(t.selected));
    const int count = static_cast<int>(t.arrangement.items.size());

    switch (kind) {
    case MenuKind::PickerOrganize: {
        const bool can_items = selected > 0 && !this_pc;
        add(L"Cut", Command::PickerOrganizeCut, IconId::CmdCut, false, false, can_items);
        add(L"Copy", Command::PickerOrganizeCopy, IconId::CmdCopy, false, false, can_items);
        add(L"Paste", Command::PickerOrganizePaste, IconId::CmdPaste, false, false, cmd_paste_enabled());
        add(L"Rename", Command::PickerOrganizeRename, IconId::CmdRename, false, false, can_items && selected == 1);
        add(L"Delete", Command::PickerOrganizeDelete, IconId::CmdDelete, false, false, can_items);
        add_sep();
        add(L"Select all", Command::PickerOrganizeSelectAll, IconId::MoreSelectAll, false, false, count > 0);
        add(L"Refresh", Command::PickerOrganizeRefresh, IconId::None, false, false, true);
        return items;
    }
    case MenuKind::PickerFilter: {
        const auto& filters = picker_request_.filters;
        for (size_t i = 0; i < filters.size(); ++i) {
            MenuItem it;
            it.kind = MenuItem::Kind::Item;
            it.label = filters[i].name;
            it.command = Command::PickerFilterSelect;
            it.data = static_cast<int>(i);
            it.radio = true;
            it.checked = static_cast<int>(i) == picker_filter_index_;
            it.enabled = true;
            items.push_back(std::move(it));
        }
        return items;
    }
    case MenuKind::View:
        add(L"Extra large icons", Command::ViewExtraLarge, IconId::ViewExtraLarge, t.view == core::ViewMode::ExtraLarge, true);
        add(L"Large icons", Command::ViewLarge, IconId::ViewLarge, t.view == core::ViewMode::Large, true);
        add(L"Medium icons", Command::ViewMedium, IconId::ViewMedium, t.view == core::ViewMode::Medium, true);
        add(L"Small icons", Command::ViewSmall, IconId::ViewSmall, t.view == core::ViewMode::Small, true);
        add(L"List", Command::ViewList, IconId::ViewList, t.view == core::ViewMode::List, true);
        add(L"Details", Command::ViewDetails, IconId::ViewDetails, t.view == core::ViewMode::Details, true);
        add(L"Tiles", Command::ViewTiles, IconId::ViewTiles, t.view == core::ViewMode::Tiles, true);
        add(L"Content", Command::ViewContent, IconId::ViewContent, t.view == core::ViewMode::Content, true);
        if (picker_mode_ != 0)
            return items;
        add_sep();
        add(L"Details pane", Command::ToggleDetailsPane, IconId::PaneDetails, details_pane_);
        add(L"Preview pane", Command::TogglePreviewPane, IconId::PanePreview, preview_pane_, true);
        add_sep();
        add_sub(L"Show", MenuKind::ShowSub);
        break;
    case MenuKind::ShowSub:
        add(L"Navigation pane", Command::ToggleShowNavPane, IconId::ShowNavPane, show_nav_pane_);
        add_sep();
        add(L"Compact view", Command::ToggleCompactView, IconId::ShowCompact, compact_view_);
        add_sep();
        add(L"Item check boxes", Command::ToggleItemCheckBoxes, IconId::ShowCheckBoxes, item_check_boxes_);
        add(L"File name extensions", Command::ToggleShowExtensions, IconId::ShowExtensions, show_extensions_);
        add(L"Hidden items", Command::ToggleShowHidden, IconId::ShowHidden, show_hidden_);
        break;
    case MenuKind::Sort:
        add(L"Name", Command::SortName, IconId::None, t.sort == core::SortField::Name, true);
        add(L"Date modified", Command::SortDateModified, IconId::None, t.sort == core::SortField::DateModified, true);
        add(L"Type", Command::SortType, IconId::None, t.sort == core::SortField::Type, true);
        add_sub(L"More", MenuKind::MoreSort);
        add_sep();
        add(L"Ascending", Command::SortAscending, IconId::None, t.dir == core::SortDirection::Ascending, true);
        add(L"Descending", Command::SortDescending, IconId::None, t.dir == core::SortDirection::Descending, true);
        add_sep();
        add_sub(L"Group by", MenuKind::GroupSub);
        break;
    case MenuKind::TerminalMenu: {
        // Right-click on the Terminal command-bar pill: both non-admin entries open/switch an
        // embedded session in the right pane (hidden console; never an external window) and
        // keep their own persistent session alive while the other mode is displayed.
        const bool ps_active = terminal_pane_ && terminal_mode_ == TerminalMode::PowerShell;
        const bool cmd_active = terminal_pane_ && terminal_mode_ == TerminalMode::Terminal;
        add(L"PowerShell", Command::TerminalPowerShell, IconId::CtxTerminal, ps_active);
        add(L"Terminal", Command::TerminalTerminal, IconId::CtxTerminal, cmd_active);
        break;
    }
    case MenuKind::MoreSort:
        add(L"Size", Command::SortSize, IconId::None, t.sort == core::SortField::Size, true);
        add(L"Date created", Command::SortDateCreated, IconId::None, t.sort == core::SortField::DateCreated, true);
        if (recycle_bin) {
            add(L"Date deleted", Command::SortDateDeleted, IconId::None,
                t.sort == core::SortField::DateDeleted, true);
            add(L"Original location", Command::SortOriginalLocation, IconId::None,
                t.sort == core::SortField::OriginalLocation, true);
        }
        break;
    case MenuKind::GroupSub:
        add(L"Name", Command::GroupName, IconId::None, t.group == core::GroupField::Name, true);
        add(L"Date modified", Command::GroupDateModified, IconId::None,
            t.group == core::GroupField::DateModified, true);
        add(L"Type", Command::GroupType, IconId::None, t.group == core::GroupField::Type, true);
        add(L"Size", Command::GroupSize, IconId::None, t.group == core::GroupField::Size, true);
        add(L"Date created", Command::GroupDateCreated, IconId::None,
            t.group == core::GroupField::DateCreated, true);
        add(L"Authors", Command::None, IconId::None, false, false, false);
        add(L"Tags", Command::None, IconId::None, false, false, false);
        add(L"Title", Command::None, IconId::None, false, false, false);
        add(L"(None)", Command::GroupNone, IconId::None, t.group == core::GroupField::None, true);
        break;
    case MenuKind::New: {
        const bool can_create = !this_pc && !recycle_bin;
        add(L"Folder", Command::NewFolder, IconId::NewFolder, false, false, can_create);
        add(L"Shortcut", Command::NewShortcut, IconId::NewShortcut, false, false, can_create);
        add(L"Microsoft Access Database", Command::NewAccess, IconId::NewAccess, false, false, false);
        add(L"Bitmap image", Command::NewBitmap, IconId::NewBitmap, false, false, can_create);
        add(L"Microsoft Word Document", Command::NewWord, IconId::NewWord, false, false, false);
        add(L"Microsoft PowerPoint Presentation", Command::NewPowerPoint, IconId::NewPowerPoint, false, false, false);
        add(L"Microsoft Excel Worksheet", Command::NewExcel, IconId::NewExcel, false, false, false);
        add(L"Compressed (zipped) Folder", Command::NewZipFolder, IconId::NewZipFolder, false, false, can_create);
        add(L"Text Document", Command::NewText, IconId::NewText, false, false, can_create);
        break;
    }
    case MenuKind::More: {
        // Logical order: selection commands, current-folder actions, item actions, then app
        // options (Folder Options directly in this dropdown) and About.
        add(L"Select all", Command::MoreSelectAll, IconId::MoreSelectAll, false, false, count > 0);
        add(L"Select none", Command::MoreSelectNone, IconId::MoreSelectNone, false, false, selected > 0);
        add(L"Invert selection", Command::MoreInvert, IconId::MoreInvert, false, false, count > 0);
        add_sep();
        add(L"Copy path", Command::MoreCopyPath, IconId::MoreCopyPath, false, false, !this_pc && !recycle_bin);
        const bool folder_pinned = !this_pc && !recycle_bin &&
            std::any_of(pinned_.begin(), pinned_.end(),
                        [&](const std::wstring& p) { return core::iequals(p, t.path); });
        add(folder_pinned ? L"Unpin from Quick access" : L"Pin to Quick access", Command::MoreFavorite,
            IconId::MoreFavorite, folder_pinned, false, !this_pc && !recycle_bin);
        add_sep();
        add(L"Compress to ZIP file", Command::MoreCompressZip, IconId::MoreZip, false, false,
            !this_pc && !recycle_bin && selected > 0);
        add(L"Properties", Command::MoreProperties, IconId::MoreProperties, false, false,
            (!this_pc && !recycle_bin) || selected > 0);
        add_sep();
        add(L"Folder Options...", Command::MoreFolderOptions, IconId::MoreOptions);
        add_sub(L"Options", MenuKind::MoreOptions, IconId::MoreOptions);
        add_sep();
        add(L"About", Command::MoreSettings, IconId::MoreOptions);
        break;
    }
    case MenuKind::MoreOptions: {
        const bool walls_ok = !platform_.is_dev();
        add(L"Refresh", Command::MoreRefresh);
        add(L"Open in Windows Explorer", Command::MoreOpenInExplorer);
        add_sep();
        add(L"Use LightExplorer as default file manager", Command::MoreDefaultManager,
            IconId::None, platform_.shell_default_manager(), false, walls_ok);
        items.back().toggle = true;
        add(L"Show LightExplorer in taskbar", Command::MoreShowInTaskbar,
            IconId::None, show_in_taskbar_, false, true);
        items.back().toggle = true;
        add(L"Windows 11 context menu", Command::ToggleContextMenuModern,
            IconId::None, context_menu_modern_, false, true);
        items.back().toggle = true;
        // Single unified Explorer-context toggle: registers the canonical "Open in LightExplorer"
        // shell verb for Windows Explorer and shows the opposite "Open in Windows Explorer" in-app.
        add(L"Open in other Explorer (context menu)", Command::MoreShowInExplorerEntry,
            IconId::None, show_in_explorer_entry_, false, walls_ok);
        items.back().toggle = true;
        break;
    }
    case MenuKind::EditContext: {
        // Windows 11-style text edit menu: Cut / Copy / Paste / Select All with right-aligned
        // shortcut hints and honest enablement (Cut/Copy need a text selection, Paste needs
        // clipboard text, Select All needs a non-empty field).
        std::wstring clip;
        const bool has_selection = active_edit_selection_active();
        const bool can_paste = platform_.get_clipboard_text(clip) && !clean_single_line_text(clip).empty();
        add(L"Cut", Command::EditCut, IconId::None, false, false, has_selection);
        items.back().shortcut = L"Ctrl+X";
        add(L"Copy", Command::EditCopy, IconId::None, false, false, has_selection);
        items.back().shortcut = L"Ctrl+C";
        add_sep();
        add(L"Paste", Command::EditPaste, IconId::None, false, false, can_paste);
        items.back().shortcut = L"Ctrl+V";
        add_sep();
        add(L"Select All", Command::EditSelectAll, IconId::None, false, false, active_edit_has_text());
        items.back().shortcut = L"Ctrl+A";
        break;
    }
    case MenuKind::Context: {
        if (recycle_bin) {
            const auto bin_entries = selected_entries();
            if (bin_entries.empty()) {
                add_sub(L"View", MenuKind::View, modern_context ? IconId::CtxView : IconId::None);
                add_sub(L"Sort by", MenuKind::Sort, modern_context ? IconId::CtxSort : IconId::None);
                add_sub(L"Group by", MenuKind::GroupSub, modern_context ? IconId::CtxGroup : IconId::None);
                add(L"Refresh", Command::MoreRefresh, modern_context ? IconId::CtxRefresh : IconId::None);
                add_sep();
                add(L"Restore all items", Command::CtxRestoreAllRecycle,
                    modern_context ? IconId::CtxUndo : IconId::None, false, false, count > 0);
                add(L"Empty Recycle Bin", Command::CtxEmptyRecycle,
                    modern_context ? IconId::CmdDelete : IconId::None, false, false, count > 0);
            } else {
                add(L"Restore", Command::CtxRestoreRecycle,
                    modern_context ? IconId::CtxUndo : IconId::None, false, false, true, true);
                add_sep();
                add(L"Delete permanently", Command::CtxDeleteRecycle,
                    modern_context ? IconId::CmdDelete : IconId::None);
            }
            if (show_in_explorer_entry_) {
                add_sep();
                add(core::kOpenInWindowsExplorerLabel, Command::CtxShowInExplorer,
                    modern_context ? IconId::CtxOpen : IconId::None);
            }
            break;
        }
        // Real shell IContextMenu entries (enumerated by the platform) render in our classic
        // metrics popup; fall back to built-in items when enumeration fails / DEV / harness.
        auto trim_separators = [](std::vector<MenuItem>& list) {
            while (!list.empty() && list.front().kind == MenuItem::Kind::Separator)
                list.erase(list.begin());
            while (!list.empty() && list.back().kind == MenuItem::Kind::Separator)
                list.pop_back();
        };
        // Win11 modern menu: own/OS items carry line icons + shortcuts; third-party shell
        // entries keep their own 16 px app icons. Classic keeps its untouched layout.
        auto decorate_modern_items = [&](std::vector<MenuItem>& list) {
            for (MenuItem& it : list) {
                if (it.kind != MenuItem::Kind::Item)
                    continue;
                const bool has_icon = it.icon != IconId::None || it.shell_icon_w > 0;
                struct Decor {
                    const wchar_t* label;
                    IconId icon;
                    const wchar_t* shortcut;
                };
                static const Decor kDecor[] = {
                    { L"Open", IconId::CtxOpen, L"Enter" },
                    { L"Open in new tab", IconId::CtxOpen, nullptr },
                    { L"Open in new window", IconId::CtxOpen, nullptr },
                    { L"Open with", IconId::CtxOpenWith, nullptr },
                    { L"Pin to Quick access", IconId::ContextPin, nullptr },
                    { L"Unpin from Quick access", IconId::ContextPin, nullptr },
                    { L"Run as administrator", IconId::ContextShield, nullptr },
                    { L"Edit in Notepad", IconId::NewText, nullptr },
                    { L"Open in Terminal", IconId::CtxTerminal, nullptr },
                    { L"Compress to ZIP file", IconId::MoreZip, nullptr },
                    { L"Copy as path", IconId::MoreCopyPath, L"Ctrl+Shift+C" },
                    { L"Share", IconId::ContextShare, nullptr },
                    { L"Send to", IconId::CtxOpen, nullptr },
                    { L"Cut", IconId::CmdCut, nullptr },
                    { L"Copy", IconId::CmdCopy, nullptr },
                    { L"Create shortcut", IconId::NewShortcut, nullptr },
                    { L"Delete", IconId::CmdDelete, nullptr },
                    { L"Rename", IconId::CmdRename, nullptr },
                    { L"Undo Delete", IconId::CtxUndo, L"Ctrl+Z" },
                    { L"Properties", IconId::CtxProperties, L"Alt+Enter" },
                    { L"Paste", IconId::CmdPaste, nullptr },
                    { L"New", IconId::CtxNew, nullptr },
                    { L"Refresh", IconId::CtxRefresh, nullptr },
                    { L"Extract All...", IconId::ContextExtract, nullptr },
                    { L"Extract here", IconId::ContextExtract, nullptr },
                    { L"Add to Favorites", IconId::MoreFavorite, nullptr },
                };
                for (const Decor& d : kDecor) {
                    if (!core::iequals(it.label, d.label))
                        continue;
                    if (!has_icon)
                        it.icon = d.icon;
                    if (d.shortcut && it.shortcut.empty())
                        it.shortcut = d.shortcut;
                    break;
                }
            }
        };
        auto append_show_more_options = [&]() {
            if (!items.empty())
                add_sep();
            add(L"Show more options", Command::CtxShowMoreOptions, IconId::CtxShowMore);
        };
        // LightExplorer opens this menu: the opposite Explorer entry is "Open in Windows
        // Explorer" only; every cross-Explorer shell verb is stripped so duplicates never show.
        auto append_show_windows_explorer = [&]() {
            if (!show_in_explorer_entry_)
                return;
            if (!items.empty())
                add_sep();
            add(core::kOpenInWindowsExplorerLabel, Command::CtxShowInExplorer,
                modern_context ? IconId::CtxOpen : IconId::None);
        };
        auto strip_opposite_explorer_entry = [](std::vector<MenuItem>& list) {
            // Remove EVERY cross-Explorer entry (legacy and current aliases from shell verbs)
            // so the owner appends exactly one opposite entry when enabled.
            list.erase(std::remove_if(list.begin(), list.end(),
                                      [](const MenuItem& it) {
                                          return it.kind == MenuItem::Kind::Item &&
                                                 core::is_cross_explorer_entry_label(it.label);
                                      }),
                       list.end());
        };
        // Win11 modern file menu is curated, not the classic verb dump: top-bar commands
        // (Cut/Copy/Rename/Share/Delete) and classic-only verbs (Send to/Create shortcut/
        // Restore previous versions/Give access to) live in "Show more options". System items
        // come first, third-party apps grouped at the end before Show more options.
        auto simplify_modern_file = [&](std::vector<MenuItem>& list) {
            static const wchar_t* kMoveToClassic[] = {
                L"Cut", L"Copy", L"Rename", L"Share", L"Delete", L"Create shortcut",
                L"Send to", L"Restore previous versions", L"Give access to",
                // Legacy IContextMenu-only verbs that Windows 11 keeps under "Show more options".
                L"MediaInfo", L"Add to Windows Media Player Legacy list",
                L"Play with Windows Media Player Legacy", L"Open with RSCode", L"Open with Code",
                L"Cast to Device", L"7-Zip", L"Scan with Microsoft Defender...", L"AIMP",
            };
            std::vector<MenuItem> system;
            for (MenuItem& it : list) {
                if (it.kind != MenuItem::Kind::Item)
                    continue;
                bool classic_only = false;
                for (const wchar_t* label : kMoveToClassic) {
                    if (core::iequals(it.label, label)) {
                        classic_only = true;
                        break;
                    }
                }
                if (classic_only)
                    continue;
                static const wchar_t* kSystem[] = {
                    L"Open", L"Open with", L"Open in new tab", L"Open in new window",
                    L"Open in Terminal", L"Pin to Quick access", L"Unpin from Quick access",
                    L"Run as administrator", L"Compress to ZIP file", L"Copy as path",
                    L"Properties", L"Set as desktop background", L"Rotate right", L"Rotate left",
                    L"Extract All...", L"Extract here", L"Send to My Phone", L"Share with",
                    L"Add to Favorites",
                };
                bool is_system = false;
                for (const wchar_t* label : kSystem) {
                    if (core::iequals(it.label, label)) {
                        is_system = true;
                        break;
                    }
                }
                // Third-party/classic-only shell verbs (WinRAR, LightCompressor, LightTaskMgr,
                // Open with Code/Visual Studio, Git, RSCode, 7-Zip, ...) stay under Show more options.
                if (is_system)
                    system.push_back(std::move(it));
            }
            // Keep Open at the very front if present.
            for (size_t i = 0; i < system.size(); ++i) {
                if (core::iequals(system[i].label, L"Open")) {
                    if (i != 0) {
                        MenuItem open = std::move(system[i]);
                        system.erase(system.begin() + static_cast<long long>(i));
                        system.insert(system.begin(), std::move(open));
                    }
                    break;
                }
            }
            list.clear();
            for (auto& it : system)
                list.push_back(std::move(it));
        };
        const auto entries = selected_entries();
        if (entries.empty()) {
            // Folder background menu. Ours: View, Sort by, Group by, Refresh. Then the real
            // folder IContextMenu entries ordered like Explorer: Customize this folder... |
            // Paste, Undo (only when undoable), shell extensions | Add a network location
            // (This PC only) | Give access to | New | Properties. DEV/harness/empty shell
            // fall back to built-in items with the same ordering.
            const bool this_pc = core::is_this_pc(t.path);
            add_sub(L"View", MenuKind::View, modern_context ? IconId::CtxView : IconId::None);
            add_sub(L"Sort by", MenuKind::Sort, modern_context ? IconId::CtxSort : IconId::None);
            add_sub(L"Group by", MenuKind::GroupSub, modern_context ? IconId::CtxGroup : IconId::None);
            add(L"Refresh", Command::MoreRefresh, modern_context ? IconId::CtxRefresh : IconId::None);

            std::vector<MenuItem> shell_items;
            if (shell_menu_active_ && !shell_entries_.empty()) {
                convert_shell_menu_entries(shell_entries_, shell_items, {});
                strip_opposite_explorer_entry(shell_items);
                trim_separators(shell_items);
            }
            auto label_eq = [](const std::wstring& a, const wchar_t* b) {
                return core::iequals(a, std::wstring(b));
            };
            auto label_starts = [](const std::wstring& a, const wchar_t* b) {
                const std::wstring prefix(b);
                return a.size() >= prefix.size() &&
                       core::iequals(a.substr(0, prefix.size()), prefix);
            };
            std::vector<MenuItem> customize_items, paste_items, undo_items, extension_items,
                network_items, give_items, new_items, prop_items;
            bool has_paste = false, has_undo = false, has_network = false, has_new = false,
                 has_props = false;
            for (auto& si : shell_items) {
                if (si.kind == MenuItem::Kind::Separator)
                    continue;
                if (label_starts(si.label, L"Customize this folder")) {
                    customize_items.push_back(std::move(si));
                } else if (label_starts(si.label, L"Paste")) {
                    paste_items.push_back(std::move(si));
                    has_paste = true;
                } else if (label_starts(si.label, L"Undo")) {
                    undo_items.push_back(std::move(si));
                    has_undo = true;
                } else if (label_eq(si.label, L"Give access to")) {
                    give_items.push_back(std::move(si));
                } else if (label_eq(si.label, L"New")) {
                    new_items.push_back(std::move(si));
                    has_new = true;
                } else if (label_eq(si.label, L"Properties")) {
                    prop_items.push_back(std::move(si));
                    has_props = true;
                } else if (label_eq(si.label, L"Add a network location")) {
                    if (this_pc) {
                        network_items.push_back(std::move(si));
                        has_network = true;
                    }
                } else if (label_eq(si.label, L"View") || label_eq(si.label, L"Sort by") ||
                           label_eq(si.label, L"Group by") || label_eq(si.label, L"Refresh")) {
                    // Already provided by our top section.
                } else {
                    extension_items.push_back(std::move(si));
                }
            }
            auto make_item = [](const wchar_t* label, Command cmd, bool enabled) {
                MenuItem it;
                it.kind = MenuItem::Kind::Item;
                it.label = label;
                it.command = cmd;
                it.enabled = enabled;
                return it;
            };
            if (!has_paste && !this_pc)
                paste_items.push_back(make_item(L"Paste", Command::CtxPaste, cmd_paste_enabled()));
            if (!has_undo && platform_.can_undo_delete()) {
                MenuItem undo = make_item(L"Undo Delete", Command::CtxUndoDelete, true);
                undo.shortcut = L"Ctrl+Z";
                undo_items.push_back(std::move(undo));
            }
            if (this_pc && !has_network) {
                MenuItem net;
                net.kind = MenuItem::Kind::Item;
                net.label = L"Add a network location";
                net.command = Command::CtxAddNetworkLocation;
                network_items.push_back(std::move(net));
            }
            if (!this_pc && !has_new) {
                MenuItem it;
                it.kind = MenuItem::Kind::Item;
                it.label = L"New";
                it.submenu = MenuKind::New;
                new_items.push_back(std::move(it));
            }
            if (!has_props)
                prop_items.push_back(make_item(L"Properties", Command::CtxProperties, !this_pc));

            if (modern_context) {
                // Win11 modern folder background: curated standard commands only
                // (View / Sort by / Group by / Refresh | Paste / Undo Delete / New / Properties /
                // Open in Terminal) + Show more options. All other real shell IContextMenu entries
                // (third-party verbs, submenus, Customize, Give access to, Add a network location)
                // stay only under Show more options (full classic shell menu).
                std::vector<MenuItem> middle;
                for (auto& it : paste_items) middle.push_back(std::move(it));
                for (auto& it : undo_items) middle.push_back(std::move(it));
                for (auto& it : new_items) middle.push_back(std::move(it));
                for (auto& it : prop_items) middle.push_back(std::move(it));
                for (auto it = extension_items.begin(); it != extension_items.end();) {
                    if (it->kind != MenuItem::Kind::Separator &&
                        core::iequals(it->label, L"Open in Terminal")) {
                        middle.push_back(std::move(*it));
                        it = extension_items.erase(it);
                    } else {
                        ++it;
                    }
                }
                decorate_modern_items(middle);
                if (!middle.empty()) {
                    add_sep();
                    for (auto& it : middle) items.push_back(std::move(it));
                }
                append_show_windows_explorer();
                append_show_more_options();
                break;
            }
            auto append_group = [&](std::vector<MenuItem>& group) {
                if (group.empty())
                    return;
                if (!items.empty())
                    add_sep();
                for (auto& it : group)
                    items.push_back(std::move(it));
            };
            append_group(customize_items);
            std::vector<MenuItem> shell_group;
            for (auto& it : paste_items) shell_group.push_back(std::move(it));
            for (auto& it : undo_items) shell_group.push_back(std::move(it));
            for (auto& it : extension_items) shell_group.push_back(std::move(it));
            append_group(shell_group);
            append_group(network_items);
            append_group(give_items);
            append_group(new_items);
            append_group(prop_items);
            append_show_windows_explorer();
            break;
        }
        if (shell_menu_active_ && !shell_entries_.empty()) {
            convert_shell_menu_entries(shell_entries_, items, {});
            strip_opposite_explorer_entry(items);
            trim_separators(items);
            // Double-click/default action "Open" belongs first and bold in the classic menu.
            for (size_t oi = 0; oi < items.size(); ++oi) {
                if (items[oi].kind == MenuItem::Kind::Item && core::iequals(items[oi].label, L"Open")) {
                    if (oi != 0) {
                        MenuItem open_item = std::move(items[oi]);
                        items.erase(items.begin() + static_cast<long long>(oi));
                        items.insert(items.begin(), std::move(open_item));
                    }
                    items[0].bold = true;
                    trim_separators(items);
                    break;
                }
            }
            if (!items.empty()) {
                if (modern_context) {
                    simplify_modern_file(items);
                    decorate_modern_items(items);
                    append_show_windows_explorer();
                    append_show_more_options();
                } else {
                    append_show_windows_explorer();
                }
                break;
            }
            items.clear();
        }
        // Built-in fallback file/folder context menu (used only when real shell IContextMenu
        // enumeration is unavailable / DEV / harness): bold Open first, contextual type-specific
        // verbs, then Copy as path / Share / Send to, Cut / Copy, Create shortcut, Delete /
        // Rename, Properties. No "Show more options" wrapper.
        const bool single = entries.size() == 1;
        const core::FileEntry* e = entries[0];
        const bool is_dir = single && e->is_dir;
        const bool is_drive = single && e->is_drive;
        const bool is_image = single && e->is_image && !e->is_dir;
        const bool is_zip = single && !e->is_dir && core::is_archive_file(e->name);
        const bool is_exe = single && !e->is_dir && core::extension_lower(e->name) == L".exe";
        const bool is_text = single && !e->is_dir && (e->is_text || core::is_text_file(e->name));
        const bool any_path = std::any_of(entries.begin(), entries.end(),
                                          [](const core::FileEntry* x) { return !x->is_drive; });
        const bool can_modify = any_path && !is_drive;
        const bool can_run_elevated = is_exe && !platform_.is_dev();

        add(L"Open", Command::CtxOpen, IconId::None, false, false, true, true);
        if (is_dir) {
            add(L"Open in new tab", Command::CtxOpenNewTab);
            add(L"Open in new window", Command::CtxOpenNewWindow);
        }
        if (single && !is_drive) {
            const bool is_pinned_visible =
                std::any_of(pinned_.begin(), pinned_.end(), [&](const std::wstring& p) {
                    return core::iequals(p, e->path);
                });
            if (is_pinned_visible)
                add(L"Unpin from Quick access", Command::CtxUnpinSelectedQuickAccess);
            else
                add(L"Pin to Quick access", Command::CtxPinFavorite);
        }
        if (is_exe)
            add(L"Run as administrator", Command::CtxRunAsAdmin, IconId::None, false, false, can_run_elevated);
        if (is_text)
            add(L"Edit in Notepad", Command::CtxEditNotepad);
        if (is_image) {
            add(L"Set as desktop background", Command::CtxSetBackground);
            add(L"Rotate right", Command::CtxRotateRight);
            add(L"Rotate left", Command::CtxRotateLeft);
        }
        if (is_zip) {
            add(L"Extract All...", Command::CtxExtractAll);
            add(L"Extract here", Command::CtxExtractHere);
        }
        if (single && !is_dir)
            add_sub(L"Open with", MenuKind::OpenWithSub);
        add_sep();
        if (single && !is_dir)
            add(L"Compress to ZIP file", Command::CtxCompressZip, IconId::None, false, false, true);
        add(L"Copy as path", Command::CtxCopyPath, IconId::None, false, false, can_modify);
        add(L"Share", Command::CtxShare, IconId::None, false, false, can_modify);
        add_sub(L"Send to", MenuKind::SendToSub, IconId::None, can_modify);
        add_sep();
        add(L"Cut", Command::CtxCut, IconId::None, false, false, can_modify);
        add(L"Copy", Command::CtxCopy, IconId::None, false, false, can_modify);
        add_sep();
        add(L"Create shortcut", Command::CtxCreateShortcut, IconId::None, false, false, can_modify);
        add_sep();
        add(L"Delete", Command::CtxDelete, IconId::None, false, false, can_modify);
        add(L"Rename", Command::CtxRename, IconId::None, false, false, single && can_modify);
        add_sep();
        add(L"Properties", Command::CtxProperties, IconId::None, false, false, single);
        if (modern_context) {
            simplify_modern_file(items);
            decorate_modern_items(items);
            append_show_windows_explorer();
            append_show_more_options();
        } else {
            append_show_windows_explorer();
        }
        break;
    }
    case MenuKind::NavContext:
        if (!nav_context_path_.empty()) {
            const std::wstring& np = nav_context_path_;
            const bool virtual_path = np.size() >= 2 && np[0] == L':' && np[1] == L':';
            const bool can_navigate = !virtual_path || core::is_this_pc(np) || core::is_recycle_bin_path(np);
            const bool is_pinned = std::any_of(pinned_.begin(), pinned_.end(),
                                               [&](const std::wstring& p) { return core::iequals(p, np); });
            add(L"Open", Command::CtxNavOpen, IconId::None, false, false, true, true);
            if (!nav_context_is_file_ && can_navigate) {
                add(L"Open in new tab", Command::CtxNavOpenNewTab);
                add(L"Open in new window", Command::CtxNavOpenNewWindow);
            }
            if (!nav_context_is_default_ && can_navigate && !core::parent_path(np).empty())
                add(L"Open file location", Command::CtxNavOpenLocation);
            add_sep();
            if (!virtual_path)
                add(L"Copy path", Command::CtxNavCopyPath);
            if (nav_context_is_quick_ || is_pinned)
                add(L"Unpin from Quick access", Command::CtxUnpinQuickAccess);
            else if (!virtual_path && !core::is_this_pc(np) && !core::is_recycle_bin_path(np) &&
                     !nav_context_is_file_)
                add(L"Pin to Quick access", Command::CtxNavPinQuickAccess);
            if (!virtual_path) {
                add_sep();
                add(L"Properties", Command::CtxNavProperties);
            }
        }
        break;
    case MenuKind::NavRestoreContext:
        add(L"Restore Quick access defaults", Command::CtxRestoreQuickDefaults);
        break;
    case MenuKind::TabContext: {
        const int idx = tab_context_index_;
        const bool valid = idx >= 0 && static_cast<size_t>(idx) < tabs_.size();
        add(L"Close tab", Command::TabClose, IconId::None, false, false, valid);
        add(L"Close other tabs", Command::TabCloseOthers, IconId::None, false, false,
            valid && tabs_.size() > 1);
        add(L"Close tabs to the right", Command::TabCloseRight, IconId::None, false, false,
            valid && static_cast<size_t>(idx + 1) < tabs_.size());
        add_sep();
        add(L"Duplicate tab", Command::TabDuplicate, IconId::None, false, false, valid);
        add(L"Reopen closed tab", Command::TabReopen, IconId::None, false, false,
            !closed_tabs_.empty() && tabs_.size() < 24);
        break;
    }
    case MenuKind::OpenWithSub:
        add(L"Choose another app", Command::CtxOpenWith);
        add(L"Notepad", Command::CtxEditNotepad);
        break;
    case MenuKind::SendToSub: {
        const auto entries = selected_entries();
        const bool can_send = std::any_of(entries.begin(), entries.end(),
                                          [](const core::FileEntry* x) { return !x->is_drive; });
        add(L"Desktop", Command::CtxSendDesktop, IconId::None, false, false, can_send);
        add(L"Documents", Command::CtxSendDocuments, IconId::None, false, false, can_send);
        add(L"Compressed (zipped) folder", Command::CtxSendZip, IconId::None, false, false, can_send);
        break;
    }
    case MenuKind::ColumnHeader: {
        add(L"Size Column to Fit", Command::ColumnSizeToFit);
        add(L"Size All Columns to Fit", Command::ColumnSizeAllToFit);
        add(L"Default (fit all columns)", Command::ColumnDefaultFit);
        add_sep();
        const int main_last = static_cast<int>(core::ColumnId::Title);
        for (const core::ColumnPref& pref : columns_) {
            if (pref.id < 0 ||
                (pref.id > main_last && pref.id != static_cast<int>(core::ColumnId::FolderSize)))
                continue;
            const core::ColumnId id = static_cast<core::ColumnId>(pref.id);
            const bool is_name = id == core::ColumnId::Name;
            const std::wstring header_label = column_header_label(id);
            add(header_label.c_str(), Command::ColumnToggle, IconId::None, pref.visible, false, !is_name);
            items.back().data = pref.id;
        }
        add_sep();
        add(L"More\u2026", Command::ColumnMore);
        break;
    }
    case MenuKind::RightDragDrop: {
        const bool has = !right_drag_drop_paths_.empty();
        if (right_drag_drop_recycle_) {
            add(L"Move here", Command::RightDragMove, IconId::None, false, false, has);
            add_sep();
            add(L"Cancel", Command::RightDragCancel);
        } else if (right_drag_drop_sidebar_) {
            add(L"Pin here", Command::RightDragPin, IconId::None, false, false, has);
            add_sep();
            add(L"Cancel", Command::RightDragCancel);
        } else {
            const bool can_drop = has && !right_drag_drop_dest_.empty();
            add(L"Copy here", Command::RightDragCopy, IconId::None, false, false, can_drop);
            add(L"Move here", Command::RightDragMove, IconId::None, false, false, can_drop);
            add(L"Create shortcut here", Command::RightDragLink, IconId::None, false, false, can_drop);
            add_sep();
            add(L"Cancel", Command::RightDragCancel);
        }
        break;
    }
    case MenuKind::CrumbDrop: {
        for (size_t i = 0; i < crumb_drop_paths_.size(); ++i) {
            const std::wstring& p = crumb_drop_paths_[i];
            std::wstring label;
            if (core::is_drive_root(p) && !core::is_this_pc(p))
                label = drive_display_for(p);
            else if (p.rfind(L"::", 0) == 0)
                label = p;
            else
                label = core::file_name(p);
            if (label.empty())
                continue;
            MenuItem it;
            it.kind = MenuItem::Kind::Item;
            it.label = label;
            it.command = Command::CrumbOpen;
            it.data = static_cast<int>(i);
            it.radio = true;
            it.checked = !crumb_drop_current_.empty() && core::iequals(p, crumb_drop_current_);
            it.enabled = true;
            items.push_back(std::move(it));
        }
        break;
    }
    default:
        break;
    }
    return items;
}

bool ExplorerApp::cmd_empty_bin_enabled() const
{
    return !tabs_.empty() && core::is_recycle_bin_path(tab().path) &&
           !tab().arrangement.items.empty();
}

bool ExplorerApp::cmd_restore_all_enabled() const
{
    return !tabs_.empty() && core::is_recycle_bin_path(tab().path) &&
           !tab().arrangement.items.empty();
}

void ExplorerApp::cmd_empty_recycle_bin()
{
    if (tabs_.empty() || !core::is_recycle_bin_path(tab().path))
        return;
    close_menus();
    hover_ = Hit{};
    const core::OpResult r = platform_.empty_recycle_bin();
    if (r.cancelled) {
        set_notice(L"Empty Recycle Bin canceled.");
    } else if (!r.ok) {
        report_operation_error(L"Empty Recycle Bin failed",
                               r.error.empty() ? L"The Recycle Bin could not be emptied." : r.error);
    } else {
        set_notice(L"Recycle Bin emptied.");
    }
    pending_select_.clear();
    load_tab(active_);
    relayout();
    invalidate();
}

void ExplorerApp::cmd_restore_all_recycle()
{
    if (tabs_.empty() || !core::is_recycle_bin_path(tab().path))
        return;
    std::vector<std::wstring> paths;
    for (const auto& e : tab().entries) {
        if (!e.path.empty())
            paths.push_back(e.path);
    }
    if (paths.empty())
        return;
    const size_t count = paths.size();
    close_menus();
    hover_ = Hit{};
    const core::OpResult r = platform_.restore_recycle_items(paths);
    if (r.cancelled) {
        set_notice(L"Restore canceled.");
    } else if (!r.ok) {
        report_operation_error(L"Restore failed",
                               r.error.empty() ? L"The selected items could not be restored." : r.error);
    } else {
        const std::wstring items = count == 1 ? L"1 item" : std::to_wstring(count) + L" items";
        set_notice(L"Restored " + items + L".");
    }
    pending_select_.clear();
    load_tab(active_);
    relayout();
    invalidate();
}

void ExplorerApp::cmd_restore_recycle_selected()
{
    if (tabs_.empty() || !core::is_recycle_bin_path(tab().path))
        return;
    const auto entries = selected_entries();
    std::vector<std::wstring> paths;
    for (const auto* e : entries)
        if (!e->path.empty())
            paths.push_back(e->path);
    if (paths.empty())
        return;
    const size_t count = paths.size();
    close_menus();
    hover_ = Hit{};
    const core::OpResult r = platform_.restore_recycle_items(paths);
    if (r.cancelled) {
        set_notice(L"Restore canceled.");
    } else if (!r.ok) {
        report_operation_error(L"Restore failed",
                               r.error.empty() ? L"The selected items could not be restored." : r.error);
    } else {
        const std::wstring items = count == 1 ? L"1 item" : std::to_wstring(count) + L" items";
        set_notice(L"Restored " + items + L".");
    }
    pending_select_.clear();
    load_tab(active_);
    relayout();
    invalidate();
}

void ExplorerApp::cmd_delete_recycle_selected()
{
    if (tabs_.empty() || !core::is_recycle_bin_path(tab().path))
        return;
    const auto entries = selected_entries();
    std::vector<std::wstring> paths;
    for (const auto* e : entries)
        if (!e->path.empty())
            paths.push_back(e->path);
    if (paths.empty())
        return;
    const size_t count = paths.size();
    close_menus();
    hover_ = Hit{};
    const core::OpResult r = platform_.delete_recycle_items(paths);
    if (r.cancelled) {
        set_notice(L"Delete canceled.");
    } else if (!r.ok) {
        report_operation_error(L"Delete failed",
                               r.error.empty() ? L"The selected items could not be deleted." : r.error);
    } else {
        const std::wstring items = count == 1 ? L"1 item" : std::to_wstring(count) + L" items";
        set_notice(L"Permanently deleted " + items);
    }
    pending_select_.clear();
    load_tab(active_);
    relayout();
    invalidate();
}

void ExplorerApp::execute_command(Command command, int data)
{
    DIAG_DEBUG("ui", "command", L"command=%d data=%d", static_cast<int>(command), data);
    switch (command) {
    case Command::ViewExtraLarge: set_view(core::ViewMode::ExtraLarge); break;
    case Command::ViewLarge: set_view(core::ViewMode::Large); break;
    case Command::ViewMedium: set_view(core::ViewMode::Medium); break;
    case Command::ViewSmall: set_view(core::ViewMode::Small); break;
    case Command::ViewList: set_view(core::ViewMode::List); break;
    case Command::ViewDetails: set_view(core::ViewMode::Details); break;
    case Command::ViewTiles: set_view(core::ViewMode::Tiles); break;
    case Command::ViewContent: set_view(core::ViewMode::Content); break;
    case Command::ToggleDetailsPane: toggle_details_pane(); break;
    case Command::TogglePreviewPane: toggle_preview_pane(); break;
    case Command::TerminalPowerShell: select_terminal_mode(TerminalMode::PowerShell); break;
    case Command::TerminalPowerShellAdmin:
        select_terminal_mode(TerminalMode::PowerShellAdmin);
        break;
    case Command::TerminalTerminal:
        // "Terminal" is always embedded in the right pane (cmd.exe session), never wt.exe.
        select_terminal_mode(TerminalMode::Terminal);
        break;
    case Command::TerminalTerminalAdmin:
        select_terminal_mode(TerminalMode::TerminalAdmin);
        break;
    case Command::ToggleShowNavPane: toggle_nav_pane(); break;
    case Command::ToggleCompactView: toggle_compact_view(); break;
    case Command::ToggleItemCheckBoxes: toggle_item_check_boxes(); break;
    case Command::ToggleContextMenuModern: toggle_context_menu_modern(); break;
    case Command::ToggleShowHidden: toggle_hidden(); break;
    case Command::ToggleShowExtensions: toggle_extensions(); break;
    case Command::SortName: set_sort(core::SortField::Name); break;
    case Command::SortDateModified: set_sort(core::SortField::DateModified); break;
    case Command::SortType: set_sort(core::SortField::Type); break;
    case Command::SortSize: set_sort(core::SortField::Size); break;
    case Command::SortDateCreated: set_sort(core::SortField::DateCreated); break;
    case Command::SortDateDeleted: set_sort(core::SortField::DateDeleted); break;
    case Command::SortOriginalLocation: set_sort(core::SortField::OriginalLocation); break;
    case Command::SortAscending: set_sort_dir(core::SortDirection::Ascending); break;
    case Command::SortDescending: set_sort_dir(core::SortDirection::Descending); break;
    case Command::GroupNone: set_group(core::GroupField::None); break;
    case Command::GroupName: set_group(core::GroupField::Name); break;
    case Command::GroupDateModified: set_group(core::GroupField::DateModified); break;
    case Command::GroupType: set_group(core::GroupField::Type); break;
    case Command::GroupSize: set_group(core::GroupField::Size); break;
    case Command::GroupDateCreated: set_group(core::GroupField::DateCreated); break;
    case Command::NewFolder: cmd_new_folder(); break;
    case Command::NewShortcut: cmd_new_shortcut(); break;
    case Command::NewText: cmd_new_text(); break;
    case Command::NewBitmap: cmd_new_bitmap(); break;
    case Command::NewZipFolder: cmd_new_zip_folder(); break;
    case Command::MoreCompressZip:
    case Command::CtxCompressZip: cmd_compress_selected(); break;
    case Command::MoreFavorite: cmd_add_favorite(); break;
    case Command::MoreCopyPath:
    case Command::CtxCopyPath: cmd_copy_path(); break;
    case Command::MoreSelectAll:
        if (!tabs_.empty()) {
            TabState& t = tab();
            core::select_all_items(t.selected, static_cast<int>(t.arrangement.items.size()));
            t.anchor = t.arrangement.items.empty() ? -1 : 0;
            update_preview_text();
            relayout();
            invalidate();
        }
        break;
    case Command::MoreSelectNone: cmd_select_none(); break;
    case Command::MoreInvert: cmd_invert_selection(); break;
    case Command::MoreRefresh: refresh(); break;
    case Command::MoreOpenInExplorer: show_in_explorer_selected(); break;
    case Command::MoreDefaultManager: {
        const bool want = !platform_.shell_default_manager();
        core::OpResult r = platform_.set_shell_integration(show_in_explorer_entry_, want);
        if (r.ok && platform_.shell_default_manager() != want) {
            r.ok = false;
            r.error = L"Windows did not keep the default file manager change.";
        }
        if (!r.ok) {
            report_operation_error(L"Explorer integration failed",
                                   r.error.empty() ? L"Could not update the default file manager." : r.error);
            break;
        }
        const core::OpResult pin = platform_.set_taskbar_integration(want);
        if (!pin.ok) {
            // Folder/drive defaults were applied, but Windows blocked the taskbar shortcut change.
            report_operation_error(
                L"Taskbar shortcut needs one manual step",
                std::wstring(want ? L"LightExplorer is now the default file manager. "
                                  : L"Windows Explorer is the default file manager. ") +
                    (pin.error.empty()
                         ? L"Right-click LightExplorer in Start and choose Pin to taskbar."
                         : pin.error));
        } else {
            set_notice(want ? L"LightExplorer is now the default file manager."
                            : L"Restored Windows Explorer as the default file manager.");
        }
        break;
    }
    case Command::MoreShowInExplorerEntry: {
        const bool want = !show_in_explorer_entry_;
        const core::OpResult r = platform_.set_shell_integration(want, platform_.shell_default_manager());
        if (r.ok && want != platform_.shell_folder_verb_registered()) {
            report_operation_error(L"Explorer integration failed",
                                   L"Windows did not keep the Explorer context entry change.");
            break;
        }
        if (!r.ok) {
            report_operation_error(L"Explorer integration failed",
                                   r.error.empty() ? L"Could not update the Explorer context entry." : r.error);
            break;
        }
        show_in_explorer_entry_ = want;
        persist_settings();
        set_notice(want ? L"Explorer context entries enabled."
                        : L"Explorer context entries disabled.");
        break;
    }
    case Command::MoreShowInTaskbar:
        show_in_taskbar_ = !show_in_taskbar_;
        platform_.save_settings(current_settings());
        if (on_taskbar_visibility_)
            on_taskbar_visibility_(show_in_taskbar_);
        set_notice(show_in_taskbar_ ? L"LightExplorer is shown in the taskbar."
                                    : L"LightExplorer is hidden from the taskbar.");
        break;
    case Command::CmdExtractAll:
    case Command::CtxExtractAll: cmd_extract_selected(); break;
    case Command::CmdStatusDetails: cmd_status_details(); break;
    case Command::CmdStatusLarge: cmd_status_large(); break;
    case Command::CtxUnpinQuickAccess:
        if (!nav_context_path_.empty())
            unpin_path(nav_context_path_);
        break;
    case Command::CtxUnpinSelectedQuickAccess: {
        const auto entries = selected_entries();
        if (!entries.empty())
            unpin_path(entries[0]->path);
        break;
    }
    case Command::CtxRestoreQuickDefaults:
        restore_quick_access_defaults();
        break;
    case Command::CtxNavOpen:
        if (!nav_context_path_.empty()) {
            if (nav_context_is_file_) {
                const core::OpResult r = platform_.open_path(nav_context_path_);
                if (!r.ok) {
                    report_operation_error(L"Unable to open item",
                                           r.error.empty() ? L"Windows could not open this item." : r.error);
                }
            } else {
                open_folder_target(nav_context_path_);
            }
        }
        break;
    case Command::CtxNavOpenLocation:
        if (!nav_context_path_.empty()) {
            const std::wstring parent = core::parent_path(nav_context_path_);
            if (!parent.empty()) {
                pending_select_.clear();
                pending_select_.push_back(nav_context_path_);
                open_folder_target(parent);
            }
        }
        break;
    case Command::CtxNavOpenNewTab:
        if (!nav_context_path_.empty() && !nav_context_is_file_)
            open_in_new_tab(nav_context_path_);
        break;
    case Command::CtxNavOpenNewWindow:
        if (!nav_context_path_.empty() && !nav_context_is_file_)
            platform_.open_new_window(nav_context_path_);
        break;
    case Command::CtxNavPinQuickAccess:
        if (!nav_context_path_.empty()) {
            add_pinned_path(nav_context_path_);
            set_notice(L"Pinned to Quick access.");
        }
        break;
    case Command::CtxNavCopyPath:
        if (!nav_context_path_.empty()) {
            if (platform_.set_clipboard_text(nav_context_path_))
                set_notice(L"Path copied to clipboard.");
            else
                report_operation_error(L"Copy path failed", L"Could not copy the path to the clipboard.");
        }
        break;
    case Command::CtxNavProperties:
        if (!nav_context_path_.empty())
            platform_.show_properties(nav_context_path_);
        break;
    case Command::TabClose:
        if (tab_context_index_ >= 0)
            close_tab(tab_context_index_);
        break;
    case Command::TabCloseOthers:
        if (tab_context_index_ >= 0 && static_cast<size_t>(tab_context_index_) < tabs_.size()) {
            int keep = tab_context_index_;
            while (tabs_.size() > 1) {
                const int victim = keep == 0 ? 1 : 0;
                if (!close_tab(victim))
                    break;
                if (victim < keep)
                    --keep;
            }
            if (!tabs_.empty() && keep >= 0 && static_cast<size_t>(keep) < tabs_.size() &&
                active_ != keep)
                activate_tab(keep);
        }
        break;
    case Command::TabCloseRight:
        if (tab_context_index_ >= 0) {
            for (int i = static_cast<int>(tabs_.size()) - 1; i > tab_context_index_; --i)
                close_tab(i);
        }
        break;
    case Command::TabDuplicate:
        if (tab_context_index_ >= 0 && static_cast<size_t>(tab_context_index_) < tabs_.size()) {
            if (active_ != tab_context_index_)
                activate_tab(tab_context_index_);
            if (!tabs_.empty())
                open_in_new_tab(tab().path);
        }
        break;
    case Command::TabReopen:
        reopen_closed_tab();
        break;
    case Command::CtxOpen:
    case Command::CtxOpenNewTab:
    case Command::CtxOpenNewWindow:
    case Command::CtxPinFavorite:
    case Command::CtxRunAsAdmin:
    case Command::CtxShare:
    case Command::CtxOpenWith:
    case Command::CtxCreateShortcut: {
        const auto entries = selected_entries();
        std::wstring target = (!entries.empty()) ? entries[0]->path : tab().path;
        if (core::is_recycle_bin_path(tab().path) && command != Command::CtxShare)
            break;
        if (command == Command::CtxOpen) open_selected();
        else if (command == Command::CtxOpenNewTab) {
            new_tab();
            navigate(target);
        } else if (command == Command::CtxOpenNewWindow) platform_.open_new_window(target);
        else if (command == Command::CtxPinFavorite) cmd_pin_selected();
        else if (command == Command::CtxRunAsAdmin) cmd_run_as_admin_selected();
        else if (command == Command::CtxShare) set_notice(L"Sharing is not available in this build.");
        else if (command == Command::CtxOpenWith) open_with_selected();
        else if (command == Command::CtxCreateShortcut) cmd_create_shortcut_selected();
        break;
    }
    case Command::EditCut: edit_copy_or_cut(true); break;
    case Command::EditCopy: edit_copy_or_cut(false); break;
    case Command::EditPaste: paste_text_into_active_edit(); break;
    case Command::EditSelectAll: edit_select_all(); break;
    case Command::CtxCopy: copy_selection(false); break;
    case Command::CtxCut: copy_selection(true); break;
    case Command::CtxPaste: paste_clipboard(); break;
    case Command::CtxShowMoreOptions: {
        const POINT anchor = context_anchor_;
        context_classic_override_ = true;
        open_menu(MenuKind::Context, anchor, true);
        break;
    }
    case Command::CtxRename: begin_rename(); break;
    case Command::CtxDelete: request_delete(false); break;
    case Command::EmptyRecycleBin:
    case Command::CtxEmptyRecycle: cmd_empty_recycle_bin(); break;
    case Command::RestoreAllRecycle:
    case Command::CtxRestoreAllRecycle: cmd_restore_all_recycle(); break;
    case Command::CtxRestoreRecycle: cmd_restore_recycle_selected(); break;
    case Command::CtxDeleteRecycle: cmd_delete_recycle_selected(); break;
    case Command::CtxShowInExplorer: show_in_explorer_selected(); break;
    case Command::CtxProperties:
    case Command::MoreProperties: properties_selected(); break;
    case Command::CtxSetBackground: set_background_selected(); break;
    case Command::CtxRotateLeft: rotate_selected(true); break;
    case Command::CtxRotateRight: rotate_selected(false); break;
    case Command::CtxUndoDelete: {
        const core::OpResult r = platform_.undo_delete();
        if (!r.ok) {
            report_operation_error(L"Undo Delete failed",
                                   r.error.empty() ? L"Nothing to undo." : r.error);
        } else {
            set_notice(L"Restored the deleted items.");
            pending_select_.clear();
            load_tab(active_);
        }
        relayout();
        invalidate();
        break;
    }
    case Command::CtxAddNetworkLocation: platform_.add_network_location(); break;
    case Command::CtxEditNotepad: cmd_edit_notepad(); break;
    case Command::CtxExtractHere: cmd_extract_here(); break;
    case Command::CtxSendDesktop: cmd_send_to(core::KnownFolder::Desktop); break;
    case Command::CtxSendDocuments: cmd_send_to(core::KnownFolder::Documents); break;
    case Command::CtxSendZip: cmd_compress_selected(); break;
    case Command::MoreSettings: open_settings(); break;
    case Command::MoreFolderOptions: open_folder_options(); break;
    case Command::ColumnSizeToFit: auto_fit_column(column_menu_target_); break;
    case Command::ColumnSizeAllToFit: auto_fit_all_columns(); break;
    case Command::ColumnDefaultFit: reset_default_columns(); break;
    case Command::ColumnToggle:
        if (data >= 0 && data < static_cast<int>(core::ColumnId::Count))
            toggle_column(static_cast<core::ColumnId>(data));
        break;
    case Command::ColumnMore: open_columns_dialog(); break;
    case Command::CtxShellCommand:
        if (data >= 0 && platform_.invoke_shell_context_menu_command(static_cast<uint32_t>(data)))
            refresh_with_selection();
        break;
    case Command::PickerOrganizeCut: copy_selection(true); break;
    case Command::PickerOrganizeCopy: copy_selection(false); break;
    case Command::PickerOrganizePaste: paste_clipboard(); break;
    case Command::PickerOrganizeRename: begin_rename(); break;
    case Command::PickerOrganizeDelete: request_delete(false); break;
    case Command::PickerOrganizeSelectAll:
        if (!tabs_.empty()) {
            TabState& t = tab();
            core::select_all_items(t.selected, static_cast<int>(t.arrangement.items.size()));
            t.anchor = t.arrangement.items.empty() ? -1 : 0;
            enforce_picker_single_selection();
            if (picker_mode_ != 0 && !picker_field_focus_)
                picker_update_field_from_selection();
            update_preview_text();
            relayout();
            invalidate();
        }
        break;
    case Command::PickerOrganizeRefresh: refresh(); break;
    case Command::PickerFilterSelect:
        if (!picker_request_.filters.empty() && data >= 0 &&
            static_cast<size_t>(data) < picker_request_.filters.size()) {
            picker_filter_index_ = data;
            rebuild_items(active_, true);
            update_preview_text();
            relayout();
            invalidate();
        }
        break;
    case Command::RightDragCopy:
    case Command::RightDragMove: {
        std::vector<std::wstring> paths = std::move(right_drag_drop_paths_);
        const std::wstring dest = right_drag_drop_dest_;
        const bool recycle = right_drag_drop_recycle_;
        const bool sidebar = right_drag_drop_sidebar_;
        right_drag_drop_paths_.clear();
        right_drag_drop_dest_.clear();
        right_drag_drop_sidebar_ = false;
        right_drag_drop_recycle_ = false;
        right_drag_drop_index_ = -1;
        if (recycle) {
            if (command == Command::RightDragMove)
                recycle_drop_paths(paths);
        } else if (!sidebar && !dest.empty()) {
            apply_drop_to_folder(paths, dest, command == Command::RightDragMove ? 2u : 1u);
        }
        break;
    }
    case Command::RightDragLink: {
        std::vector<std::wstring> paths = std::move(right_drag_drop_paths_);
        const std::wstring dest = right_drag_drop_dest_;
        const bool sidebar = right_drag_drop_sidebar_;
        const bool recycle = right_drag_drop_recycle_;
        right_drag_drop_paths_.clear();
        right_drag_drop_dest_.clear();
        right_drag_drop_sidebar_ = false;
        right_drag_drop_recycle_ = false;
        right_drag_drop_index_ = -1;
        if (!sidebar && !recycle && !dest.empty())
            create_shortcuts_in_folder(paths, dest);
        break;
    }
    case Command::RightDragPin: {
        std::vector<std::wstring> paths = std::move(right_drag_drop_paths_);
        const int slot = right_drag_drop_index_;
        right_drag_drop_paths_.clear();
        right_drag_drop_dest_.clear();
        right_drag_drop_sidebar_ = false;
        right_drag_drop_recycle_ = false;
        right_drag_drop_index_ = -1;
        if (!paths.empty())
            pin_paths(paths, slot);
        break;
    }
    case Command::RightDragCancel:
        right_drag_drop_paths_.clear();
        right_drag_drop_dest_.clear();
        right_drag_drop_sidebar_ = false;
        right_drag_drop_recycle_ = false;
        right_drag_drop_index_ = -1;
        break;
    case Command::CrumbOpen: {
        if (data >= 0 && static_cast<size_t>(data) < crumb_drop_paths_.size()) {
            const std::wstring target = crumb_drop_paths_[static_cast<size_t>(data)];
            if (core::is_this_pc(target))
                navigate(core::kThisPcPath);
            else if (!target.empty()) {
                search_focus_ = false;
                cancel_rename();
                open_folder_target(target);
            }
        }
        break;
    }
    default: break;
    }
}

// ---- Details-view columns (resize / reorder / header menu / More columns) ----

std::wstring ExplorerApp::column_value(const core::FileEntry& entry, core::ColumnId id) const
{
    if (entry.is_drive) {
        switch (id) {
        case core::ColumnId::Type:
            return entry.type_name.empty() ? std::wstring(L"Drive") : entry.type_name;
        case core::ColumnId::Size:
            return entry.size ? core::format_size(entry.size) : std::wstring(L"\u2014");
        case core::ColumnId::FolderSize:
            return core::format_size(entry.drive_free);
        case core::ColumnId::FolderPath:
            return entry.path;
        case core::ColumnId::Attributes:
            return L"Drive";
        default:
            return L"\u2014";
        }
    }
    switch (id) {
    case core::ColumnId::DateModified:
        return entry.mtime ? core::format_filetime(entry.mtime) : std::wstring(L"\u2014");
    case core::ColumnId::Type:
        return entry.type_name.empty() ? std::wstring(L"\u2014") : entry.type_name;
    case core::ColumnId::Size:
        return entry.is_dir ? std::wstring() : core::format_size(entry.size);
    case core::ColumnId::DateCreated:
        return entry.ctime ? core::format_filetime(entry.ctime) : std::wstring(L"\u2014");
    case core::ColumnId::Authors:
    case core::ColumnId::Categories:
    case core::ColumnId::Tags:
    case core::ColumnId::Title:
        // Shell property-store metadata is not loaded on the paint thread; show an honest
        // placeholder instead of fabricated values.
        return L"\u2014";
    case core::ColumnId::FolderPath: {
        const std::wstring parent = core::parent_path(entry.path);
        return parent.empty() ? std::wstring(L"\u2014") : parent;
    }
    case core::ColumnId::FileExtension: {
        const std::wstring ext = core::extension_lower(entry.name);
        return ext.empty() ? std::wstring(L"\u2014") : ext;
    }
    case core::ColumnId::FolderSize:
        return folder_size_display(entry);
    case core::ColumnId::OriginalLocation:
        return entry.original_location.empty() ? std::wstring(L"\u2014") : entry.original_location;
    case core::ColumnId::DateDeleted:
        return entry.deleted_time ? core::format_filetime(entry.deleted_time) : std::wstring(L"\u2014");
    case core::ColumnId::Attributes: {
        if (entry.attrs == 0)
            return L"\u2014";
        std::wstring text;
        auto add_flag = [&](DWORD flag, const wchar_t* label) {
            if ((entry.attrs & flag) != 0) {
                if (!text.empty())
                    text += L", ";
                text += label;
            }
        };
        add_flag(FILE_ATTRIBUTE_READONLY, L"Read-only");
        add_flag(FILE_ATTRIBUTE_HIDDEN, L"Hidden");
        add_flag(FILE_ATTRIBUTE_SYSTEM, L"System");
        add_flag(FILE_ATTRIBUTE_DIRECTORY, L"Folder");
        add_flag(FILE_ATTRIBUTE_ARCHIVE, L"Archive");
        return text.empty() ? std::wstring(L"\u2014") : text;
    }
    default:
        return std::wstring();
    }
}

core::ColumnPref* ExplorerApp::column_pref(core::ColumnId id)
{
    for (auto& c : columns_)
        if (c.id == static_cast<int>(id))
            return &c;
    return nullptr;
}

const core::ColumnPref* ExplorerApp::column_pref(core::ColumnId id) const
{
    for (const auto& c : columns_)
        if (c.id == static_cast<int>(id))
            return &c;
    return nullptr;
}

bool ExplorerApp::column_visible(core::ColumnId id) const
{
    const core::ColumnPref* p = column_pref(id);
    return p && p->visible;
}

std::wstring ExplorerApp::folder_size_key(const std::wstring& path)
{
    return core::to_lower(path);
}

std::wstring ExplorerApp::column_header_label(core::ColumnId id) const
{
    if (tabs_.empty() || !core::is_this_pc(tab().path))
        return core::column_label(id);
    // Drive entries: Size is total capacity and Folder size slot displays free space.
    if (id == core::ColumnId::Size)
        return L"Total size";
    if (id == core::ColumnId::FolderSize)
        return L"Free space";
    return core::column_label(id);
}

bool ExplorerApp::folder_size_ready(const std::wstring& path, uint64_t& bytes) const
{
    const auto it = folder_sizes_.find(folder_size_key(path));
    if (it == folder_sizes_.end() || !it->second.ready)
        return false;
    bytes = it->second.bytes;
    return true;
}

std::wstring ExplorerApp::folder_size_display(const core::FileEntry& entry) const
{
    if (entry.is_drive)
        return core::format_size(entry.drive_free);  // This PC Details: "Free space"
    if (!entry.is_dir)
        return std::wstring();  // label is "Folder size": files stay blank
    const auto it = folder_sizes_.find(folder_size_key(entry.path));
    if (it == folder_sizes_.end())
        return L"Calculating\u2026";
    if (it->second.ready)
        return core::format_size(it->second.bytes);
    if (it->second.failed)
        return L"\u2014";
    return L"Calculating\u2026";
}

void ExplorerApp::cancel_pending_folder_sizes(bool clear_cache)
{
    if (!folder_size_tokens_.empty()) {
        for (auto& kv : folder_size_tokens_) {
            if (kv.second)
                platform_.cancel_folder_size(kv.second);
        }
        folder_size_tokens_.clear();
    }
    ++folder_size_generation_;
    for (auto it = folder_sizes_.begin(); it != folder_sizes_.end();) {
        if (clear_cache) {
            it = folder_sizes_.erase(it);
        } else if (!it->second.ready && !it->second.failed) {
            it = folder_sizes_.erase(it);  // pending request cancelled: will re-request later
        } else {
            ++it;
        }
    }
}

void ExplorerApp::update_folder_size_requests()
{
    if (tabs_.empty())
        return;
    TabState& t = tab();
    if (!column_visible(core::ColumnId::FolderSize) || t.view != core::ViewMode::Details) {
        if (!folder_size_tokens_.empty())
            cancel_pending_folder_sizes(false);
        return;  // column hidden (or not in Details): zero scanning work
    }
    if (core::is_this_pc(t.path) || core::is_recycle_bin_path(t.path))
        return;  // This PC rows are drives, Recycle Bin items are not on disk
    const uint64_t gen = folder_size_generation_;
    // Only currently enumerated folder rows (filtered/search view) are requested; session
    // ready/failed values and already pending entries are reused while scrolling/repainting.
    for (const core::FileEntry& e : t.entries) {
        if (!e.is_dir || e.is_drive || e.path.empty())
            continue;
        const std::wstring key = folder_size_key(e.path);
        if (folder_sizes_.find(key) != folder_sizes_.end())
            continue;
        folder_sizes_.emplace(key, FolderSizeState{});
        const std::wstring path = e.path;
        auto token = platform_.request_folder_size(
            path, [this, gen, key](core::FolderSizeResult result) {
                on_folder_size_done(gen, key, std::move(result));
            });
        if (!token) {
            auto it = folder_sizes_.find(key);
            if (it != folder_sizes_.end() && !it->second.ready && !it->second.failed)
                it->second.failed = true;
            continue;
        }
        const auto state = folder_sizes_.find(key);
        if (state != folder_sizes_.end() && !state->second.ready && !state->second.failed)
            folder_size_tokens_[key] = token;
    }
}

void ExplorerApp::on_folder_size_done(uint64_t generation, const std::wstring& key,
                                      core::FolderSizeResult result)
{
    if (generation != folder_size_generation_)
        return;  // stale generation (navigation/refresh/cancel)
    folder_size_tokens_.erase(key);
    if (result.cancelled) {
        auto it = folder_sizes_.find(key);
        if (it != folder_sizes_.end() && !it->second.ready && !it->second.failed)
            folder_sizes_.erase(it);
        return;
    }
    FolderSizeState state;
    if (result.ok) {
        state.ready = true;
        state.bytes = result.bytes;
    } else {
        state.failed = true;
    }
    folder_sizes_[key] = state;
    if (!tabs_.empty() && tab().sort == core::SortField::FolderSize) {
        // Re-sort as folder sizes arrive (known values first, pending/unknown last).
        rebuild_items(active_, true);
        invalidate();
    } else {
        invalidate_async();  // coalesced row repaint
    }
}

int ExplorerApp::column_width(core::ColumnId id) const
{
    const core::ColumnPref* p = column_pref(id);
    return p ? p->width : 0;
}

int ExplorerApp::detail_column_display_width(core::ColumnId id) const
{
    int width = column_width(id);
    const int default_w = core::column_default_width(id);
    if (width <= 0)
        width = default_w;
    if (in_recycle_bin() && width == default_w) {
        switch (id) {
        case core::ColumnId::Name: width = 230; break;
        case core::ColumnId::OriginalLocation: width = 205; break;
        case core::ColumnId::DateDeleted: width = 150; break;
        case core::ColumnId::Size: width = 80; break;
        case core::ColumnId::Type: width = 125; break;
        case core::ColumnId::DateModified: width = 140; break;
        default: break;
        }
    }
    return std::clamp(width, core::column_min_width(id), 1200);
}

int ExplorerApp::detail_col_fit_width(core::ColumnId id) const
{
    if (tabs_.empty())
        return core::column_default_width(id);
    const TabState& t = tab();
    const bool sorted = t.view == core::ViewMode::Details && t.sort == core::column_sort_field(id) &&
                        core::column_is_sortable(id);
    const int pad_l = S(kColPadLeft);
    const int pad_r =
        S((id == core::ColumnId::Size || id == core::ColumnId::FolderSize) ? kColPadRightAlign : kColPadRight);
    const int sort_w = sorted ? S(kColSortIndicator) : 0;
    int header = pad_l + static_cast<int>(text_measure(fonts_.sub, column_header_label(id)).cx) +
                 sort_w + pad_r;
    int best = 0;
    if (id == core::ColumnId::Name) {
        best = header;
        for (const auto& ord : t.arrangement.items) {
            if (ord.index < 0 || static_cast<size_t>(ord.index) >= t.entries.size())
                continue;
            const core::FileEntry& e = t.entries[static_cast<size_t>(ord.index)];
            const std::wstring name = core::display_name(e.name, e.is_dir, show_extensions_);
            const int w = S(kColNameTextOffset) + static_cast<int>(text_measure(fonts_.item, name).cx) + pad_r +
                          (item_check_boxes_ ? S(18) : 0);
            best = std::max(best, w);
        }
    } else {
        best = header;
        for (const auto& ord : t.arrangement.items) {
            if (ord.index < 0 || static_cast<size_t>(ord.index) >= t.entries.size())
                continue;
            const core::FileEntry& e = t.entries[static_cast<size_t>(ord.index)];
            const std::wstring value = column_value(e, id);
            if (value.empty())
                continue;
            best = std::max(best, pad_l + static_cast<int>(text_measure(fonts_.sub, value).cx) + pad_r);
        }
    }
    const int min_w = core::column_min_width(id);
    return std::clamp(static_cast<int>(std::lround(best * 96.0 / std::max(1, dpi_))), min_w, 1200);
}

void ExplorerApp::auto_fit_column(core::ColumnId id)
{
    core::ColumnPref* p = column_pref(id);
    if (!p)
        return;
    p->width = detail_col_fit_width(id);
    relayout();
    platform_.save_settings(current_settings());
    invalidate();
}

void ExplorerApp::auto_fit_all_columns()
{
    if (tabs_.empty())
        return;
    if (core::is_this_pc(tab().path)) {
        static const core::ColumnId kThisPcCols[] = {
            core::ColumnId::Name, core::ColumnId::Type, core::ColumnId::Size,
            core::ColumnId::FolderSize,
        };
        for (core::ColumnId id : kThisPcCols) {
            if (core::ColumnPref* p = column_pref(id))
                p->width = std::clamp(detail_col_fit_width(id), core::column_min_width(id), 1200);
        }
    } else {
        for (auto& c : columns_) {
            if (!c.visible)
                continue;
            const core::ColumnId id = static_cast<core::ColumnId>(c.id);
            c.width = std::clamp(detail_col_fit_width(id), core::column_min_width(id), 1200);
        }
    }
    relayout();
    platform_.save_settings(current_settings());
    invalidate();
}

void ExplorerApp::reset_default_columns()
{
    columns_ = core::default_column_prefs();
    cancel_pending_folder_sizes(false);  // Folder size is hidden by default
    detail_h_scroll_ = 0;
    auto_fit_all_columns();  // fits every visible column including the last; saves + relayout
}

void ExplorerApp::toggle_column(core::ColumnId id)
{
    if (id == core::ColumnId::Name)
        return;
    if (id == core::ColumnId::FolderSize)
        core::migrate_column_order(columns_);
    core::ColumnPref* p = column_pref(id);
    if (!p)
        return;
    p->visible = !p->visible;
    if (id == core::ColumnId::FolderSize) {
        if (p->visible)
            update_folder_size_requests();
        else
            cancel_pending_folder_sizes(false);  // column hidden: stop all scanning
    }
    relayout();
    platform_.save_settings(current_settings());
    invalidate();
}

void ExplorerApp::scroll_detail_horizontal(int logical_delta)
{
    if (tabs_.empty() || tab().view != core::ViewMode::Details || logical_delta == 0)
        return;
    const int max_logic = static_cast<int>(std::lround(layout_.detail_h_scroll_max * 96.0 / std::max(1, dpi_)));
    const int want = std::clamp(detail_h_scroll_ + logical_delta, 0, std::max(0, max_logic));
    if (want == detail_h_scroll_)
        return;
    detail_h_scroll_ = want;
    relayout();
    invalidate();
}

int ExplorerApp::header_drop_index_for_x(int x) const
{
    const auto& cols = layout_.detail_cols;
    int out = 0;
    for (const auto& col : cols) {
        if (col.id == header_drag_id_)
            continue;
        const int mid = static_cast<int>((col.rect.left + col.rect.right) / 2);
        if (x < mid)
            return out;
        ++out;
    }
    return out;
}

void ExplorerApp::move_column(core::ColumnId dragged, int to_visible_index)
{
    auto it = std::find_if(columns_.begin(), columns_.end(),
                           [&](const core::ColumnPref& c) { return c.id == static_cast<int>(dragged); });
    if (it == columns_.end())
        return;
    const core::ColumnPref moved = *it;
    std::vector<int> remaining_visible;
    for (const DetailCol& col : layout_.detail_cols) {
        if (col.id != dragged)
            remaining_visible.push_back(static_cast<int>(col.id));
    }
    columns_.erase(it);
    const int drop = std::clamp(to_visible_index, 0, static_cast<int>(remaining_visible.size()));
    if (remaining_visible.empty()) {
        columns_.insert(columns_.begin(), moved);
    } else if (drop < static_cast<int>(remaining_visible.size())) {
        auto target = std::find_if(columns_.begin(), columns_.end(), [&](const core::ColumnPref& c) {
            return c.id == remaining_visible[static_cast<size_t>(drop)];
        });
        columns_.insert(target == columns_.end() ? columns_.end() : target, moved);
    } else {
        auto target = std::find_if(columns_.begin(), columns_.end(), [&](const core::ColumnPref& c) {
            return c.id == remaining_visible.back();
        });
        if (target == columns_.end())
            columns_.push_back(moved);
        else
            columns_.insert(columns_.begin() + (target - columns_.begin()) + 1, moved);
    }
    relayout();
    platform_.save_settings(current_settings());
    invalidate();
}

void ExplorerApp::open_crumb_drop(int chevron_index, POINT anchor)
{
    if (tabs_.empty() || chevron_index < 0)
        return;
    const std::vector<Crumb>& crumbs = layout_.crumbs;
    if (chevron_index > static_cast<int>(crumbs.size()))
        return;
    std::vector<std::wstring> candidates;
    std::wstring current;
    auto sort_dirs = [](std::vector<std::wstring>& list) {
        std::sort(list.begin(), list.end(), [](const std::wstring& a, const std::wstring& b) {
            return core::natural_less(core::file_name(a), core::file_name(b));
        });
    };
    if (chevron_index == static_cast<int>(crumbs.size())) {
        // Trailing chevron: subfolders of the current folder.
        const std::wstring& cur = tab().path;
        if (cur.empty() || core::is_this_pc(cur) || core::is_recycle_bin_path(cur) ||
            cur.rfind(L"::", 0) == 0)
            return;
        std::wstring err;
        for (const auto& e : platform_.enumerate_dir(cur, false, err)) {
            if (e.is_dir && !e.is_hidden && !e.name.empty() && e.path.size() > cur.size())
                candidates.push_back(e.path);
        }
        sort_dirs(candidates);
        current = cur;
    } else {
        const Crumb& picked = crumbs[static_cast<size_t>(chevron_index)];
        if (picked.is_ellipsis) {
            // "…" hides a run of leading segments: list those hidden ancestor folders in order.
            const std::wstring ref =
                (chevron_index + 1 < static_cast<int>(crumbs.size()) && !crumbs[static_cast<size_t>(chevron_index + 1)].path.empty())
                    ? crumbs[static_cast<size_t>(chevron_index + 1)].path
                    : tab().path;
            for (std::wstring p = core::parent_path(ref);
                 !p.empty() && p.rfind(L"::", 0) != 0 && !core::is_this_pc(p);
                 p = core::parent_path(p)) {
                candidates.push_back(p);
                if (core::is_drive_root(p))
                    break;
            }
            std::reverse(candidates.begin(), candidates.end());
            current = ref;
        } else {
            const std::wstring& target = picked.path;
            if (target.empty() || core::is_recycle_bin_path(target))
                return;
            const std::wstring parent = core::parent_path(target);
            if (core::is_this_pc(target) || parent.empty() || core::is_this_pc(parent)) {
                // Top of the namespace (This PC / drive roots): sibling roots are the drives.
                for (const auto& d : platform_.list_drives())
                    if (!d.root.empty())
                        candidates.push_back(d.root);
            } else if (parent.rfind(L"::", 0) == 0) {
                return;
            } else {
                std::wstring err;
                for (const auto& e : platform_.enumerate_dir(parent, false, err)) {
                    if (e.is_dir && !e.is_hidden && !e.name.empty() && e.path.size() > parent.size())
                        candidates.push_back(e.path);
                }
                sort_dirs(candidates);
            }
            current = target;
        }
    }
    if (candidates.empty())
        return;
    crumb_drop_paths_ = std::move(candidates);
    crumb_drop_current_ = std::move(current);
    open_menu(MenuKind::CrumbDrop, anchor, false);
    hover_ = Hit{};
    relayout();
    invalidate();
}

void ExplorerApp::open_header_column_menu(int visible_col_index, POINT anchor)
{
    if (tabs_.empty() || visible_col_index < 0 ||
        visible_col_index >= static_cast<int>(layout_.detail_cols.size()))
        return;
    column_menu_target_ = layout_.detail_cols[static_cast<size_t>(visible_col_index)].id;
    open_menu(MenuKind::ColumnHeader, anchor, true);
    hover_ = Hit{};
    relayout();
}

void ExplorerApp::open_columns_dialog()
{
    columns_dialog_active_ = true;
    columns_pending_.assign(static_cast<size_t>(core::ColumnId::Count), 0);
    for (const core::ColumnPref& c : columns_) {
        if (c.id >= 0 && c.id < static_cast<int>(core::ColumnId::Count))
            columns_pending_[static_cast<size_t>(c.id)] = c.visible ? 1 : 0;
    }
    columns_dialog_focus_ = -1;
    columns_dialog_focus_visible_ = false;
    columns_dialog_pressed_ = Hit{};
    clear_hover_state();
    relayout();
    invalidate();
}

void ExplorerApp::close_columns_dialog()
{
    if (!columns_dialog_active_)
        return;
    columns_dialog_active_ = false;
    columns_pending_.clear();
    columns_dialog_pressed_ = Hit{};
    columns_dialog_focus_visible_ = false;
    clear_hover_state();
    relayout();
    invalidate();
}

void ExplorerApp::columns_dialog_move_focus(int delta)
{
    if (!columns_dialog_active_ || delta == 0)
        return;
    const int n = static_cast<int>(core::extra_column_order().size()) + 2;
    if (columns_dialog_focus_ < 0 || columns_dialog_focus_ >= n)
        columns_dialog_focus_ = delta > 0 ? 0 : n - 1;
    else
        columns_dialog_focus_ = ((columns_dialog_focus_ + delta) % n + n) % n;
    columns_dialog_focus_visible_ = true;
    invalidate();
}

void ExplorerApp::columns_dialog_toggle_focus()
{
    if (!columns_dialog_active_)
        return;
    const std::vector<core::ColumnId> ids = core::extra_column_order();
    const int rows = static_cast<int>(ids.size());
    if (columns_dialog_focus_ < 0 || columns_dialog_focus_ >= rows)
        return;
    const int raw = static_cast<int>(ids[static_cast<size_t>(columns_dialog_focus_)]);
    if (raw >= 0 && raw < static_cast<int>(columns_pending_.size()))
        columns_pending_[static_cast<size_t>(raw)] = columns_pending_[static_cast<size_t>(raw)] ? 0 : 1;
    columns_dialog_focus_visible_ = true;
    invalidate();
}

void ExplorerApp::columns_dialog_activate_focus()
{
    if (!columns_dialog_active_)
        return;
    const int rows = static_cast<int>(core::extra_column_order().size());
    if (columns_dialog_focus_ >= 0 && columns_dialog_focus_ < rows) {
        columns_dialog_toggle_focus();
        return;
    }
    if (columns_dialog_focus_ == rows + 1)
        close_columns_dialog();
    else
        apply_columns_dialog();
}

void ExplorerApp::apply_columns_dialog()
{
    if (!columns_dialog_active_)
        return;
    const int extra_first = static_cast<int>(core::ColumnId::FolderPath);
    const int count = static_cast<int>(core::ColumnId::Count);
    for (core::ColumnPref& c : columns_) {
        if (c.id >= extra_first && c.id < count) {
            const bool want = c.id < static_cast<int>(columns_pending_.size()) &&
                              columns_pending_[static_cast<size_t>(c.id)] != 0;
            c.visible = want;
        }
        if (c.id == static_cast<int>(core::ColumnId::Name))
            c.visible = true;
    }
    columns_dialog_active_ = false;
    columns_pending_.clear();
    columns_dialog_pressed_ = Hit{};
    columns_dialog_focus_visible_ = false;
    clear_hover_state();
    if (column_visible(core::ColumnId::FolderSize))
        update_folder_size_requests();
    else
        cancel_pending_folder_sizes(false);
    relayout();
    platform_.save_settings(current_settings());
    invalidate();
}

// ---- thumbnails ----

namespace {
constexpr size_t kThumbCacheMaxEntries = 256;
constexpr size_t kThumbCacheByteBudget = 8u * 1024u * 1024u;
constexpr size_t kThumbCacheNewEntryOverhead = 96;  // key string + map/list node
}  // namespace

void ExplorerApp::clear_thumb_cache()
{
    thumb_cache_.clear();
    thumb_order_.clear();
    thumb_cache_bytes_ = 0;
}

void ExplorerApp::trim_thumb_cache()
{
    auto evict_one = [&]() {
        if (thumb_order_.empty())
            return false;
        const std::wstring oldest = thumb_order_.back();
        thumb_order_.pop_back();
        auto it = thumb_cache_.find(oldest);
        if (it == thumb_cache_.end())
            return true;
        const size_t px_bytes = it->second.value.bgra.size() * sizeof(uint32_t);
        const size_t slot_bytes = px_bytes + kThumbCacheNewEntryOverhead + oldest.size() * sizeof(wchar_t);
        thumb_cache_bytes_ = thumb_cache_bytes_ > slot_bytes ? thumb_cache_bytes_ - slot_bytes : 0;
        thumb_cache_.erase(it);
        return true;
    };
    while (!thumb_cache_.empty() &&
           (thumb_cache_.size() > kThumbCacheMaxEntries || thumb_cache_bytes_ > kThumbCacheByteBudget)) {
        if (!evict_one())
            break;
    }
}

const core::ThumbResult* ExplorerApp::thumb_for(const core::FileEntry& entry, int px)
{
    if (px <= 0 || entry.path.empty())
        return nullptr;
    // Folder Options > "Always show icons, never thumbnails": never request/decode a thumbnail.
    if (always_show_icons_)
        return nullptr;
    const std::wstring key = core::thumb_cache_key(entry.path, entry.mtime, px);
    auto it = thumb_cache_.find(key);
    if (it != thumb_cache_.end()) {
        thumb_order_.splice(thumb_order_.begin(), thumb_order_, it->second.order_it);
        return it->second.value.ok ? &it->second.value : nullptr;
    }
    if (thumb_pending_.count(key))
        return nullptr;
    const uint64_t request_id = ++thumb_request_seq_;
    thumb_pending_[key] = request_id;
    auto token = platform_.request_thumb(entry.path, px, [this, key, request_id](core::ThumbResult r) {
        on_thumb_done(key, request_id, std::move(r));
    });
    auto pending_it = thumb_pending_.find(key);
    if (pending_it != thumb_pending_.end() && pending_it->second == request_id)
        thumb_tokens_[key] = std::move(token);
    it = thumb_cache_.find(key);
    if (it != thumb_cache_.end() && it->second.value.ok)
        return &it->second.value;
    return nullptr;
}

void ExplorerApp::cancel_pending_thumbs()
{
    for (auto& kv : thumb_tokens_) {
        if (kv.second)
            platform_.cancel_thumb(kv.second);
    }
    thumb_tokens_.clear();
    // Forget in-flight request ids now so stale cancelled completions are ignored and the same
    // key can be requested immediately if the user navigates back before the worker settles.
    thumb_pending_.clear();
}

void ExplorerApp::on_thumb_done(const std::wstring& key, uint64_t request_id, core::ThumbResult result)
{
    auto pending_it = thumb_pending_.find(key);
    if (pending_it == thumb_pending_.end() || pending_it->second != request_id)
        return;
    thumb_pending_.erase(pending_it);
    thumb_tokens_.erase(key);
    if (result.cancelled)
        return;
    if (!result.ok || result.bgra.empty()) {
        result.ok = false;
        DIAG_DEBUG("async", "thumb_failed", L"key=\"%ls\"", key.c_str());
    }
    auto existing = thumb_cache_.find(key);
    if (existing != thumb_cache_.end()) {
        const size_t px_bytes = existing->second.value.bgra.size() * sizeof(uint32_t);
        const size_t slot_bytes =
            px_bytes + kThumbCacheNewEntryOverhead + key.size() * sizeof(wchar_t);
        thumb_cache_bytes_ = thumb_cache_bytes_ > slot_bytes ? thumb_cache_bytes_ - slot_bytes : 0;
        thumb_order_.erase(existing->second.order_it);
        thumb_cache_.erase(existing);
    }
    const size_t px_bytes = result.bgra.size() * sizeof(uint32_t);
    const size_t slot_bytes = px_bytes + kThumbCacheNewEntryOverhead + key.size() * sizeof(wchar_t);
    thumb_order_.push_front(key);
    thumb_cache_.emplace(key, ThumbCacheSlot{ std::move(result), thumb_order_.begin() });
    thumb_cache_bytes_ += slot_bytes;
    trim_thumb_cache();
    invalidate_async();
}

// ---- Settings (Win11 Fluent overlay) + explicit updates ----

namespace {

std::string utf8_of(const std::wstring& text)
{
    if (text.empty())
        return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                      nullptr, nullptr);
    if (n <= 0)
        return std::string();
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

const wchar_t* view_mode_name(core::ViewMode view)
{
    switch (view) {
    case core::ViewMode::ExtraLarge: return L"Extra large icons";
    case core::ViewMode::Large: return L"Large icons";
    case core::ViewMode::Medium: return L"Medium icons";
    case core::ViewMode::Small: return L"Small icons";
    case core::ViewMode::List: return L"List";
    case core::ViewMode::Details: return L"Details";
    case core::ViewMode::Tiles: return L"Tiles";
    case core::ViewMode::Content: return L"Content";
    default: return L"Tiles";
    }
}

}  // namespace

ExplorerApp::AccessibleItem ExplorerApp::accessible_item() const
{
    AccessibleItem out;
    if (settings_active_) {
        out.active = true;
        out.menu = false;
        out.enabled = true;
        if (settings_focus_ == 1) {
            out.name = kAboutGithubLabel;
        } else if (settings_focus_ == 2 && settings_cancel_visible()) {
            out.name = L"Cancel";
        } else if (settings_focus_ >= 3 && settings_focus_ <= 5) {
            const int idx = settings_focus_ - 3;
            static const wchar_t* const kToggleNames[3] = {
                L"Restore previous tabs on startup", L"Desktop shortcut", L"Start Menu shortcut"
            };
            out.name = kToggleNames[idx];
            out.enabled = settings_toggle_enabled(idx);
            out.checkable = true;
            out.checked = idx == 0 ? restore_tabs_on_startup_
                                   : (idx == 1 ? desktop_shortcut_ : start_menu_shortcut_);
        } else if (settings_focus_ >= 6 && settings_focus_ <= 9) {
            static const wchar_t* const kFontNames[4] = {
                L"Sidebar text size", L"Main text size", L"Menu text size", L"Top bar text size"
            };
            out.name = kFontNames[settings_focus_ - 6];
            out.enabled = true;
        } else {
            switch (update_state_) {
            case UpdateUiState::Checking: out.name = L"Checking..."; break;
            case UpdateUiState::Available: out.name = L"Download & install"; break;
            case UpdateUiState::Downloading: out.name = L"Downloading..."; break;
            case UpdateUiState::Installing: out.name = L"Installing..."; break;
            case UpdateUiState::Installed: out.name = L"Update installed"; break;
            case UpdateUiState::Error: out.name = L"Retry"; break;
            default: out.name = L"Check for updates"; break;
            }
            out.enabled = settings_update_enabled();
        }
        return out;
    }
    if (menus_.empty()) {
        if (hover_.kind == Hit::Kind::StatusDetails) {
            out.active = true;
            out.menu = false;
            out.name = L"Details";
        } else if (hover_.kind == Hit::Kind::StatusLarge) {
            out.active = true;
            out.menu = false;
            out.name = L"Large icons";
        }
        return out;
    }
    int level = -1;
    int index = -1;
    if (hover_.kind == Hit::Kind::MenuItem) {
        level = 0;
        index = hover_.index;
    } else if (hover_.kind == Hit::Kind::SubMenuItem) {
        level = hover_.level;
        index = hover_.index;
    }
    if (level < 0 || static_cast<size_t>(level) >= menus_.size())
        return out;
    const Menu& menu = menus_[static_cast<size_t>(level)];
    if (index < 0 || static_cast<size_t>(index) >= menu.items.size())
        return out;
    const MenuItem& item = menu.items[static_cast<size_t>(index)];
    if (item.kind != MenuItem::Kind::Item)
        return out;
    out.active = true;
    out.menu = true;
    out.name = item.label;
    out.enabled = item.enabled;
    out.checked = item.checked;
    out.radio = item.radio;
    out.checkable = item.toggle || item.radio || item.checked;
    return out;
}

std::wstring ExplorerApp::settings_status_text() const
{
    if (!update_status_.empty())
        return update_status_;
    return platform_.is_dev() ? L"Updates are disabled in DEV sandbox."
                              : L"Current version v" LIGHTEXPLORER_VERSION_WIDE
                                L". Check GitHub for the latest release.";
}

std::wstring ExplorerApp::settings_note_text() const
{
    return L"Updates come from GitHub Releases, are verified with SHA-256 and installed per user without "
           L"administrator rights. LightExplorer restarts after installing. No telemetry; updates are only "
           L"fetched when you ask.";
}

void ExplorerApp::open_settings()
{
    close_menus();
    settings_active_ = true;
    settings_focus_ = 0;
    settings_focus_visible_ = false;
    settings_pressed_toggle_ = -1;
    desktop_shortcut_ = platform_.app_shortcut_present(true);
    start_menu_shortcut_ = platform_.app_shortcut_present(false);
    DIAG_INFO("ui", "settings_open", L"dev=%d", platform_.is_dev() ? 1 : 0);
    clear_hover_state();
    relayout();
    invalidate();
}

void ExplorerApp::close_settings()
{
    if (!settings_active_)
        return;
    if (update_state_ == UpdateUiState::Downloading)
        settings_cancel_download();
    DIAG_INFO("ui", "settings_close", L"update_state=%d", static_cast<int>(update_state_));
    settings_active_ = false;
    settings_pressed_toggle_ = -1;
    clear_hover_state();
    invalidate();
}

// ---- Folder Options dialog ----

core::FolderOptions ExplorerApp::current_folder_options() const
{
    core::FolderOptions o;
    o.open_new_window = open_new_window_;
    o.single_click = single_click_;
    o.show_hidden = show_hidden_;
    o.hide_extensions = !show_extensions_;
    o.hide_os_files = hide_os_files_;
    o.always_show_icons = always_show_icons_;
    o.compact_view = compact_view_;
    o.item_check_boxes = item_check_boxes_;
    o.full_path_title = full_path_title_;
    return o;
}

bool ExplorerApp::folder_options_dirty() const
{
    return !core::folder_options_equal(folder_options_pending_, current_folder_options());
}

std::wstring ExplorerApp::window_title() const
{
    const std::wstring app_title = platform_.is_dev() ? L"LightExplorer DEV" : L"LightExplorer";
    if (!full_path_title_ || tabs_.empty())
        return app_title;
    const TabState& t = tab();
    if (core::is_this_pc(t.path))
        return L"This PC";
    if (core::is_recycle_bin_path(t.path))
        return L"Recycle Bin";
    return t.path;
}

void ExplorerApp::open_folder_options()
{
    close_menus();
    if (settings_active_)
        close_settings();
    folder_options_pending_ = current_folder_options();
    folder_options_import_status_.clear();
    folder_options_active_ = true;
    folder_options_tab_ = 0;
    folder_options_focus_ = -1;
    folder_options_focus_visible_ = false;
    clear_hover_state();
    relayout();
    invalidate();
}

void ExplorerApp::close_folder_options()
{
    if (!folder_options_active_)
        return;
    folder_options_active_ = false;
    folder_options_focus_ = -1;
    folder_options_focus_visible_ = false;
    clear_hover_state();
    relayout();
    invalidate();
}

void ExplorerApp::folder_options_apply()
{
    if (!folder_options_active_)
        return;
    const core::FolderOptions pending = folder_options_pending_;
    const bool hidden_changed = pending.show_hidden != show_hidden_;
    const bool rebuild_needed =
        pending.hide_extensions != !show_extensions_ || pending.hide_os_files != hide_os_files_;
    show_hidden_ = pending.show_hidden;
    show_extensions_ = !pending.hide_extensions;
    hide_os_files_ = pending.hide_os_files;
    always_show_icons_ = pending.always_show_icons;
    compact_view_ = pending.compact_view;
    item_check_boxes_ = pending.item_check_boxes;
    single_click_ = pending.single_click;
    open_new_window_ = pending.open_new_window;
    full_path_title_ = pending.full_path_title;
    if (always_show_icons_) {
        cancel_pending_thumbs();
        clear_thumb_cache();
    }
    reset_pointer_state();
    if (hidden_changed) {
        const bool had_search = !tabs_.empty() && !tab().search.empty();
        pending_select_ = selected_paths();
        load_tab(active_);
        if (had_search)
            apply_search_change();
        // Hidden-filter changes affect enumeration: mark every other tab stale and reload it
        // lazily when the user activates it (never leave inactive tabs with old filtering).
        invalidate_inactive_tabs_enumeration(active_);
    } else if (rebuild_needed) {
        for (int i = 0; i < static_cast<int>(tabs_.size()); ++i)
            rebuild_items(i, true);
    }
    platform_.save_settings(current_settings());
    relayout();
    invalidate();
}

void ExplorerApp::folder_options_restore_defaults()
{
    folder_options_pending_ = core::default_folder_options();
    relayout();
    invalidate();
}

void ExplorerApp::folder_options_select_tab(int tab)
{
    if (tab < 0 || tab > 1 || tab == folder_options_tab_)
        return;
    folder_options_tab_ = tab;
    clear_hover_state();
    relayout();
    invalidate();
}

void ExplorerApp::folder_options_activate(int option)
{
    if (option < 0 || option >= static_cast<int>(FolderOption::Count))
        return;
    switch (static_cast<FolderOption>(option)) {
    case FolderOption::OpenSameWindow: folder_options_pending_.open_new_window = false; break;
    case FolderOption::OpenNewWindow: folder_options_pending_.open_new_window = true; break;
    case FolderOption::SingleClick: folder_options_pending_.single_click = true; break;
    case FolderOption::DoubleClick: folder_options_pending_.single_click = false; break;
    case FolderOption::AlwaysShowIcons: folder_options_pending_.always_show_icons = !folder_options_pending_.always_show_icons; break;
    case FolderOption::CompactView: folder_options_pending_.compact_view = !folder_options_pending_.compact_view; break;
    case FolderOption::ShowHidden: folder_options_pending_.show_hidden = true; break;
    case FolderOption::DontShowHidden: folder_options_pending_.show_hidden = false; break;
    case FolderOption::HideExtensions: folder_options_pending_.hide_extensions = !folder_options_pending_.hide_extensions; break;
    case FolderOption::HideOsFiles: folder_options_pending_.hide_os_files = !folder_options_pending_.hide_os_files; break;
    case FolderOption::ItemCheckBoxes: folder_options_pending_.item_check_boxes = !folder_options_pending_.item_check_boxes; break;
    case FolderOption::FullPathTitle: folder_options_pending_.full_path_title = !folder_options_pending_.full_path_title; break;
    default: break;
    }
    relayout();
    invalidate();
}

void ExplorerApp::folder_options_click(const Hit& h)
{
    if (!folder_options_active_)
        return;
    switch (h.kind) {
    case Hit::Kind::FolderOptionsTab:
        folder_options_select_tab(h.index);
        break;
    case Hit::Kind::FolderOptionsRow:
        folder_options_activate(h.index);
        break;
    case Hit::Kind::FolderOptionsRestore:
        folder_options_restore_defaults();
        break;
    case Hit::Kind::FolderOptionsImportPins:
        folder_options_import_status_.clear();
        import_explorer_pins(&folder_options_import_status_);
        relayout();
        invalidate();
        break;
    case Hit::Kind::FolderOptionsRestoreQuick:
        restore_quick_access_defaults();
        relayout();
        invalidate();
        break;
    case Hit::Kind::FolderOptionsApply:
        if (folder_options_dirty())
            folder_options_apply();
        break;
    case Hit::Kind::FolderOptionsOk:
        if (folder_options_dirty())
            folder_options_apply();
        close_folder_options();
        break;
    case Hit::Kind::FolderOptionsCancel:
        close_folder_options();
        break;
    default:
        break;
    }
}

void ExplorerApp::folder_options_move_focus(int delta)
{
    if (folder_options_focus_order_.empty() || delta == 0)
        return;
    const int n = static_cast<int>(folder_options_focus_order_.size());
    if (folder_options_focus_ < 0 || folder_options_focus_ >= n)
        folder_options_focus_ = delta > 0 ? 0 : n - 1;
    else
        folder_options_focus_ = ((folder_options_focus_ + delta) % n + n) % n;
    folder_options_focus_visible_ = true;
    invalidate();
}

void ExplorerApp::folder_options_activate_focus()
{
    if (folder_options_focus_ < 0 ||
        static_cast<size_t>(folder_options_focus_) >= folder_options_focus_order_.size())
        return;
    const Hit h = folder_options_focus_order_[static_cast<size_t>(folder_options_focus_)];
    folder_options_click(h);
}

void ExplorerApp::open_edit_context_menu(int x, int y)
{
    open_menu(MenuKind::EditContext, POINT{ x, y }, true);
}

bool ExplorerApp::settings_update_enabled() const
{
    if (platform_.is_dev())
        return false;
    return update_state_ != UpdateUiState::Checking && update_state_ != UpdateUiState::Downloading &&
           update_state_ != UpdateUiState::Installing && update_state_ != UpdateUiState::Installed;
}

bool ExplorerApp::settings_toggle_enabled(int index) const
{
    if (index == 0)
        return true;  // restore-tabs is a local preference (no global side effect)
    if (index == 1 || index == 2)
        return !platform_.is_dev();  // shortcut mutations are blocked in DEV
    return false;
}

void ExplorerApp::apply_font_sizes()
{
    const wchar_t* face = L"Segoe UI Variable Text";
    const int nav = std::clamp(nav_font_size_, 12, 14);
    const int main = std::clamp(main_font_size_, 12, 15);
    const int menu = std::clamp(menu_font_size_, 13, 15);
    const int chrome = std::clamp(chrome_font_size_, 12, 15);
    fonts_.nav = make_ui_font(nav, 400, face, dpi_);
    // Main content: item names and their secondary/type metadata share one scale.
    fonts_.item = make_ui_font(main, 400, face, dpi_);
    fonts_.drive_title = make_ui_font(main, 400, face, dpi_);
    fonts_.sub = make_ui_font(std::clamp(main - 1, 11, 14), 400, face, dpi_);
    // Right-click menus: modern/Win11 style = base, classic = one px smaller (Segoe UI).
    fonts_.menu_flyout = make_ui_font(menu, 400, face, dpi_);
    fonts_.menu = make_ui_font(std::clamp(menu - 1, 12, 14), 400, face, dpi_);
    fonts_.menu_classic = make_ui_font(std::clamp(menu - 1, 12, 14), 400, L"Segoe UI", dpi_);
    // Top chrome: tabs one px under the base, address/search one px over, command bar = base.
    fonts_.cmd = make_ui_font(chrome, 400, face, dpi_);
    fonts_.breadcrumb = make_ui_font(std::clamp(chrome + 1, 13, 16), 400, face, dpi_);
    const int tab_px = std::clamp(chrome - 1, 11, 14);
    fonts_.tab = make_ui_font(tab_px, 600, face, dpi_);
    fonts_.tab_inactive = make_ui_font(tab_px, 400, face, dpi_);
}

void ExplorerApp::settings_cycle_font(int which)
{
    int* value = nullptr;
    int lo = 12, hi = 15;
    switch (which) {
    case 0: value = &nav_font_size_; lo = 12; hi = 14; break;
    case 1: value = &main_font_size_; lo = 12; hi = 15; break;
    case 2: value = &menu_font_size_; lo = 13; hi = 15; break;
    case 3: value = &chrome_font_size_; lo = 12; hi = 15; break;
    default: return;
    }
    *value = *value >= hi ? lo : *value + 1;
    apply_font_sizes();
    platform_.save_settings(current_settings());
    relayout();
    invalidate();
}

void ExplorerApp::settings_open_link()
{
    if (platform_.is_dev())
        return;
    platform_.open_url(core::kUpdateRepoUrl);
}

void ExplorerApp::settings_toggle_action(int index)
{
    if (!settings_toggle_enabled(index))
        return;
    if (index == 0) {
        restore_tabs_on_startup_ = !restore_tabs_on_startup_;
        platform_.save_settings(current_settings());
        invalidate();
        return;
    }
    const bool desktop = index == 1;
    const bool next = !(desktop ? desktop_shortcut_ : start_menu_shortcut_);
    const core::OpResult result = platform_.set_app_shortcut(desktop, next);
    if (!result.ok) {
        platform_.show_error_dialog(desktop ? L"Desktop shortcut" : L"Start Menu shortcut",
                                    result.error.empty() ? L"Could not update the shortcut."
                                                         : result.error);
        return;
    }
    if (desktop)
        desktop_shortcut_ = platform_.app_shortcut_present(true);
    else
        start_menu_shortcut_ = platform_.app_shortcut_present(false);
    invalidate();
}

void ExplorerApp::settings_start_check()
{
    update_state_ = UpdateUiState::Checking;
    update_status_ = L"Checking GitHub for the latest release...";
    update_progress_ = 0;
    update_error_stage_ = 0;
    update_available_ = false;
    relayout();
    invalidate();
    platform_.check_for_updates([this](core::UpdateCheckResult result) { on_update_checked(std::move(result)); });
}

void ExplorerApp::settings_start_download()
{
    if (!update_available_)
        return;
    update_state_ = UpdateUiState::Downloading;
    update_progress_ = 0;
    update_status_ = L"Downloading and verifying the update...";
    update_error_stage_ = 1;
    relayout();  // Cancel becomes visible next to the action button.
    invalidate();
    platform_.download_update([this](int pct) { on_update_progress(pct); },
                              [this](core::UpdateDownloadResult result) {
                                  on_update_downloaded(std::move(result));
                              });
}

void ExplorerApp::settings_start_install()
{
    if (!update_available_)
        return;
    update_state_ = UpdateUiState::Installing;
    update_status_ = L"Installing update. LightExplorer will restart to finish.";
    update_error_stage_ = 2;
    relayout();
    invalidate();
    platform_.install_update([this](core::UpdateInstallResult result) {
        on_update_installed(std::move(result));
    });
}

void ExplorerApp::settings_update_action()
{
    if (!settings_update_enabled())
        return;
    switch (update_state_) {
    case UpdateUiState::Available:
        settings_start_download();
        break;
    case UpdateUiState::Error:
        if (update_error_stage_ == 2 && update_available_)
            settings_start_install();
        else if (update_error_stage_ == 1 && update_available_)
            settings_start_download();
        else
            settings_start_check();
        break;
    default:
        settings_start_check();
        break;
    }
}

void ExplorerApp::settings_cancel_download()
{
    if (update_state_ != UpdateUiState::Downloading)
        return;
    platform_.cancel_update_download();
}

void ExplorerApp::on_update_checked(core::UpdateCheckResult result)
{
    if (update_state_ != UpdateUiState::Checking)
        return;
    if (!result.ok) {
        update_state_ = UpdateUiState::Error;
        update_error_stage_ = 0;
        update_available_ = false;
        update_status_ = result.error.empty() ? L"Could not check for updates." : result.error;
        settings_clamp_focus();
        relayout();
        invalidate();
        return;
    }
    update_latest_version_ = result.latest_version;
    update_available_ = result.available;
    if (!result.available) {
        update_state_ = UpdateUiState::UpToDate;
        update_status_ = L"LightExplorer v" LIGHTEXPLORER_VERSION_WIDE L" is up to date.";
    } else {
        update_state_ = UpdateUiState::Available;
        update_status_ = L"Version " + result.latest_version + L" is available.";
    }
    settings_clamp_focus();
    relayout();
    invalidate();
}

void ExplorerApp::on_update_progress(int pct)
{
    if (update_state_ != UpdateUiState::Downloading)
        return;
    const int clamped = std::clamp(pct, 0, 100);
    if (clamped != update_progress_) {
        update_progress_ = clamped;
        invalidate();
    }
}

void ExplorerApp::on_update_downloaded(core::UpdateDownloadResult result)
{
    if (update_state_ != UpdateUiState::Downloading)
        return;
    if (result.cancelled) {
        update_progress_ = 0;
        update_state_ = UpdateUiState::Available;
        update_status_ = L"Download cancelled. Version " + update_latest_version_ + L" is still available.";
        settings_clamp_focus();
        relayout();  // Cancel hides again; action returns to the right edge.
        invalidate();
        return;
    }
    if (!result.ok) {
        update_state_ = UpdateUiState::Error;
        update_error_stage_ = 1;
        update_status_ = result.error.empty() ? L"Could not download the update." : result.error;
        settings_clamp_focus();
        relayout();
        invalidate();
        return;
    }
    update_progress_ = 100;
    settings_start_install();
}

void ExplorerApp::on_update_installed(core::UpdateInstallResult result)
{
    if (update_state_ != UpdateUiState::Installing)
        return;
    if (!result.ok) {
        update_state_ = UpdateUiState::Error;
        update_error_stage_ = 2;
        update_status_ = result.error.empty() ? L"Could not install the update." : result.error;
        settings_clamp_focus();
        relayout();
        invalidate();
        return;
    }
    update_state_ = UpdateUiState::Installed;
    update_status_ = L"Update installed. LightExplorer will restart.";
    update_progress_ = 100;
    settings_clamp_focus();
    relayout();
    invalidate();
    // Real host: close now so the silent setup (waiting on our PID) can replace the exe and
    // relaunch. In the harness on_close_ is unset, so the Installed state stays inspectable.
    if (on_close_)
        on_close_();
}

std::vector<int> ExplorerApp::settings_focus_order() const
{
    std::vector<int> order{ 0, 1 };
    if (update_state_ == UpdateUiState::Downloading)
        order.push_back(2);
    order.push_back(3);
    if (settings_toggle_enabled(1))
        order.push_back(4);
    if (settings_toggle_enabled(2))
        order.push_back(5);
    order.push_back(6);
    order.push_back(7);
    order.push_back(8);
    order.push_back(9);
    return order;
}

void ExplorerApp::settings_clamp_focus()
{
    const std::vector<int> order = settings_focus_order();
    if (std::find(order.begin(), order.end(), settings_focus_) == order.end())
        settings_focus_ = 0;
}

void ExplorerApp::settings_move_focus(int delta)
{
    const std::vector<int> order = settings_focus_order();
    if (order.empty())
        return;
    size_t pos = 0;
    bool found = false;
    for (size_t i = 0; i < order.size(); ++i) {
        if (order[i] == settings_focus_) {
            pos = i;
            found = true;
            break;
        }
    }
    if (found) {
        const int count = static_cast<int>(order.size());
        pos = static_cast<size_t>(((static_cast<int>(pos) + delta) % count + count) % count);
    } else if (delta < 0) {
        pos = order.size() - 1;
    }
    settings_focus_ = order[pos];
    settings_focus_visible_ = true;
    invalidate();
}

void ExplorerApp::settings_activate_focus()
{
    if (settings_focus_ == 1) {
        settings_open_link();
        return;
    }
    if (settings_focus_ == 2) {
        if (update_state_ == UpdateUiState::Downloading)
            settings_cancel_download();
        return;
    }
    if (settings_focus_ >= 3 && settings_focus_ <= 5) {
        settings_toggle_action(settings_focus_ - 3);
        return;
    }
    if (settings_focus_ >= 6 && settings_focus_ <= 9) {
        settings_cycle_font(settings_focus_ - 6);
        return;
    }
    settings_update_action();
}

// ---- LightLink ("explorer") state ----

void ExplorerApp::lightlink_tick()
{
    if (platform_.is_dev()) {
        static bool logged_dev_block = false;
        if (!logged_dev_block) {
            logged_dev_block = true;
            DIAG_INFO("lightlink", "dev_blocked", L"action=publish_poll reason=dev_sandbox");
        }
        return;
    }
    if (tabs_.empty())
        return;
    ++lightlink_tick_;
    for (const std::string& cmd : platform_.lightlink_poll_commands()) {
        if (cmd == "show_window" && on_show_window_)
            on_show_window_();
    }
    const TabState& t = tab();
    std::wstring folder;
    if (core::is_this_pc(t.path)) {
        folder = L"This PC";
    } else {
        const std::wstring norm = core::normalize_path_lexical(t.path);
        folder = core::file_name(norm);
        if (folder.empty()) {
            std::wstring trimmed = norm;
            while (!trimmed.empty() && (trimmed.back() == L'\\' || trimmed.back() == L'/'))
                trimmed.pop_back();
            folder = trimmed.empty() ? norm : trimmed;
        }
    }
    const bool visible = !window_visible_ || window_visible_();
    const int selected = static_cast<int>(core::selected_count(t.selected));
    const int items = static_cast<int>(t.arrangement.items.size());
    const std::string folder_a = utf8_of(folder);
    const std::string view_a = utf8_of(view_mode_name(t.view));
    const std::string visible_a = visible ? "1" : "0";
    const std::string items_a = std::to_string(items);
    const std::string selected_a = std::to_string(selected);
    const std::string dark_a = theme_.dark ? "1" : "0";
    const std::vector<std::pair<std::string, std::string>> fields = {
        { "visible", visible_a },      { "folder_name", folder_a }, { "item_count", items_a },
        { "selected_count", selected_a }, { "view", view_a },        { "dark", dark_a },
    };
    std::string serialized;
    for (const auto& kv : fields) {
        serialized += kv.first;
        serialized += '=';
        serialized += kv.second;
        serialized += '\n';
    }
    const bool dirty = !lightlink_ever_published_ || serialized != lightlink_last_state_;
    // Hidden/minimized window: keep polling show_window commands but stop heartbeat writes.
    const bool heartbeat = visible && lightlink_tick_ - lightlink_last_publish_tick_ >= 2;
    if (!dirty && !heartbeat)
        return;
    if (platform_.lightlink_publish_state(fields)) {
        lightlink_ever_published_ = true;
        lightlink_last_state_ = serialized;
        lightlink_last_publish_tick_ = lightlink_tick_;
    }
}

}  // namespace ui
