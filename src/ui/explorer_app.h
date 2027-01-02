#pragma once

#include <functional>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/file_change.h"
#include "core/model.h"
#include "core/picker_protocol.h"
#include "core/platform.h"
#include "fonts.h"
#include "gfx.h"
#include "icons.h"
#include "terminal_backend.h"
#include "terminal_vt.h"
#include "theme.h"

namespace ui {

enum class MenuKind {
    None = 0,
    View,
    Sort,
    New,
    More,
    Context,
    ShowSub,
    MoreSort,
    GroupSub,
    MoreOptions,
    OpenWithSub,
    SendToSub,
    ColumnHeader,
    ShellSub,
    PickerOrganize,
    PickerFilter,
    EditContext,
    NavContext,
    NavRestoreContext,
    TabContext,
    RightDragDrop,
    TerminalMenu,
    CrumbDrop,
};

enum class Command {
    None = 0,
    ViewExtraLarge,
    ViewLarge,
    ViewMedium,
    ViewSmall,
    ViewList,
    ViewDetails,
    ViewTiles,
    ViewContent,
    ToggleDetailsPane,
    TogglePreviewPane,
    ToggleShowNavPane,
    ToggleCompactView,
    ToggleItemCheckBoxes,
    ToggleContextMenuModern,
    ToggleShowHidden,
    ToggleShowExtensions,
    SortName,
    SortDateModified,
    SortType,
    SortSize,
    SortDateCreated,
    SortDateDeleted,
    SortOriginalLocation,
    SortAscending,
    SortDescending,
    GroupNone,
    GroupName,
    GroupDateModified,
    GroupType,
    GroupSize,
    GroupDateCreated,
    NewFolder,
    NewShortcut,
    NewAccess,
    NewBitmap,
    NewWord,
    NewPowerPoint,
    NewExcel,
    NewZipFolder,
    NewText,
    MoreCompressZip,
    MoreFavorite,
    MoreCopyPath,
    MoreSelectAll,
    MoreSelectNone,
    MoreInvert,
    MoreProperties,
    MoreRefresh,
    MoreOpenInExplorer,
    MoreDefaultManager,
    MoreShowInTaskbar,
    MoreShowInExplorerEntry,
    CmdExtractAll,
    CmdStatusDetails,
    CmdStatusLarge,
    CtxOpen,
    CtxOpenWith,
    CtxOpenNewTab,
    CtxOpenNewWindow,
    CtxPinFavorite,
    CtxUnpinQuickAccess,
    CtxUnpinSelectedQuickAccess,
    CtxNavOpen,
    CtxNavOpenLocation,
    CtxNavOpenNewTab,
    CtxNavOpenNewWindow,
    CtxNavCopyPath,
    CtxNavProperties,
    CtxNavPinQuickAccess,
    TabClose,
    TabCloseOthers,
    TabCloseRight,
    TabDuplicate,
    TabReopen,
    CtxRestoreQuickDefaults,
    CtxExtractAll,
    CtxCompressZip,
    CtxCopyPath,
    CtxCreateShortcut,
    CtxShare,
    CtxRunAsAdmin,
    CtxCopy,
    CtxCut,
    CtxPaste,
    CtxShowMoreOptions,
    CtxRename,
    CtxDelete,
    CtxShowInExplorer,
    CtxProperties,
    CtxSetBackground,
    CtxRotateLeft,
    CtxRotateRight,
    CtxUndoDelete,
    CtxAddNetworkLocation,
    CtxEditNotepad,
    CtxExtractHere,
    CtxSendDesktop,
    CtxSendDocuments,
    CtxSendZip,
    EmptyRecycleBin,
    RestoreAllRecycle,
    CtxRestoreRecycle,
    CtxDeleteRecycle,
    CtxEmptyRecycle,
    CtxRestoreAllRecycle,
    MoreSettings,
    MoreFolderOptions,
    ColumnSizeToFit,
    ColumnSizeAllToFit,
    ColumnDefaultFit,
    ColumnToggle,
    ColumnMore,
    CtxShellCommand,
    PickerOrganizeCut,
    PickerOrganizeCopy,
    PickerOrganizePaste,
    PickerOrganizeRename,
    PickerOrganizeDelete,
    PickerOrganizeSelectAll,
    PickerOrganizeRefresh,
    PickerFilterSelect,
    EditCut,
    EditCopy,
    EditPaste,
    EditSelectAll,
    RightDragCopy,
    RightDragMove,
    RightDragLink,
    RightDragPin,
    RightDragCancel,
    TerminalPowerShell,
    TerminalPowerShellAdmin,
    TerminalTerminal,
    TerminalTerminalAdmin,
    CrumbOpen,
};

// Settings > Updates card state machine (one adaptive primary button + progress bar).
enum class UpdateUiState {
    Idle,
    Checking,
    UpToDate,
    Available,
    Downloading,
    Installing,
    Installed,
    Error,
};

struct TabState {
    std::wstring path = core::kThisPcPath;
    std::vector<std::wstring> back;
    std::vector<std::wstring> forward;
    core::ViewMode view = core::ViewMode::Tiles;
    core::SortField sort = core::SortField::Name;
    core::SortDirection dir = core::SortDirection::Ascending;
    core::GroupField group = core::GroupField::None;
    std::wstring search;
    int scroll_y = 0;
    int pending_scroll_y = -1;  // view position restored after an in-place reload finishes

    // Recursive async search state (cached folder index on workers; streaming batches).
    std::vector<core::FileEntry> search_results;
    std::shared_ptr<core::CancelToken> search_token;
    uint64_t search_generation = 0;
    bool search_active = false;
    bool search_loading = false;
    std::wstring search_folder;
    std::vector<std::wstring> search_preserve;  // selection restored on the first result batch

    // Runtime state (rebuilt from the enumeration + view/sort/filter rules).
    std::vector<core::FileEntry> all_entries;  // raw enumeration result
    std::vector<core::FileEntry> entries;      // filtered by hidden/search
    core::Arrangement arrangement;
    std::vector<char> selected;  // indexed by arrangement.items position
    int anchor = -1;
    int hover_item = -1;
    bool loading = false;
    bool loaded = false;
    bool needs_reload = false;   // global enumeration option changed while inactive; reload on activate
    bool entries_dirty = false;  // progressive enum batches appended, arrange on next paint
    uint64_t generation = 0;
    std::wstring enum_error;
    std::shared_ptr<core::CancelToken> enum_token;
    std::vector<core::DriveInfo> drives;  // This PC snapshot used for drive cards
    std::wstring preview_text;
    std::wstring preview_text_path;
    size_t preview_index = 0;  // active item inside the current multi-selection (preview pane)
};

struct Crumb {
    std::wstring label;
    std::wstring path;
    RECT rect{};
    bool chevron_before = false;
    bool is_ellipsis = false;
    RECT chevron{};            // clickable ">" slot immediately before this crumb
    bool has_chevron = false;
};

struct NavRow {
    enum class Kind { Quick, Home, ThisPc, Drive, Network, Recycle, OneDrive };
    Kind kind = Kind::Quick;
    std::wstring label;
    std::wstring path;
    std::wstring icon_path;  // shell parsing path used for the real shell icon
    RECT rect{};
    RECT chevron{};
    bool selected = false;
    bool has_chevron = false;  // interactive expand/collapse (This PC)
    bool show_chevron = false; // decorative disclosure chevron
    int folder_kind = -1;      // KnownFolder index for quick rows
    bool is_file = false;      // pinned Quick access file (open with default shell app)
};

struct DetailCol {
    core::ColumnId id = core::ColumnId::Name;
    core::SortField field = core::SortField::Name;
    bool sortable = true;
    RECT rect{};       // absolute client rect of the header cell
    RECT body_rect{};  // same x/width span for every row cell (layout single source)
    std::wstring label;
    bool right_align = false;
};

struct Visual {
    bool header = false;
    int item = -1;  // arrangement.items index for item cells
    RECT rect{};    // relative to the content viewport top-left, unscrolled
    std::wstring label;
};

struct Layout {
    int dpi = 96;
    int width = 0;
    int height = 0;

    RECT tab_strip{};
    RECT new_tab{};
    RECT caption_min{}, caption_max{}, caption_close{};
    std::vector<RECT> tab_rects;
    std::vector<RECT> tab_close_rects;

    RECT nav_row{}, back{}, forward{}, up{}, refresh{};
    RECT address{}, search{}, search_clear{}, search_go{}, address_icon{};
    std::vector<Crumb> crumbs;
    RECT crumb_trailing_chevron{};  // ">" after the last crumb (subfolders dropdown)

    RECT command_bar{}, btn_new{}, btn_cut{}, btn_copy{}, btn_paste{}, btn_rename{}, btn_share{},
        btn_delete{};
    bool show_image_actions = false;
    bool show_zip_actions = false;
    bool cmd_compact_pills = false;  // narrow window: Sort/View are icon-only
    RECT btn_set_bg{}, btn_rotate_left{}, btn_rotate_right{}, btn_extract_all{};
    RECT btn_empty_bin{}, btn_restore_all{};
    RECT btn_sort{}, btn_view{}, btn_more{}, btn_preview{}, btn_terminal{};
    // Win11 compact picker chrome (literal component: own command bar, footer field/filter/buttons).
    RECT picker_organize{}, picker_new_folder{}, picker_view{}, picker_help{};
    RECT picker_footer{}, picker_label{}, picker_field{}, picker_filter{};
    RECT picker_select{};
    RECT picker_cancel{};
    RECT picker_help_rect{}, picker_help_close{};
    RECT picker_overwrite_rect{}, picker_overwrite_yes{}, picker_overwrite_no{};

    int content_top = 0;
    int nav_w = 0;          // current physical navigation pane width (0 when hidden)
    RECT nav_divider{};     // draggable hot zone around the nav/content divider
    RECT nav_pane{}, content{}, pane{}, status{};
    RECT pane_divider{};    // draggable hot zone around the content/right-pane divider
    // Preview pane header controls (multi-selection arrows + counter) and decode box.
    RECT preview_header{}, preview_prev{}, preview_next{}, preview_counter{}, preview_area{};
    // Embedded terminal pane (same right-pane slot as Preview/Details): header with close X
    // and the monospace text grid (single source for paint, hit-test, resize and cell metrics).
    RECT terminal_header{}, terminal_close{}, terminal_area{}, terminal_text_area{};
    int terminal_cell_w = 0;
    int terminal_cell_h = 0;
    int terminal_cols = 0;
    int terminal_rows = 0;
    std::vector<NavRow> nav_rows;
    int nav_sep_y = 0;
    bool has_nav_sep = false;
    int nav_scroll_max = 0;   // physical px nav pane overflow (drag auto-scroll / wheel)

    RECT content_viewport{};
    RECT details_header{};
    RECT details_select_all{};  // header select-all checkbox rect (14x14, same paint/hit source)
    std::vector<DetailCol> detail_cols;
    int detail_total_w = 0;       // physical px sum of visible column widths
    int detail_h_scroll = 0;      // physical px horizontal offset (clamped)
    int detail_h_scroll_max = 0;  // physical px max horizontal scroll
    RECT detail_hscroll_track{}, detail_hscroll_thumb{};
    RECT scrollbar_track{}, scrollbar_thumb{};

    RECT status_details_toggle{}, status_large_toggle{};
    // This PC bottom disk-usage drawer (single source for paint + hit-test).
    RECT usage_drawer{}, usage_header{}, usage_toggle{}, usage_drive{}, usage_rescan{};
    RECT usage_legend_toggle{}, usage_legend{}, usage_legend_header{};
    RECT usage_body{}, usage_handle{};
    std::vector<RECT> usage_cell_rects;

    // Details-view "More columns" dialog (compact overlay with checkbox rows + OK/Cancel).
    RECT col_dialog_rect{}, col_dialog_ok{}, col_dialog_cancel{};
    std::vector<RECT> col_dialog_rows;

    // Settings / About overlay (Win11 Fluent panel rendered in-window).
    RECT settings_rect{}, settings_prefs_card{}, settings_fonts_card{}, settings_card{}, settings_close{}, settings_link{};
    RECT settings_tile{}, settings_name{}, settings_sub{}, settings_tagline{}, settings_status{}, settings_note{};
    RECT settings_update{}, settings_cancel{}, settings_progress{};
    // Indexed by SettingsToggleItem: 0 = restore tabs, 1 = Desktop shortcut, 2 = Start Menu shortcut.
    RECT settings_toggle_rows[3]{};
    RECT settings_toggle_switches[3]{};
    // Font size option rows: 0 = sidebar, 1 = main content, 2 = menus, 3 = top chrome.
    RECT settings_font_rows[4]{};
    RECT settings_font_buttons[4]{};

    // Folder Options dialog (Windows Folder Options style; single source for paint + hit-test).
    RECT fo_rect{}, fo_page{};
    RECT fo_tab_general{}, fo_tab_view{};
    RECT fo_group_browse{}, fo_group_click{}, fo_group_files{}, fo_group_nav{}, fo_group_pins{};
    std::vector<RECT> fo_option_rects;  // indexed by FolderOption
    RECT fo_import_pins{};
    RECT fo_restore_quick{};
    RECT fo_restore{}, fo_ok{}, fo_apply{}, fo_cancel{};
};

// Folder Options controls (indexes into Layout::fo_option_rects and hit payloads).
enum class FolderOption {
    OpenSameWindow = 0,
    OpenNewWindow,
    SingleClick,
    DoubleClick,
    AlwaysShowIcons,
    CompactView,
    ShowHidden,
    DontShowHidden,
    HideExtensions,
    HideOsFiles,
    ItemCheckBoxes,
    FullPathTitle,
    Count,
};

struct InitialWindowPlacement {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

// First-show bounds for the main (non-picker) window. Fresh installs keep the Settings
// sentinel x/y = -1: their default 1220x780 placement is logical and scales with the
// effective UI DPI. Saved placements are already physical pixels and restore as-is.
InitialWindowPlacement initial_main_window_placement(const core::Settings& saved, int dpi,
                                                     int work_left, int work_top,
                                                     int work_width, int work_height);

struct MenuItem {
    enum class Kind { Item, Separator };
    Kind kind = Kind::Item;
    std::wstring label;
    Command command = Command::None;
    MenuKind submenu = MenuKind::None;
    IconId icon = IconId::None;
    bool checked = false;
    bool radio = false;
    bool toggle = false;  // on/off state item (reserves the mark column even when unchecked)
    bool enabled = true;
    bool bold = false;
    std::wstring shortcut;
    RECT rect{};
    int data = -1;  // command payload (ColumnId or shell command id)
    int shell_icon_w = 0;
    int shell_icon_h = 0;
    std::vector<uint32_t> shell_icon_bgra;  // premultiplied BGRA (real shell icon)
    std::vector<uint32_t> shell_path;       // positional path for lazy shell submenu fetch
    std::vector<MenuItem> children;         // dynamic submenu items (shell IContextMenu)
};

struct Menu {
    MenuKind kind = MenuKind::None;
    RECT rect{};
    POINT anchor{};
    std::vector<MenuItem> items;
    bool from_context = false;
    // Win11-style open animation (fade + slight slide; context menus also scale from cursor).
    bool animating = false;
    uint64_t anim_start_ms = 0;
    int anim_duration_ms = 150;
    int anim_dx = 0;  // starting offset in logical px (slides toward 0)
    int anim_dy = 0;
    bool anim_scale = false;
    POINT anim_origin{};
    // Submenu geometry/scroll: row index in the parent menu that opened this submenu, vertical
    // scroll offset (physical px) when the menu is taller than the usable area, and content height.
    int parent_row = -1;
    int scroll = 0;
    int content_h = 0;
    bool scrollable = false;
    bool classic_style = false;  // "Show more options": render this context menu as classic
    // Win11 modern context menu: horizontal command bar (Cut/Copy/Rename/Share/Delete).
    bool command_bar = false;
    bool command_bar_top = true;
    RECT command_bar_rect{};
    RECT command_buttons[5]{};
    // Tall modern menus keep "Show more options" pinned above the bottom edge while the
    // regular item list scrolls underneath.
    bool footer_pinned = false;
    RECT footer_sep_rect{};
    RECT footer_rect{};
    int max_scroll = 0;  // for footer-pinned menus (regular scrollable menus use content_h)
};

// Per-menu metrics derived from EXPLORER_UI_SPEC.md §11 (logical px).
struct MenuStyle {
    int width = 180;
    int row_h = 32;
    int sep_h = 4;      // command-bar flyout separator block (1 px line + spacing)
    int pad_y = 4;      // submenu anchor offset
    int pad_top = 2;    // top padding (1 px border + 1 px)
    int pad_bottom = 2; // bottom padding (1 px + 1 px border)
    int mark_x = 0;     // center of bullet/check column, relative to panel left (0 = none)
    int icon_x = 0;     // center of icon column, relative to panel left (0 = none)
    int icon_size = 16;
    int text_x = 12;    // text column, relative to panel left
    int chevron_right = 12;  // chevron center distance from panel right
    int sep_inset = 0;  // separator left/right inset
    bool full_sep = true;
    bool bullet_marks = false;
    bool check_marks = false;
    bool bullet_style = false;
    bool icons = false;
    bool accent_chevron = false;  // Win11 modern flyouts: thin accent-colored submenu chevrons
    bool flyout = true;           // command-bar dropdown: 14 px text, 14 px separators, radius 8
    bool modern = false;          // Win11 modern context menu surface (vs classic shell popup)
    int radius = 8;               // panel corner radius (logical px)
    int shortcut_x = 0;           // >0: left-anchored shortcut column (modern context menu)
};

struct Hit {
    enum class Kind {
        None,
        Back, Forward, Up, Refresh, Address, Crumb, CrumbChevron, Search, SearchClear, SearchGo,
        Tab, TabClose, NewTab, CaptionMin, CaptionMax, CaptionClose,
        CmdNew, CmdCut, CmdCopy, CmdPaste, CmdRename, CmdShare, CmdDelete,
        CmdEmptyBin, CmdRestoreAll,
        CmdSetBg, CmdRotateLeft, CmdRotateRight, CmdExtractAll,
        CmdSort, CmdView, CmdMore, CmdPreview, CmdTerminal,
        NavChevron, NavRow, NavDivider, PaneDivider, PreviewPrev, PreviewNext, PreviewPane,
        TerminalClose, TerminalPane,
        DetailHeader, DetailDivider, DetailSelectAll, DetailHScroll, VScrollbar, Item,
        StatusDetails, StatusLarge,
        MenuItem, SubMenuItem, MenuCmdBar,
        ColumnDialogRow, ColumnDialogOk, ColumnDialogCancel,
        FolderOptionsTab, FolderOptionsRow, FolderOptionsOk, FolderOptionsApply, FolderOptionsCancel,
        FolderOptionsRestore, FolderOptionsImportPins, FolderOptionsRestoreQuick,
        SettingsClose, SettingsUpdate, SettingsCancel, SettingsLink, SettingsToggle, SettingsFontSize,
        UsageToggle, UsageDrive, UsageRescan, UsageLegendToggle, UsageLegendMode, UsageCell, UsageHandle,
        PickerSelect, PickerCancel,
        PickerOrganize, PickerNewFolder, PickerView, PickerHelp, PickerField, PickerFilter,
        PickerHelpClose, PickerOverwriteYes, PickerOverwriteNo,
    };
    Kind kind = Kind::None;
    int index = -1;
    int level = 0;  // menu stack level for menu-item hits (0 = main menu)
};

// All shell state, layout, painting and input handling. Headless: the Win32 host only forwards
// messages and blits the Canvas; the render harness drives the exact same handlers.
class ExplorerApp {
public:
    ExplorerApp(core::Platform& platform, core::IconProvider* icons = nullptr);
    ~ExplorerApp();

    // `preloaded` lets the host reuse its already-loaded settings instead of reading disk twice.
    void initialize(bool fresh_window = false, const core::Settings* preloaded = nullptr);
    void set_dpi(int dpi);
    void set_size(int width, int height);
    int dpi() const { return dpi_; }
    const Layout& layout() const { return layout_; }
    const Theme& theme() const { return theme_; }
    // Applies a freshly sampled wallpaper tint; returns true when the palette changed.
    bool set_title_tint(const TitleTint& tint);
    // True while any async/background work or transient overlay should defer idle RAM trim.
    bool background_busy() const;
    bool terminal_output_recent() const;
    const Fonts& fonts() const { return fonts_; }
    // Single source for item/header checkbox paint + hit rect (row_view: Details/List/header
    // inset left + vertically centered; grid/tile inset top-left); 14x14 logical.
    RECT item_checkbox_rect(const RECT& item_abs, bool row_view) const;

    void paint(Canvas& canvas);
    void relayout();

    void set_invalidate_callback(std::function<void()> cb) { on_invalidate_ = std::move(cb); }
    // Optional dirty-rect invalidation (hover/caret): host repaints only that client rect.
    // Falls back to full invalidate when the host provides no rect-aware callback.
    void set_invalidate_rect_callback(std::function<void(const RECT&)> cb) { on_invalidate_rect_ = std::move(cb); }
    // Optional coalesced invalidation for async worker completions (icons/thumbnails). When set,
    // the host may batch them into one frame instead of repainting per completed item.
    void set_async_invalidate_callback(std::function<void()> cb) { on_invalidate_async_ = std::move(cb); }
    // Repaints only the active edit field on caret blink ticks (no full-window repaint).
    void invalidate_caret();
    void set_taskbar_visibility_callback(std::function<void(bool)> cb) { on_taskbar_visibility_ = std::move(cb); }
    bool show_in_taskbar() const { return show_in_taskbar_; }
    void set_close_callback(std::function<void()> cb) { on_close_ = std::move(cb); }
    void set_picker_mode(int mode, const std::wstring& out_path);
    void set_picker_request(const core::PickerRequest& request);
    int picker_mode() const { return picker_mode_; }
    const core::PickerRequest& picker_request() const { return picker_request_; }
    void picker_auto_finish(const std::wstring& auto_result);
    const std::wstring& picker_field_text() const { return picker_field_text_; }
    bool picker_field_focused() const { return picker_field_focus_; }
    int picker_filter_index() const { return picker_filter_index_; }
    bool search_loading() const { return !tabs_.empty() && tab().search_loading; }
    const std::wstring& typeahead_buffer() const { return typeahead_buffer_; }
    const std::vector<std::wstring>& picker_last_paths() const { return picker_last_paths_; }
    bool caret_visible() const;
    int caret_blink_ms() const;
    void set_caret_blink_override(int ms) { caret_blink_override_ = ms; }
    bool caret_blinking() const;
    bool picker_overwrite_active() const { return picker_overwrite_active_; }
    bool picker_help_active() const { return picker_help_active_; }
    const std::wstring& picker_title() const { return picker_request_.title; }
    std::wstring picker_ok_label() const;
    bool picker_result_written() const { return picker_result_written_; }
    void picker_cancel() { picker_finish_cancel(); }
    // Host maps client points to screen points (classic shell context menu popup position).
    void set_client_to_screen_callback(std::function<POINT(POINT)> cb) { client_to_screen_ = std::move(cb); }
    // 0 = minimize, 1 = toggle maximize, 2 = close (wired by the Win32 host).
    void set_window_command_callback(std::function<void(int)> cb) { on_window_cmd_ = std::move(cb); }
    // LightLink "show_window" command -> restore/focus the host window.
    void set_show_window_callback(std::function<void()> cb) { on_show_window_ = std::move(cb); }
    // Host reports whether the main window is visible and not minimized (LightLink `visible`).
    void set_window_visible_provider(std::function<bool()> cb) { window_visible_ = std::move(cb); }

    // ---- input ----
    Hit hit_test(int x, int y) const;
    // True while a modal overlay owns the window so WM_NCHITTEST must stay HTCLIENT
    // (no caption drag/double-click maximize behind menus/dialogs/picker modals).
    bool nchittest_client_only() const;
    // `from_wheel` = synthetic pointer sync from WM_MOUSEWHEEL: updates cursor/hover but never
    // arms or executes single-click point-to-select.
    void mouse_move(int x, int y, bool ctrl = false, bool shift = false, bool from_wheel = false);
    void mouse_leave();
    void mouse_down(int x, int y, bool right, bool ctrl, bool shift, bool double_click,
                    bool alt = false);
    // `right` selects the right-button release path (held right-drag marquee then menu).
    void mouse_up(int x, int y, bool right = false, bool ctrl = false, bool shift = false,
                  bool alt = false);
    void mouse_wheel(int delta, bool horizontal = false, bool ctrl = false);
    void prewarm_shell_context();
    // Minimized/hidden window: drop warm shell-menu helper processes until the next use.
    void suspend_shell_context();
    void middle_click(int x, int y);
    bool key_down(int vk, bool ctrl, bool shift, bool alt);
    void char_input(wchar_t ch);

    // ---- user actions ----
    void navigate(const std::wstring& path, const std::wstring& select_path = {});
    // External shell reveal/select (IShellWindows / SHOpenFolderAndSelectItems / /select).
    // Reuses an already-loaded matching tab/folder without re-enumerating from disk.
    void reveal_items(const std::wstring& folder, const std::vector<std::wstring>& item_paths,
                      bool deselect_others = true);
    void go_back();
    void go_forward();
    void go_up();
    void refresh();
    void mark_inactive_tabs_stale();
    void mark_inactive_tabs_for_change(core::FileChangeKind kind, const std::wstring& item1,
                                       const std::wstring& item2);
    void new_tab();
    void reopen_closed_tab();
    void open_in_new_tab(const std::wstring& path);
    bool close_tab(int index);
    void activate_tab(int index);
    void open_item(int arrangement_index);
    void system_theme_changed();
    // Popup animation clock/tick (host timer drives animation_tick while menu_animating()).
    void set_animation_clock(std::function<uint64_t()> clock) { animation_clock_ = std::move(clock); }
    void set_animations_enabled(bool enabled) { animations_enabled_ = enabled; }
    bool menu_animating() const;
    void animation_tick();
    void finish_menu_animations();
    void clear_notice();
    void shutdown();
    void set_window_state(int x, int y, int w, int h, bool maximized);
    core::Settings current_settings() const;

    // ---- Settings / updates ----
    void open_settings();
    void close_settings();
    static constexpr const wchar_t* kAboutGithubLabel = L"LightExplorer on GitHub";
    bool settings_active() const { return settings_active_; }
    UpdateUiState update_state() const { return update_state_; }
    const std::wstring& update_status() const { return update_status_; }
    int update_progress() const { return update_progress_; }
    int settings_focus() const { return settings_focus_; }
    bool settings_focus_visible() const { return settings_focus_visible_; }
    int nav_font_size() const { return nav_font_size_; }
    int main_font_size() const { return main_font_size_; }
    int menu_font_size() const { return menu_font_size_; }
    int chrome_font_size() const { return chrome_font_size_; }
    bool thispc_usage_open() const { return usage_open_; }
    bool usage_visible() const { return usage_visible_; }
    bool usage_scanning() const { return usage_scanning_; }
    bool usage_has_result() const { return usage_has_result_; }
    size_t usage_cell_count() const { return usage_cells_.size(); }
    const std::vector<core::TreemapCell>& usage_cells() const { return usage_cells_; }
    int usage_hover_cell() const { return hover_.kind == Hit::Kind::UsageCell ? hover_.index : -1; }
    int usage_legend_mode() const { return usage_legend_mode_; }
    uint64_t usage_entries() const { return usage_entries_; }
    const std::wstring& usage_root() const { return usage_current_root_; }
    bool settings_update_enabled() const;
    bool settings_toggle_enabled(int index) const;
    bool settings_cancel_visible() const { return settings_active_ && update_state_ == UpdateUiState::Downloading; }
    // Drives the Updates card (primary adaptive action / cancel / focus activation).
    void settings_update_action();
    void settings_cancel_download();

    // ---- Folder Options dialog ----
    void open_folder_options();
    void close_folder_options();
    void folder_options_apply();
    void folder_options_restore_defaults();
    void folder_options_select_tab(int tab);
    void folder_options_activate(int option);
    void folder_options_click(const Hit& hit);
    void folder_options_move_focus(int delta);
    void folder_options_activate_focus();
    bool folder_options_active() const { return folder_options_active_; }
    int folder_options_tab() const { return folder_options_tab_; }
    bool folder_options_dirty() const;
    const core::FolderOptions& folder_options_pending() const { return folder_options_pending_; }
    const std::wstring& folder_options_import_status() const { return folder_options_import_status_; }
    core::FolderOptions current_folder_options() const;
    // Merges Explorer's pinned Quick access folders into LightExplorer's pinned list without
    // duplicates, persists settings if anything was added, and refreshes the nav sidebar.
    // Returns the number of newly added pins; `status` receives user-facing feedback.
    int import_explorer_pins(std::wstring* status = nullptr);
    bool single_click() const { return single_click_; }
    bool open_new_window() const { return open_new_window_; }
    bool hide_os_files() const { return hide_os_files_; }
    bool always_show_icons() const { return always_show_icons_; }
    bool full_path_title() const { return full_path_title_; }
    // Window title decision: full path when "Display the full path in the title bar" is on.
    std::wstring window_title() const;
    // Pointer feedback (single-click mode): hand over actionable items and underlined item titles.
    bool wants_hand_cursor() const;
    bool wants_hand_cursor_for(Hit::Kind hit_kind) const;
    bool wants_ibeam_cursor() const;
    bool wants_ibeam_cursor_for(POINT pt, Hit::Kind hit_kind) const;
    bool item_title_underlined(bool selected, bool hovered) const { return single_click_ && (selected || hovered); }
    bool hover_select_armed() const { return hover_select_armed_; }
    void window_deactivated();

    // LightLink ("explorer") state: call once per second from the host timer (headless-safe).
    void lightlink_tick();

    // Screen-reader focus target (custom-drawn menu row / settings control) for MSAA.
    struct AccessibleItem {
        bool active = false;
        std::wstring name;
        bool checkable = false;
        bool checked = false;
        bool radio = false;
        bool enabled = true;
        bool menu = true;
    };
    AccessibleItem accessible_item() const;

    // ---- accessors (tests / harness) ----
    size_t tab_count() const { return tabs_.size(); }
    int active_tab_index() const { return active_; }
    int tab_context_target() const { return tab_context_index_; }
    TabState& tab() { return tabs_[static_cast<size_t>(active_)]; }
    const TabState& tab() const { return tabs_[static_cast<size_t>(active_)]; }
    const TabState& tab_at(size_t i) const { return tabs_[i]; }
    const std::vector<Visual>& visuals() const { return visuals_; }
    int content_height() const { return content_height_; }
    int scroll_max() const { return scroll_max_; }
    const std::vector<Menu>& menus() const { return menus_; }
    const std::wstring& notice() const { return notice_; }
    bool notice_is_error() const { return notice_error_; }
    bool columns_dialog_active() const { return columns_dialog_active_; }
    bool detail_resizing() const { return column_resize_active_; }
    bool header_dragging() const { return header_press_active_ && header_drag_active_; }
    int header_drag_source() const { return static_cast<int>(header_drag_id_); }
    int header_drop_index() const { return header_drop_index_; }
    int header_menu_target() const { return static_cast<int>(column_menu_target_); }
    int detail_h_scroll() const { return detail_h_scroll_; }
    bool column_visible(core::ColumnId id) const;
    int column_width(core::ColumnId id) const;
    // Single-source displayed column width (logical px): Recycle Bin uses its own compact
    // default widths until the user resizes a column (persisted ColumnPref then wins).
    int detail_column_display_width(core::ColumnId id) const;
    const std::vector<core::ColumnPref>& columns() const { return columns_; }
    bool rename_active() const { return rename_active_; }
    bool path_edit_active() const { return path_edit_active_; }
    const std::wstring& path_edit_text() const { return path_edit_text_; }
    const std::wstring& rename_text() const { return rename_text_; }
    bool search_focused() const { return search_focus_; }
    // Inserts single-line clipboard text into the active edit field (address bar, search,
    // rename, picker field). Returns true when text was pasted.
    bool paste_text_into_active_edit();
    // Text-edit selection/clipboard helpers shared by the edit context menu and Ctrl+C/X/A.
    bool active_edit_has_text() const;
    bool active_edit_selection_active() const;
    bool edit_copy_or_cut(bool cut);
    bool edit_select_all();
    // Optional Details "Folder size" column state (session cache; ready values only).
    bool folder_size_ready(const std::wstring& path, uint64_t& bytes) const;
    std::wstring folder_size_display(const core::FileEntry& entry) const;
    size_t folder_size_pending() const { return folder_size_tokens_.size(); }
    bool preview_pane() const { return preview_pane_; }
    bool details_pane() const { return details_pane_; }
    int preview_width() const { return preview_width_; }
    int pane_width() const { return (preview_pane_ || terminal_visible()) ? preview_width_ : pane_width_; }
    // ---- embedded terminal pane (right-pane slot, one session per main window) ----
    bool terminal_pane() const { return terminal_pane_; }
    bool terminal_visible() const { return terminal_pane_ && !preview_pane_ && !details_pane_; }
    bool terminal_focused() const { return terminal_focus_; }
    // Active embedded shell session (PowerShell or Terminal/cmd); each mode keeps its own
    // persistent session alive while the other mode is displayed.
    bool terminal_session_started() const;
    bool terminal_session_started_for(TerminalShell shell) const;
    bool terminal_session_started_for_mode(TerminalMode mode) const;
    // Blinking cursor model shared with the edit fields (GetCaretBlinkTime; solid on INFINITE).
    bool terminal_cursor_blinking() const;
    bool terminal_cursor_visible() const;
    bool terminal_exited() const;
    bool terminal_exited_for(TerminalShell shell) const;
    bool terminal_exited_for_mode(TerminalMode mode) const;
    TerminalShell terminal_shell() const { return terminal_mode_shell(terminal_mode_); }
    TerminalMode terminal_mode() const { return terminal_mode_; }
    const std::wstring& terminal_error() const;
    const std::wstring& terminal_error_for(TerminalShell shell) const;
    const std::wstring& terminal_error_for_mode(TerminalMode mode) const;
    const TerminalVt& terminal_screen() const;
    const TerminalVt& terminal_screen_for(TerminalShell shell) const;
    const TerminalVt& terminal_screen_for_mode(TerminalMode mode) const;
    TerminalBackend* terminal_backend() const;
    TerminalBackend* terminal_backend_for(TerminalShell shell) const;
    TerminalBackend* terminal_backend_for_mode(TerminalMode mode) const;
    // Injects deterministic backends per embedded mode (render harness); stops any live
    // sessions and creates one backend object per mode without starting processes.
    void set_terminal_backend_factory(std::function<std::unique_ptr<TerminalBackend>(TerminalMode)> factory);
    // Drains backend output into the VT screen (idempotent; paint calls it too).
    void terminal_tick();
    void toggle_terminal_pane();
    int preview_index() const { return tabs_.empty() ? 0 : static_cast<int>(tab().preview_index); }
    int preview_count() const { return static_cast<int>(selected_entries().size()); }
    const core::FileEntry* active_preview_entry() const;
    bool preview_pane_focused() const { return preview_focus_; }
    bool preview_resizing() const { return pane_resize_active_ && pane_resize_preview_; }
    bool pane_resizing() const { return pane_resize_active_; }
    bool preview_cache_bounded() const { return preview_cache_size() <= 16 && preview_cache_bytes() <= 32u * 1024u * 1024u; }
    size_t preview_cache_size() const { return preview_cache_.size(); }
    size_t preview_pending_count() const { return preview_pending_.size(); }
    size_t preview_cache_bytes() const { return preview_cache_bytes_; }
    void step_preview(int delta);
    // Preview cache lookup/request for tests (same path the paint code uses).
    const core::PreviewResult* preview_for(const core::FileEntry& entry, int max_w, int max_h);
    // Debounced vector re-render (PDF/AI/Office) driven by the host timer; headless tests set
    // a deterministic clock + call preview_tick().
    void set_preview_clock(std::function<uint64_t()> cb) { preview_clock_ = std::move(cb); }
    bool preview_refresh_pending() const { return !preview_settle_key_.empty(); }
    uint64_t preview_settle_remaining_ms() const;
    bool preview_tick();
    int preview_render_count() const { return preview_render_count_; }
    bool preview_settle_pending() const { return !preview_settle_key_.empty(); }
    bool marquee_active() const { return marquee_active_; }
    // True while the active marquee was started by holding the right mouse button.
    bool marquee_from_right() const { return marquee_active_ && marquee_right_; }
    // Navigation pane keyboard focus row index (-1 = the content list owns the keyboard).
    int nav_keyboard_focus() const { return nav_focus_; }
    // Internal item drag toward the Quick access sidebar (pin by drop).
    bool item_drag_pending() const { return item_drag_pending_; }
    bool item_drag_active() const { return item_drag_active_; }
    bool item_drag_over_sidebar() const { return item_drag_active_ && item_drag_over_sidebar_; }
    // Pins path-based Quick access entries (files/folders), prunes missing pins, dedupes
    // case-insensitively, persists settings and refreshes the sidebar. Returns added count.
    // drop_index < 0 appends; otherwise inserts AT the drop slot in the visible Quick order.
    int pin_paths(const std::vector<std::wstring>& paths, int drop_index = -1);
    // Restores hidden default known folders in default order (Desktop..Videos). Returns count.
    int restore_quick_access_defaults();
    bool quick_default_removed(int folder_kind) const;
    std::vector<int> quick_removed_defaults() const { return removed_defaults_; }
    // Sidebar Quick access drag-reorder state (paint/hit/tests share the same values).
    bool nav_drag_pending() const { return nav_drag_pending_; }
    bool nav_drag_active() const { return nav_drag_active_; }
    int nav_drop_index() const { return nav_drop_index_; }
    int nav_drop_y() const { return nav_drop_y_; }
    int item_drop_index() const { return item_drag_over_sidebar_ ? item_drop_index_ : -1; }
    int item_drop_y() const { return item_drag_over_sidebar_ ? item_drop_y_ : -1; }
    const std::wstring& nav_drag_path() const { return nav_drag_path_; }
    // Content view metadata strings (shared by paint and tests): left secondary line + right size.
    void content_metadata(const core::FileEntry& entry, std::wstring& left, std::wstring& right) const;
    int columns_dialog_focus() const { return columns_dialog_focus_; }
    bool columns_dialog_focus_visible() const { return columns_dialog_focus_visible_; }
    // External shell drop (OLE drop target / WM_DROPFILES): pins paths over the nav sidebar,
    // otherwise copies/moves them into the folder under the cursor (or the current folder).
    // `effect` is a DROPEFFECT bitmask (1 copy, 2 move).
    bool drop_external_paths_at(const std::vector<std::wstring>& paths, int x, int y,
                                uint32_t effect = 1);
    // Effect to display while dragging external files over the window (0 = none).
    uint32_t drop_effect_at(int x, int y, uint32_t allowed_effects, bool ctrl, bool shift,
                            const std::vector<std::wstring>& sources = {}, bool alt = false) const;
    // Right-button drag-drop menu (Copy/Move/Create shortcut/Cancel for content targets, Pin
    // here/Cancel for sidebar, Move here/Cancel for Recycle Bin targets).
    void show_right_drag_drop_menu(const std::vector<std::wstring>& paths, int x, int y);
    bool item_drag_right() const { return item_drag_right_; }
    bool item_drag_over_recycle() const { return item_drag_over_recycle_; }
    // True while a mouse press owns capture (rubber band, caption button press, nav resize, drag).
    bool mouse_captured() const
    {
        return marquee_active_ || nav_resize_active_ || pane_resize_active_ || column_resize_active_ ||
               usage_drag_active_ || hscroll_drag_active_ || scroll_drag_active_ || header_press_active_ ||
               item_drag_pending_ || item_drag_active_ || nav_drag_pending_ || nav_drag_active_ ||
               columns_dialog_pressed_.kind != Hit::Kind::None || pressed_.kind != Hit::Kind::None;
    }
    bool nav_resizing() const { return nav_resize_active_; }
    int nav_width() const { return nav_width_; }
    void mouse_capture_lost();
    // Current rubber-band rectangle in client coordinates (clamped to the content viewport;
    // empty when no marquee is active).
    RECT marquee_rect() const;
    // Rubber-band rectangle in unclipped content coordinates (independent of scroll offset).
    RECT marquee_content_rect() const;
    // Ends the rubber band without applying further changes; restores the pre-drag selection
    // when `restore` is true (Esc / capture loss).
    void cancel_marquee();
    size_t thumb_cache_size() const { return thumb_cache_.size(); }
    size_t thumb_pending_count() const { return thumb_pending_.size(); }
    bool show_hidden() const { return show_hidden_; }
    bool show_extensions() const { return show_extensions_; }
    bool show_nav_pane() const { return show_nav_pane_; }
    bool compact_view() const { return compact_view_; }
    bool item_check_boxes() const { return item_check_boxes_; }
    bool context_menu_modern() const { return context_menu_modern_; }
    const std::vector<std::wstring>& pinned_folders() const { return pinned_; }
    const std::vector<std::wstring>& clipboard_paths() const { return clipboard_paths_; }
    bool clipboard_cut() const { return clipboard_cut_; }
    bool has_clipboard() const { return has_clipboard_; }
    bool take_close_request()
    {
        const bool value = close_requested_;
        close_requested_ = false;
        return value;
    }
    std::wstring folder_title() const;
    bool in_recycle_bin() const;

private:
    // layout
    int S(int logical) const;
    // Command-bar enablement (single source for layout, paint, hit-test and input).
    bool cmd_new_enabled() const;
    bool cmd_selection_enabled() const;
    bool cmd_rename_enabled() const;
    bool cmd_paste_enabled() const;
    MenuStyle menu_style(MenuKind kind, bool force_classic = false) const;
    bool modern_context_bar_applicable() const;
    Command modern_context_bar_command(int index) const;
    bool modern_context_bar_enabled(int index) const;
    void activate_modern_context_bar(int index);
    void relayout_tabs();
    void relayout_nav_row();
    void relayout_command_bar();
    void relayout_content_frame();
    void relayout_nav_pane();
    void layout_visuals();
    void layout_columns_dialog();
    void layout_settings();
    void layout_folder_options();
    void layout_picker();
    void layout_picker_overlays();
    void compute_crumbs();
    std::vector<Crumb> build_crumbs(const std::wstring& path) const;
    std::wstring drive_display_for(const std::wstring& root) const;

    // painting
    void paint_tab_strip(Canvas& c);
    void paint_nav_row(Canvas& c);
    void paint_command_bar(Canvas& c);
    void paint_nav_pane(Canvas& c);
    void paint_content(Canvas& c);
    void paint_this_pc(Canvas& c, const TabState& t, const Visual& v, const core::FileEntry& entry,
                       bool selected, bool hovered);
    void paint_grid_item(Canvas& c, const TabState& t, const Visual& v, const core::FileEntry& entry,
                         bool selected, bool hovered);
    void paint_row_item(Canvas& c, const TabState& t, const Visual& v, const core::FileEntry& entry,
                        bool selected, bool hovered, bool list_mode);
    void paint_tile_item(Canvas& c, const TabState& t, const Visual& v, const core::FileEntry& entry,
                         bool selected, bool hovered, bool content_mode);
    void paint_group_header(Canvas& c, const Visual& v, bool row_based, bool grid_based, bool tiles_based);
    void paint_details_header(Canvas& c);
    void paint_pane(Canvas& c);
    void paint_preview(Canvas& c, const RECT& area);
    void paint_details_pane(Canvas& c, const RECT& area);
    void paint_terminal(Canvas& c);
    void paint_status(Canvas& c);
    void paint_rename_overlay(Canvas& c);
    void paint_drag_overlay(Canvas& c);
    void paint_menus(Canvas& c);
    void paint_columns_dialog(Canvas& c);
    void paint_settings(Canvas& c);
    void paint_folder_options(Canvas& c);
    void draw_item_title(Canvas& c, const UiFont& font, const std::wstring& text, const RECT& r,
                         UINT format, COLORREF color, bool underline);
    void paint_picker_command_bar(Canvas& c);
    void paint_picker_footer(Canvas& c);
    void paint_picker_overlays(Canvas& c);
    std::wstring column_value(const core::FileEntry& entry, core::ColumnId id) const;
    std::wstring column_header_label(core::ColumnId id) const;
    int detail_col_fit_width(core::ColumnId id) const;
    void auto_fit_column(core::ColumnId id);
    void auto_fit_all_columns();
    void reset_default_columns();
    void toggle_column(core::ColumnId id);
    void move_column(core::ColumnId dragged, int to_visible_index);
    int header_drop_index_for_x(int x) const;
    core::ColumnPref* column_pref(core::ColumnId id);
    const core::ColumnPref* column_pref(core::ColumnId id) const;
    void open_header_column_menu(int visible_col_index, POINT anchor);
    // Breadcrumb chevron dropdown (sibling folders / hidden ancestors / subfolders; drives at root).
    void open_crumb_drop(int chevron_index, POINT anchor);
    void scroll_detail_horizontal(int logical_delta);
    void open_columns_dialog();
    void close_columns_dialog();
    void apply_columns_dialog();
    uint64_t menu_clock_now() const;
    uint64_t menu_hover_delay_ms() const;
    int menu_close_target_at(int x, int y) const;
    double menu_open_progress(const Menu& menu) const;
    void draw_menu(Canvas& c, const Menu& menu, int level);
    void draw_menu_content(Canvas& c, const Menu& menu, int level);
    void draw_item_icon(Canvas& c, const core::FileEntry& e, int x, int y, int px);
    void draw_thumb_or_icon(Canvas& c, const core::FileEntry& e, const RECT& box, int icon_px,
                            bool allow_thumb);
    void request_icon_async(const core::FileEntry& e, int px);
    void draw_field(Canvas& c, const RECT& r, bool focused);
    void draw_separator_v(Canvas& c, int x, int y0, int y1);
    std::vector<std::wstring> wrap_text(Canvas& c, const UiFont& font, const std::wstring& text,
                                        int max_width, int max_lines);
    bool selection_inactive() const;

    // data / state helpers
    TabState* active_tab();
    const TabState* active_tab() const;
    void load_tab(int tab_index);
    void on_enum_done(int tab_index, uint64_t generation, core::EnumResult result);
    void on_drives_done(int tab_index, uint64_t generation, std::vector<core::DriveInfo> drives);
    void reveal_pending_path();
    void rebuild_items(int tab_index, bool keep_selection, bool partial = false);
    void update_preview_text();
    void step_preview_internal(int delta);
    void clear_preview_cache();
    void trim_preview_cache();
    void cancel_pending_previews();
    void disable_preview_state();
    void clear_preview_settle();
    void schedule_preview_settle(const core::FileEntry& entry, int max_w, int max_h);
    void start_preview_request(const core::FileEntry& entry, int max_w, int max_h);
    uint64_t preview_now() const;
    void on_preview_done(const std::wstring& key, uint64_t request_id, core::PreviewResult result);
    int pane_max_width_logical() const;
    void refresh_with_selection();
    std::vector<std::wstring> selected_paths() const;
    std::vector<std::wstring> selected_paths_for(const TabState& t) const;
    std::vector<const core::FileEntry*> selected_entries() const;
    void clear_hover_state();
    void refresh_hover_after_scroll();
    void open_folder_target(const std::wstring& path);
    void prepare_navigation();
    void invalidate_inactive_tabs_enumeration(int active_index);
    int rename_target_index() const;
    std::vector<std::wstring> current_names() const;
    const Visual* visual_for(int arrangement_item) const;
    RECT rename_edit_rect() const;
    int item_at(int x, int y) const;
    // Painted Details content boxes (icon/text/checkbox) per arrangement item, so a press on
    // empty white space inside a row starts marquee while real content keeps item drag.
    mutable std::vector<std::pair<int, RECT>> detail_hot_;
    void add_detail_hot(int item, const RECT& r) const { detail_hot_.push_back({ item, r }); }
    void add_detail_hot_text(int item, const UiFont& font, const std::wstring& s, const RECT& cell,
                             UINT fmt) const;
    void add_detail_content_rects(int item, const RECT& row, const core::FileEntry& entry) const;
    bool on_detail_content(int item, int x, int y) const;
    bool item_checkbox_contains(const RECT& abs_item, int x, int y) const;
    void cmd_toggle_select_all();
    bool draw_shell_folder_icon(Canvas& c, const std::wstring& path, const std::wstring& name, int x, int y,
                                int px, bool is_drive, bool is_dir = true, bool is_image = false);
    void ensure_visible(int arrangement_item);
    void select_arrangement_item(int index, bool ctrl, bool shift);
    void move_selection(int dx, int dy, bool extend);
    void update_marquee_selection();
    // Edge auto-scroll while a marquee is held near/beyond the viewport top or bottom: the host
    // animation timer keeps ticking while marquee_autoscroll_ready() is true so holding still at
    // the edge keeps scrolling (wheel/keyboard scrolling stays independent).
    bool marquee_autoscroll_ready() const;
    void marquee_autoscroll_step();
    void clamp_scroll(TabState& t);
    // Clears transient pointer/mouse state (hover, pressed, drags, marquee, point-to-select
    // arming) whenever the active view/tab/navigation/selection context changes so stale
    // mouse moves can never act on rects/items of a different view.
    void reset_pointer_state();

    // actions
    void begin_path_edit();
    void commit_path_edit();
    void cancel_path_edit();
    void begin_search();
    void end_search_focus(bool clear_query);
    void begin_rename();
    bool commit_rename();
    void cancel_rename();
    void request_delete(bool permanent);
    void perform_delete(const std::vector<std::wstring>& paths, bool permanent);
    void report_operation_error(const std::wstring& title, const std::wstring& detail);
    void copy_selection(bool cut);
    void paste_clipboard();
    void open_selected();
    void open_with_selected();
    void properties_selected();
    void show_in_explorer_selected();
    void set_background_selected();
    void rotate_selected(bool left);
    void cmd_new_folder();
    void cmd_new_text();
    void cmd_new_bitmap();
    void cmd_new_shortcut();
    void cmd_new_zip_folder();
    void cmd_compress_selected();
    void cmd_extract_selected();
    void cmd_extract_here();
    void cmd_edit_notepad();
    void cmd_send_to(core::KnownFolder folder);
    bool cmd_empty_bin_enabled() const;
    bool cmd_restore_all_enabled() const;
    void cmd_empty_recycle_bin();
    void cmd_restore_all_recycle();
    void cmd_restore_recycle_selected();
    void cmd_delete_recycle_selected();
    void refresh_shell_context_menu(bool force_classic = false);
    void release_shell_context();
    void schedule_shell_context_prefetch(bool force = false);
    void schedule_hover_context_prefetch(const Hit& h);
    void clear_menu_ui();
    void activate_menu_item(const MenuItem& item);
    void settings_start_check();
    void settings_start_download();
    void settings_start_install();
    void on_update_checked(core::UpdateCheckResult result);
    void on_update_progress(int pct);
    void on_update_downloaded(core::UpdateDownloadResult result);
    void on_update_installed(core::UpdateInstallResult result);
    void settings_move_focus(int delta);
    void settings_activate_focus();
    void settings_clamp_focus();
    void settings_toggle_action(int index);
    void settings_cycle_font(int which);
    void apply_font_sizes();
    void settings_open_link();
    // This PC disk-usage drawer (on-demand worker; idle when collapsed/hidden).
    void refresh_usage_drives();
    void sync_usage_visibility();
    void start_usage_scan();
    void cancel_usage_scan();
    void toggle_usage_drawer();
    void toggle_usage_legend();
    void toggle_usage_legend_mode();
    void cycle_usage_drive();
    void rescan_usage();
    void layout_usage_cells();
    void paint_thispc_usage(Canvas& c);
    std::vector<int> settings_focus_order() const;
    void cmd_add_favorite();
    void cmd_copy_path();
    void cmd_select_none();
    void cmd_invert_selection();
    void cmd_status_details();
    void cmd_status_large();
    void cmd_pin_selected();
    void cmd_create_shortcut_selected();
    void cmd_run_as_admin_selected();
    void set_view(core::ViewMode mode);
    void set_sort(core::SortField field);
    void set_sort_dir(core::SortDirection dir);
    void set_group(core::GroupField group);
    void toggle_details_pane();
    void toggle_preview_pane();
    // Embedded terminal lifecycle/actions (right-pane slot; session survives pane switches).
    struct TerminalSession {
        std::unique_ptr<TerminalBackend> backend;
        TerminalVt vt;
        bool started = false;
        bool exited = false;
        std::wstring error;
    };
    TerminalSession& terminal_session(TerminalMode mode);
    const TerminalSession& terminal_session(TerminalMode mode) const;
    TerminalSession& active_terminal_session() { return terminal_session(terminal_mode_); }
    const TerminalSession& active_terminal_session() const { return terminal_session(terminal_mode_); }
    void ensure_terminal_backends();
    std::wstring terminal_cwd() const;
    // Starts a fresh session for `mode`; admin starts open a UAC-elevated helper and never
    // deactivate the previously visible session until they succeed (cancel keeps prior state).
    bool start_terminal_session(TerminalMode mode, bool deactivate_others);
    void stop_terminal_session(TerminalMode mode);
    void stop_all_terminal_sessions();
    void close_terminal_pane();
    void select_terminal_mode(TerminalMode mode);
    void terminal_write(const std::string& bytes);
    bool terminal_key(int vk, bool ctrl, bool shift, bool alt);
    void terminal_char(wchar_t ch);
    void terminal_paste_clipboard();
    void terminal_sync_size();
    bool terminal_poll();
    std::wstring terminal_title() const;
    uint64_t terminal_clock_now() const;
    void reset_terminal_caret_clock();
    RECT terminal_cursor_rect() const;
    void toggle_hidden();
    void toggle_extensions();
    void toggle_nav_pane();
    void toggle_compact_view();
    void toggle_item_check_boxes();
    void toggle_context_menu_modern();
    void add_pinned_path(const std::wstring& path);
    void persist_settings();
    void unpin_path(const std::wstring& path);
    int known_folder_kind_for_path(const std::wstring& path) const;
    bool quick_path_available(const std::wstring& path, const std::wstring& onedrive) const;
    bool sanitize_quick_model();
    int quick_drop_index_for_y(int y, const std::wstring& exclude_path, int* out_line_y) const;
    void cancel_item_drag();
    // Starts the native OLE drag-out for the pressed/selected items (blocking until drop/cancel).
    bool start_file_drag(int x, int y);
    bool drop_destination_at(int x, int y, std::wstring* dest) const;
    bool nav_recycle_row_at(int x, int y) const;
    // Navigation-pane drop target: Quick access row edges pin (insertion line); row center
    // drops into that folder; gaps inside the pane act as a pin slot.
    enum class NavDropMode { None, Pin, Folder };
    NavDropMode nav_drop_target_at(int x, int y, std::wstring* folder) const;
    bool drop_target_is_recycle_at(int x, int y) const;
    bool apply_drop_to_folder(const std::vector<std::wstring>& paths, const std::wstring& dest,
                              uint32_t effect);
    bool recycle_drop_paths(const std::vector<std::wstring>& paths);
    bool create_shortcuts_in_folder(const std::vector<std::wstring>& paths,
                                    const std::wstring& dest);
    void arm_item_drag(int x, int y, int hit_index, bool right, bool single_open,
                       bool deferred_collapse, bool deferred_toggle = false);
    void begin_item_drag(int x, int y);
    void cancel_nav_drag();
    void update_nav_drag_drop(int x, int y);
    void update_item_drag_drop(int x, int y);
    void columns_dialog_move_focus(int delta);
    void columns_dialog_toggle_focus();
    void columns_dialog_activate_focus();
    bool paste_text_field(std::wstring& target, bool& replace_flag);
    std::wstring* active_edit_text_ptr();
    bool* active_edit_replace_ptr();
    void open_edit_context_menu(int x, int y);
    // Folder-size column async lifecycle (zero work while column hidden/off).
    void cancel_pending_folder_sizes(bool clear_cache);
    void update_folder_size_requests();
    void on_folder_size_done(uint64_t generation, const std::wstring& key, core::FolderSizeResult result);
    static std::wstring folder_size_key(const std::wstring& path);
    void activate_hit(const Hit& hit, bool ctrl, bool shift, bool double_click, bool alt = false);
    void open_menu(MenuKind kind, POINT anchor, bool from_context);
    void open_anchored_menu(MenuKind kind);
    void open_submenu(MenuKind kind, bool focus_first = false, int parent_row = -1, int parent_level = 0);
    void open_context_menu_keyboard();
    void menu_move_focus(int delta);
    bool menu_activate_hover();
    void close_menus();
    std::vector<MenuItem> build_menu_items(MenuKind kind, bool force_classic = false) const;
    void convert_shell_menu_entries(const std::vector<core::ShellMenuEntry>& list,
                                    std::vector<MenuItem>& dst,
                                    const std::vector<uint32_t>& base_path) const;
    void position_menus();
    void execute_command(Command command, int data = -1);
    void invalidate();
    void invalidate_rect(const RECT& rect);
    void invalidate_menus_area();
    void invalidate_async();
    bool hit_bounds(const Hit& h, RECT& out) const;
    void invalidate_hit_change(const Hit& old_hit, const Hit& new_hit);
    RECT caret_rect() const;
    void set_notice(const std::wstring& text, bool error = false);
    void clear_thumb_cache();
    void trim_thumb_cache();
    const core::ThumbResult* thumb_for(const core::FileEntry& entry, int px);
    void on_thumb_done(const std::wstring& key, uint64_t request_id, core::ThumbResult result);
    void cancel_pending_thumbs();

    core::Platform& platform_;
    core::IconProvider* icons_ = nullptr;
    Theme theme_;
    Fonts fonts_;
    int dpi_ = 96;
    int client_w_ = 1200;
    int client_h_ = 760;
    Layout layout_;

    std::vector<TabState> tabs_;
    int active_ = 0;
    std::vector<std::wstring> pinned_;          // visible Quick access order (defaults + pins)
    std::vector<int> removed_defaults_;         // hidden default KnownFolder kinds
    int nav_scroll_ = 0;                        // physical px vertical scroll of nav rows
    std::vector<core::DriveInfo> drives_;
    bool this_pc_expanded_ = true;
    bool show_hidden_ = false;
    bool show_extensions_ = false;
    bool hide_os_files_ = true;
    bool always_show_icons_ = false;
    bool single_click_ = false;
    bool open_new_window_ = false;
    bool full_path_title_ = false;
    bool hover_select_armed_ = false;  // single-click point-to-select needs one fresh move after context change
    bool folder_options_active_ = false;
    int folder_options_tab_ = 0;  // 0 = General, 1 = View
    core::FolderOptions folder_options_pending_;
    int folder_options_focus_ = -1;  // index into folder_options_focus_
    bool folder_options_focus_visible_ = false;
    std::wstring folder_options_import_status_;
    std::vector<Hit> folder_options_focus_order_;
    bool nav_hover_ = false;  // pointer over the nav pane: disclosure chevrons visible
    bool show_nav_pane_ = true;
    bool compact_view_ = false;
    bool item_check_boxes_ = false;
    bool context_menu_modern_ = true;  // Win11 modern context menu (vs classic shell style)
    bool show_in_explorer_entry_ = true;  // mirrored in HKCU for the Explorer hook DLL
    bool preview_pane_ = false;
    bool details_pane_ = false;
    bool show_in_taskbar_ = true;
    int nav_width_ = 222;
    int pane_width_ = 275;
    int preview_width_ = 320;
    bool preview_focus_ = false;
    // Embedded terminal pane: one persistent session per embedded shell (PowerShell / cmd)
    // in the main window, preserved across mode switches, Preview/Details toggles and tab
    // navigation; only the close X (kills all embedded sessions), process exit + reopen, or
    // app shutdown resets them.
    std::function<std::unique_ptr<TerminalBackend>(TerminalMode)> terminal_backend_factory_;
    TerminalSession terminal_sessions_[4];  // indexed by TerminalMode
    bool terminal_pane_ = false;
    bool terminal_focus_ = false;
    TerminalMode terminal_mode_ = TerminalMode::PowerShell;  // active/displayed embedded mode
    int terminal_cols_ = 0;
    int terminal_rows_ = 0;
    uint64_t terminal_caret_epoch_ = 0;
    uint64_t terminal_last_output_ms_ = 0;
    bool pane_resize_active_ = false;
    bool pane_resize_preview_ = false;
    int pane_resize_start_x_ = 0;
    int pane_resize_start_w_ = 0;
    int theme_mode_ = 0;
    int window_x_ = -1;
    int window_y_ = -1;
    int window_w_ = 1220;
    int window_h_ = 780;
    bool window_maximized_ = false;
    uint64_t next_generation_ = 1;

    std::vector<Visual> visuals_;
    std::vector<int> visual_index_;  // arrangement item -> visuals_ index (O(1) hover bounds)
    int content_height_ = 0;
    int scroll_max_ = 0;

    Hit hover_;
    Hit pressed_;
    POINT mouse_{ -1, -1 };
    std::vector<Menu> menus_;
    // Hover dwell before opening/switching a submenu (Win11-like generous micro delay).
    MenuKind pending_submenu_kind_ = MenuKind::None;
    int pending_submenu_row_ = -1;
    int pending_submenu_level_ = -1;
    uint64_t pending_submenu_since_ = 0;
    uint64_t pending_submenu_delay_ms_ = 150;
    // Grace window before an open submenu closes after the pointer leaves its origin row.
    int pending_close_level_ = -1;
    uint64_t pending_close_since_ = 0;

    void apply_search_change();
    void cancel_tab_search(TabState& t);
    void on_search_batch(int tab_index, uint64_t generation, core::SearchResult result);
    void reset_caret_clock();
    bool any_text_edit_focused() const;
    void clear_typeahead();
    void apply_typeahead(wchar_t ch);
    bool picker_confirm();
    bool picker_single_select() const;
    void enforce_picker_single_selection();
    void picker_apply_defaults();
    void picker_update_field_from_selection();
    void picker_navigate_field();
    void picker_finish_ok(const std::vector<std::wstring>& paths);
    void picker_finish_cancel();
    void picker_finish_error(const std::wstring& message);
    std::wstring picker_resolve_save_path(const std::wstring& typed) const;
    std::wstring settings_status_text() const;
    std::wstring settings_note_text() const;
    int picker_mode_ = 0;  // 0 = normal, 1 = pick folder, 2 = open files, 3 = save file
    std::wstring picker_out_;
    core::PickerRequest picker_request_;
    std::wstring picker_field_text_;
    bool picker_field_focus_ = false;
    bool picker_field_replace_ = false;
    bool picker_field_edited_ = false;
    int picker_filter_index_ = 0;
    bool picker_help_active_ = false;
    bool picker_overwrite_active_ = false;
    std::wstring picker_overwrite_path_;
    std::wstring picker_initial_dir_;
    bool picker_legacy_ = false;
    bool picker_result_written_ = false;
    std::vector<std::wstring> picker_last_paths_;
    uint64_t caret_epoch_ms_ = 0;
    int caret_blink_override_ = -1;
    std::wstring typeahead_buffer_;
    uint64_t typeahead_last_ms_ = 0;
    int typeahead_start_index_ = 0;
    bool path_edit_active_ = false;
    std::wstring path_edit_text_;
    bool path_edit_replace_ = false;
    bool search_focus_ = false;
    bool search_replace_ = false;
    // Query text edited while the search box had focus but not yet applied (Enter/magnifier);
    // leaving the box commits it so the visible list always matches the visible query.
    bool search_pending_ = false;

    bool rename_active_ = false;
    int rename_item_ = -1;
    std::wstring rename_path_;  // identity of the rename target (survives arrangement rebuilds)
    std::wstring rename_original_;
    std::wstring rename_text_;
    bool rename_replace_ = false;
    size_t rename_sel_len_ = 0;  // selected prefix length while rename_replace_ is true
    size_t rename_cursor_ = 0;   // insertion caret offset in rename_text_
    bool rename_target_is_dir_ = false;
    std::wstring pending_new_rename_path_;  // newly created item that enters inline rename once listed

    bool nav_resize_active_ = false;
    int nav_resize_start_x_ = 0;
    int nav_resize_start_w_ = 222;
    // Navigation pane keyboard focus (-1 = content/list owns the keyboard). Set by clicking a
    // nav row/chevron or by cycling regions with F6/Tab; cleared when focus returns to content.
    int nav_focus_ = -1;
    wchar_t nav_typeahead_char_ = 0;  // last jump letter while the nav pane owns the keyboard

    // Populated by open_crumb_drop while a CrumbDrop menu is open/built.
    std::vector<std::wstring> crumb_drop_paths_;
    std::wstring crumb_drop_current_;

    bool marquee_active_ = false;
    bool marquee_right_ = false;  // marquee started by the right button (menu opens on release)
    POINT marquee_start_{};
    POINT marquee_end_{};
    bool marquee_additive_ = false;
    bool marquee_xor_ = false;  // Ctrl marquee: base XOR inside (Shift stays additive).
    int wheel_accum_v_ = 0;     // Sub-120 high-resolution wheel deltas.
    int wheel_accum_h_ = 0;
    std::vector<char> marquee_base_;
    bool item_drag_pending_ = false;  // left press on an item, threshold not reached yet
    bool item_drag_active_ = false;   // threshold crossed: floating hint / sidebar drop armed
    bool item_drag_over_sidebar_ = false;
    POINT item_drag_start_{};
    POINT item_drag_pos_{};
    int item_drag_item_ = -1;
    bool item_drag_deferred_collapse_ = false;
    bool item_drag_deferred_toggle_ = false;  // Ctrl press on a selected item: toggle only if no drag.
    bool item_drag_single_open_ = false;  // single-click mode opens on release unless dragged
    bool item_drag_right_ = false;        // right-button drag (OLE right drag / right-drop menu)
    bool item_drag_over_recycle_ = false; // pointer over the sidebar Recycle Bin row
    std::vector<std::wstring> item_drag_paths_;
    std::vector<char> item_drag_base_selection_;
    int item_drag_base_anchor_ = -1;
    int item_drop_index_ = -1;
    int item_drop_y_ = -1;
    bool nav_drag_pending_ = false;  // press on a Quick access row, threshold not reached yet
    bool nav_drag_active_ = false;   // dragging a Quick access row to reorder
    std::wstring nav_drag_path_;
    POINT nav_drag_start_{};
    int nav_drop_index_ = -1;
    int nav_drop_y_ = -1;
    std::wstring nav_context_path_;
    bool nav_context_is_quick_ = false;
    bool nav_context_is_file_ = false;
    bool nav_context_is_default_ = false;
    // Pending right-drag drop menu target (populated when the menu opens, consumed on choose).
    std::vector<std::wstring> right_drag_drop_paths_;
    std::wstring right_drag_drop_dest_;
    bool right_drag_drop_sidebar_ = false;
    bool right_drag_drop_recycle_ = false;
    int right_drag_drop_index_ = -1;
    POINT context_anchor_{};  // client point where the open context menu was requested
    bool context_classic_override_ = false;  // one-shot "Show more options" classic reopen
    int tab_context_index_ = -1;  // tab targeted by the open TabContext menu

    // Details-view columns: one ordered persisted list { id, width_logical, visible }.
    std::vector<core::ColumnPref> columns_;
    struct FolderSizeState {
        bool ready = false;
        bool failed = false;
        uint64_t bytes = 0;
    };
    std::unordered_map<std::wstring, FolderSizeState> folder_sizes_;
    std::map<std::wstring, std::shared_ptr<core::CancelToken>> folder_size_tokens_;
    uint64_t folder_size_generation_ = 0;
    int detail_h_scroll_ = 0;  // logical px (clamped by layout)
    bool hscroll_drag_active_ = false;
    int hscroll_drag_offset_ = 0;
    bool scroll_drag_active_ = false;
    int scroll_drag_offset_ = 0;  // physical px from pointer to vertical thumb top
    bool column_resize_active_ = false;
    core::ColumnId column_resize_id_ = core::ColumnId::Name;
    int column_resize_start_x_ = 0;
    int column_resize_start_width_ = 0;  // logical px
    bool header_press_active_ = false;
    bool header_drag_active_ = false;
    core::ColumnId header_drag_id_ = core::ColumnId::Name;
    int header_press_x_ = 0;
    int header_drop_index_ = -1;
    core::ColumnId column_menu_target_ = core::ColumnId::Name;
    bool columns_dialog_active_ = false;
    std::vector<char> columns_pending_;
    int columns_dialog_focus_ = -1;
    bool columns_dialog_focus_visible_ = false;
    Hit columns_dialog_pressed_{};
    // Real shell IContextMenu snapshot for the open context menu (fallback built-in items
    // when enumeration fails / DEV / FakePlatform default).
    bool shell_menu_active_ = false;
    std::vector<core::ShellMenuEntry> shell_entries_;
    std::vector<std::wstring> shell_menu_paths_;
    std::wstring shell_menu_folder_;
    std::wstring last_shell_prefetch_key_;
    bool shell_prefetch_dirty_ = true;  // set on relayout; avoids per-hover-paint key rebuilds
    std::wstring last_hover_prefetch_key_;
    bool first_shell_prefetch_ = true;
    bool user_interacted_ = false; // no shell helper pre-warm before real user input
    bool animations_enabled_ = true;
    uint64_t tab_anim_start_ms_ = 0;
    int tab_open_index_ = -1;
    bool tab_close_anim_ = false;
    RECT tab_close_rect_{};
    std::wstring tab_close_title_;

    std::vector<std::wstring> clipboard_paths_;
    bool clipboard_cut_ = false;
    bool has_clipboard_ = false;
    uint32_t clipboard_seq_ = 0;

    std::wstring notice_;
    bool notice_error_ = false;

    struct ThumbCacheSlot {
        core::ThumbResult value;
        std::list<std::wstring>::iterator order_it;
    };
    std::unordered_map<std::wstring, ThumbCacheSlot> thumb_cache_;
    std::list<std::wstring> thumb_order_;
    size_t thumb_cache_bytes_ = 0;
    std::map<std::wstring, uint64_t> thumb_pending_;
    uint64_t thumb_request_seq_ = 0;
    std::map<std::wstring, std::shared_ptr<core::CancelToken>> thumb_tokens_;
    std::set<std::wstring> icon_requested_;  // keys already asked from the icon provider
    std::vector<std::wstring> pending_select_;
    std::wstring pending_reveal_path_;
    std::vector<std::wstring> pending_reveal_paths_;
    struct ClosedTabRecord {
        std::wstring path;
        core::ViewMode view = core::ViewMode::Tiles;
        core::SortField sort = core::SortField::Name;
        core::SortDirection dir = core::SortDirection::Ascending;
        core::GroupField group = core::GroupField::None;
    };
    std::vector<ClosedTabRecord> closed_tabs_;
    mutable uint32_t paste_probe_seq_ = 0;
    mutable bool paste_probe_ok_ = false;

    // Preview pane decode cache: bounded LRU keyed path|mtime|size|max_w x max_h.
    struct PreviewCacheSlot {
        core::PreviewResult value;
        std::list<std::wstring>::iterator order_it;
        size_t bytes = 0;
    };
    std::unordered_map<std::wstring, PreviewCacheSlot> preview_cache_;
    std::list<std::wstring> preview_order_;
    size_t preview_cache_bytes_ = 0;
    std::map<std::wstring, uint64_t> preview_pending_;
    uint64_t preview_request_seq_ = 0;
    std::map<std::wstring, std::shared_ptr<core::CancelToken>> preview_tokens_;
    std::function<uint64_t()> preview_clock_;
    std::wstring preview_settle_key_;
    std::wstring preview_settle_path_;
    uint64_t preview_settle_mtime_ = 0;
    uint64_t preview_settle_size_ = 0;
    int preview_settle_w_ = 0;
    int preview_settle_h_ = 0;
    uint64_t preview_settle_deadline_ = 0;
    uint64_t preview_settle_duration_ms_ = 180;
    int preview_render_count_ = 0;

    bool settings_active_ = false;
    bool settings_focus_visible_ = false;
    // 0 = adaptive update button, 1 = GitHub link, 2 = Cancel (downloading), 3..5 = toggles
    // (restore tabs, Desktop shortcut, Start Menu shortcut).
    int settings_focus_ = 0;
    int settings_pressed_toggle_ = -1;
    bool restore_tabs_on_startup_ = true;
    int nav_font_size_ = 13;
    int main_font_size_ = 13;
    int menu_font_size_ = 14;
    int chrome_font_size_ = 13;
    // This PC disk usage drawer state.
    bool usage_open_ = false;
    int usage_height_ = 210;
    int usage_drive_index_ = 0;
    std::vector<std::wstring> usage_drives_;
    uint64_t usage_gen_ = 0;
    bool usage_scanning_ = false;
    bool usage_has_result_ = false;
    bool usage_legend_open_ = true;
    int usage_legend_mode_ = 0; // 0 = Types, 1 = Extensions, 2 = Largest files
    uint64_t usage_entries_ = 0;
    uint64_t usage_bytes_ = 0;
    std::shared_ptr<core::DiskUsageTree> usage_tree_;
    std::map<std::wstring, std::shared_ptr<core::DiskUsageTree>> usage_cache_;
    std::wstring usage_current_root_;
    std::vector<core::TreemapCell> usage_cells_;
    std::vector<RECT> usage_cell_rects_;
    bool usage_visible_ = false;
    bool usage_drag_active_ = false;
    int usage_drag_start_y_ = 0;
    int usage_drag_start_h_ = 0;
    bool desktop_shortcut_ = false;
    bool start_menu_shortcut_ = false;
    UpdateUiState update_state_ = UpdateUiState::Idle;
    std::wstring update_status_;
    std::wstring update_latest_version_;
    int update_progress_ = 0;
    int update_error_stage_ = 0;  // 0 = check, 1 = download, 2 = install (Retry target)
    bool update_available_ = false;

    uint64_t lightlink_tick_ = 0;
    uint64_t lightlink_last_publish_tick_ = 0;
    bool lightlink_ever_published_ = false;
    std::string lightlink_last_state_;

    std::function<void()> on_invalidate_;
    std::function<void(const RECT&)> on_invalidate_rect_;
    std::function<void()> on_invalidate_async_;
    std::function<void(bool)> on_taskbar_visibility_;
    std::function<void()> on_close_;
    std::function<POINT(POINT)> client_to_screen_;
    std::function<void()> on_show_window_;
    std::function<bool()> window_visible_;
    std::function<void(int)> on_window_cmd_;
    std::function<uint64_t()> animation_clock_;
    bool close_requested_ = false;
};

}  // namespace ui
