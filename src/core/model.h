#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Pure LightExplorer domain model and helpers: no Win32 UI, no global state.
namespace core {

constexpr wchar_t kThisPcPath[] = L"::thispc";
constexpr wchar_t kRecycleBinPath[] = L"::recycle";
// True for every Recycle Bin shell alias: ::recycle, ::recyclebin, shell:RecycleBinFolder,
// and the Recycle Bin CLSID ({645FF040-5081-101B-9F08-00AA002F954E}) in ::/shell::: forms.
bool is_recycle_bin_path(const std::wstring& path);
// Canonical internal navigation path (Recycle Bin aliases collapse to kRecycleBinPath).
std::wstring canonical_nav_path(const std::wstring& path);

// Shared UI motion contract (menus, tab open/close, window open): 150 ms gentle ease-out.
constexpr int kUiAnimMs = 150;
inline double ui_ease_out(double t)
{
    if (t <= 0.0)
        return 0.0;
    if (t >= 1.0)
        return 1.0;
    const double inv = 1.0 - t;
    return 1.0 - inv * inv;
}

enum class ViewMode {
    ExtraLarge = 0,
    Large,
    Medium,
    Small,
    List,
    Details,
    Tiles,
    Content,
    Count,
};

enum class SortField {
    Name = 0,
    DateModified,
    Type,
    Size,
    DateCreated,
    FolderSize,
    DateDeleted,
    OriginalLocation,
    Count,
};

enum class SortDirection {
    Ascending = 0,
    Descending,
};

enum class GroupField {
    None = 0,
    Name,
    DateModified,
    Type,
    Size,
    DateCreated,
    Count,
};

enum class KnownFolder {
    Desktop = 0,
    Downloads,
    Documents,
    Pictures,
    Music,
    Videos,
    Count,
};

// Details-view columns. Name..Title are listed in the header context menu; the remaining
// columns are offered in the More columns dialog.
enum class ColumnId {
    Name = 0,
    DateModified,
    Type,
    Size,
    DateCreated,
    Authors,
    Categories,
    Tags,
    Title,
    FolderPath,
    FileExtension,
    Attributes,
    FolderSize,
    OriginalLocation,
    DateDeleted,
    Count,
};

// One ordered persisted Details-view column entry; all column operations use the id.
struct ColumnPref {
    int id = static_cast<int>(ColumnId::Name);
    int width = 0;  // logical 96-DPI px, always explicit
    bool visible = true;
};

std::vector<ColumnPref> default_column_prefs();
int column_default_width(ColumnId id);
int column_min_width(ColumnId id);
// Canonical grouped order: Name, Date modified, Type, Size, Folder size, Date created,
// Authors, Categories, Tags, Title, Folder path, File extension, Attributes.
std::vector<ColumnId> canonical_column_order();
// Columns offered by the "More columns" dialog, in canonical grouped order.
std::vector<ColumnId> extra_column_order();
// Migrates the legacy default (Folder size stuck at the end) to just after Size.
void migrate_column_order(std::vector<ColumnPref>& columns);

struct FileEntry {
    std::wstring name;       // on-disk name
    std::wstring path;       // absolute path
    std::wstring type_name;  // friendly type label, e.g. "Text Document"
    bool is_dir = false;
    bool is_drive = false;
    uint64_t drive_free = 0;  // drives only: free bytes (size holds total capacity)
    bool is_hidden = false;
    bool is_image = false;
    bool is_text = false;
    int image_w = 0;  // original image dimensions when known (0 = unknown)
    int image_h = 0;
    uint64_t size = 0;
    uint64_t mtime = 0;  // FILETIME as uint64
    uint64_t ctime = 0;  // FILETIME as uint64
    uint32_t attrs = 0;
    // Recycle Bin shell items (path is the shell parsing name; original_location is the
    // deleted-from folder, deleted_time the FILETIME when the item was recycled).
    std::wstring original_location;
    uint64_t deleted_time = 0;
};

struct DriveInfo {
    wchar_t letter = 0;  // 'C'
    std::wstring root;   // "C:\\"
    std::wstring label;  // volume label, may be empty
    std::wstring fs;     // file system name
    std::wstring type_name;
    std::wstring display_name;  // "Windows (C:)"
    uint64_t total = 0;
    uint64_t free = 0;
    uint32_t drive_type = 0;
};

struct AppIdentity {
    bool dev = false;
    const wchar_t* app_name = L"LightExplorer";
    const wchar_t* window_title = L"LightExplorer";
    const wchar_t* window_class = L"LightExplorerWindow";
    const wchar_t* aumid = L"Light.LightExplorer";
    const wchar_t* mutex_name = L"Local\\LightExplorer";
    const wchar_t* data_leaf = L"LightExplorer";
};

struct TabSession {
    std::wstring path;
};

struct Settings {
    int window_x = -1;
    int window_y = -1;
    int window_w = 1220;
    int window_h = 780;
    bool maximized = false;
    int view_mode = static_cast<int>(ViewMode::Tiles);
    int sort_field = static_cast<int>(SortField::Name);
    int sort_dir = static_cast<int>(SortDirection::Ascending);
    int group_field = static_cast<int>(GroupField::None);
    bool show_hidden = false;
    bool show_extensions = false;
    bool hide_os_files = true;      // hide FILE_ATTRIBUTE_SYSTEM entries when hidden files are shown
    bool always_show_icons = false; // "Always show icons, never thumbnails"
    bool single_click = false;      // single-click to open items (point to select) vs double-click
    bool open_new_window = false;   // "Open each folder in its own window"
    bool full_path_title = false;   // "Display the full path in the title bar"
    bool show_nav_pane = true;
    bool compact_view = false;
    bool item_check_boxes = false;
    bool context_menu_modern = true;  // Windows 11 modern context menu vs classic shell menu
    bool show_in_explorer_entry = true;  // context menus offer the opposite Explorer entry
    bool details_pane = false;
    bool preview_pane = false;
    bool show_in_taskbar = true;
    bool restore_tabs_on_startup = true;  // restore persisted tabs/active tab on fresh launch
    int nav_pane_width = 197;  // resizable navigation pane (160..420 logical px)
    int nav_font_size = 13;    // sidebar text size in logical px (12..14, layout rows unchanged)
    int main_font_size = 13;   // main content text size (12..15)
    int menu_font_size = 14;   // right-click/flyout menus base text size (13..15)
    int chrome_font_size = 13; // tab/address/search/command bar base text size (12..15)
    bool thispc_usage_open = false;  // This PC bottom disk-usage drawer expanded (off = no worker)
    int thispc_usage_height = 210;   // drawer height in logical px (140..520)
    int pane_width = 275;       // details pane width (220..640 logical px)
    int preview_pane_width = 320;  // resizable preview pane width (220..640 logical px)
    int theme_mode = 0;  // 0 system, 1 light, 2 dark
    std::vector<std::wstring> tabs;
    int active_tab = 0;
    // Quick access: one ordered list mixing default known folders (by path) and pinned
    // files/folders; hidden defaults are remembered as removed so they stay unpinned.
    std::vector<std::wstring> pinned;
    std::vector<int> quick_removed_defaults;  // KnownFolder indexes hidden by the user
    bool quick_model = false;                 // settings contain the newer quick_removed key
    // Details-view columns: one ordered list { id, width_logical, visible }. Name is always
    // present/visible; widths are explicit logical px (never auto-filled by layout).
    std::vector<ColumnPref> columns = default_column_prefs();
};

// ---- identity / DEV ----
AppIdentity app_identity(bool dev);
bool exe_name_is_dev(const std::wstring& exe_path);
// Strong DEV isolation check: absolute canonical-style path under local_app_data whose leaf
// is exactly "LightExplorer-DEV", with no dot segments.
bool dev_data_dir_is_isolated(const std::wstring& data_dir,
                              const std::wstring& local_app_data = L"");

// ---- string / path helpers ----
std::wstring to_lower(std::wstring value);
bool iequals(const std::wstring& a, const std::wstring& b);
std::wstring trim(const std::wstring& value);
std::wstring join_path(const std::wstring& dir, const std::wstring& name);
std::wstring parent_path(const std::wstring& path);
// Resolves the OneDrive sync folder structurally: non-empty absolute candidates in order
// (env OneDrive, OneDriveConsumer, OneDriveCommercial, registry Accounts\*\UserFolder, then
// home\OneDrive), returning the first one that exists as a directory; empty when none exists.
std::wstring resolve_onedrive_folder(const std::wstring& env_onedrive,
                                     const std::wstring& env_consumer,
                                     const std::wstring& env_commercial,
                                     const std::vector<std::wstring>& registry_user_folders,
                                     const std::wstring& home_dir,
                                     const std::function<bool(const std::wstring&)>& dir_exists);
std::wstring file_name(const std::wstring& path);
std::wstring normalize_path_lexical(const std::wstring& path);
bool is_drive_root(const std::wstring& path);
bool is_this_pc(const std::wstring& path);
bool path_is_within(const std::wstring& child, const std::wstring& parent);
std::vector<std::wstring> path_components(const std::wstring& path);
std::wstring strip_extension(const std::wstring& name);
std::wstring extension_lower(const std::wstring& name);
// Icon/thumbnail cache identity: path (case-insensitive) + file mtime + pixel size; extension
// fallback icons key by extension + size. Path-based entries have shell-resolved icons.
bool icon_path_based(const FileEntry& entry);
std::wstring path_icon_cache_key(const std::wstring& path, uint64_t mtime, int px);
std::wstring ext_icon_cache_key(const std::wstring& name, int px);
std::wstring thumb_cache_key(const std::wstring& path, uint64_t mtime, int px);
// Preview cache identity is source-only (path + mtime + size): raster/PSD/EPS/composite/Office
// and archive listings are decoded/parsed once at master resolution and scaled/laid out on
// paint; vector PDF/AI refresh is debounced by the app rather than keyed by pane pixels.
std::wstring preview_cache_key(const std::wstring& path, uint64_t mtime, uint64_t size);
std::wstring display_name(const std::wstring& name, bool is_dir, bool show_extensions);
bool is_image_file(const std::wstring& name);
bool is_video_file(const std::wstring& name);
bool is_audio_file(const std::wstring& name);
bool is_archive_file(const std::wstring& name);
bool is_text_file(const std::wstring& name);
std::wstring type_name_for(const std::wstring& name, bool is_dir);
std::wstring format_drive_name(const std::wstring& label, const std::wstring& type_name, wchar_t letter);

// ---- formatting ----
std::wstring format_size(uint64_t bytes);
std::wstring format_capacity_line(uint64_t free_bytes, uint64_t total_bytes);
std::wstring format_filetime(uint64_t filetime, bool with_time = true);
std::wstring format_count_label(size_t items, size_t selected, uint64_t selected_bytes,
                                bool include_selection = true);
// Selection summary only ("1 item selected 645 KB"), as drawn after the 23 px gap in the
// reference status bar.
std::wstring format_selection_summary(size_t selected, uint64_t selected_bytes);
std::wstring format_drive_type(uint32_t drive_type);

// ---- filtering / sorting / grouping ----
bool matches_filter(const FileEntry& entry, const std::wstring& query, bool show_extensions);
bool natural_less(const std::wstring& a, const std::wstring& b);
void sort_entries(std::vector<FileEntry>& entries, SortField field, SortDirection dir,
                  bool show_extensions);

struct OrderedItem {
    int index = 0;
    int group = -1;
};

struct Arrangement {
    std::vector<std::wstring> groups;
    std::vector<OrderedItem> items;
};

// Optional folder-size resolver (path -> known byte total) used only when sorting by
// SortField::FolderSize: known sizes sort first, unknown/pending entries sort last by name.
Arrangement arrange_entries(const std::vector<FileEntry>& entries, SortField sort,
                            SortDirection dir, GroupField group, bool show_extensions,
                            uint64_t now_filetime = 0,
                            const std::function<bool(const FileEntry&, uint64_t&)>& folder_size = {});
std::wstring group_label_for(const FileEntry& entry, GroupField group, uint64_t now_filetime,
                             bool show_extensions);

// ---- selection ----
void apply_click_selection(std::vector<char>& selected, int count, int index, bool ctrl,
                           bool shift, int& anchor);
void select_all_items(std::vector<char>& selected, int count);
size_t selected_count(const std::vector<char>& selected);
int first_selected(const std::vector<char>& selected);
uint64_t selected_bytes(const std::vector<FileEntry>& entries,
                        const std::vector<OrderedItem>& ordered, const std::vector<char>& selected);

// ---- new item names ----
std::wstring unique_child_name(const std::vector<std::wstring>& existing, const std::wstring& base,
                               const std::wstring& extension);
// Explorer collision name for a copy/move: returns source_name when it is free, otherwise
// "base - Copy.ext", "base - Copy (2).ext", ... (folders and hidden dotfiles without a separate
// extension keep the whole name as base; case-insensitive; trims base to fit 255 units).
std::wstring unique_copy_name(const std::vector<std::wstring>& existing,
                              const std::wstring& source_name, bool is_dir);
std::wstring default_new_folder_name(const std::vector<std::wstring>& existing);
std::wstring default_new_text_name(const std::vector<std::wstring>& existing);
std::wstring default_new_bitmap_name(const std::vector<std::wstring>& existing);
std::wstring default_new_shortcut_name(const std::vector<std::wstring>& existing,
                                       const std::wstring& target_path);

// ---- menus / labels ----
const wchar_t* view_mode_label(ViewMode mode);
const wchar_t* sort_field_label(SortField field);
const wchar_t* group_field_label(GroupField field);
const wchar_t* column_label(ColumnId id);
bool column_is_sortable(ColumnId id);
SortField column_sort_field(ColumnId id);
std::wstring tab_title_for(const std::wstring& path, const std::vector<DriveInfo>& drives);

// ---- Folder Options dialog (Windows Folder Options style, pure state) ----
// Real behaviors only: every field maps to a persisted Settings value and a live UI effect.
struct FolderOptions {
    bool open_new_window = false;
    bool single_click = false;
    bool show_hidden = false;
    bool hide_extensions = true;  // inverse of Settings::show_extensions
    bool hide_os_files = true;
    bool always_show_icons = false;
    bool compact_view = false;
    bool item_check_boxes = false;
    bool full_path_title = false;
};
FolderOptions default_folder_options();
FolderOptions folder_options_from_settings(const Settings& settings);
void apply_folder_options(Settings& settings, const FolderOptions& options);
bool folder_options_equal(const FolderOptions& a, const FolderOptions& b);

// ---- Quick access / pinned folders ----
// Merges Explorer's pinned folder paths into LightExplorer's existing pinned list without
// duplicates (case-insensitive), keeping the user's existing pins first and skipping empty /
// This PC entries, capped to the sidebar's 24-entry limit.
std::vector<std::wstring> merge_pinned_folders(const std::vector<std::wstring>& existing,
                                               const std::vector<std::wstring>& incoming,
                                               size_t limit = 24);
// True when `path` is `root` itself or a descendant (case-insensitive, separator boundary aware).
bool path_under_folder(const std::wstring& path, const std::wstring& root);
// Keeps a Quick access pinned-folder candidate: existing directories, or cloud/OneDrive paths
// (under any cloud root or carrying offline/recall/sparse attributes) even when not hydrated.
// Missing non-cloud paths and plain files are rejected. `invalid_attrs` = 0xFFFFFFFF.
bool keep_pinned_folder_path(const std::wstring& path, uint32_t file_attributes,
                             const std::vector<std::wstring>& cloud_roots);

// ---- launch / activation decision ----
// Windows middle-clicking a taskbar button launches the app's pinned/Start Menu shortcut in a
// new process (the shell does not deliver a click message to the window); a normal click
// activates the existing taskbar button instead. The installer therefore stamps the shortcuts
// with --new-window, while a bare second launch (e.g. Explorer double-click / Start menu on a
// legacy shortcut) keeps the taskbar-click toggle/restore behavior. --navigate is forwarded
// separately before this decision (background navigation to the existing window).
struct LaunchDecision {
    bool create_window = false;
    bool forward_path = false;   // forward the start path to the existing window
    bool toggle_existing = false;  // restore/foreground or minimize (bare taskbar-like click)
};
LaunchDecision decide_launch(bool existing_instance, bool new_window, bool has_start_path, bool picker);
// Secondary windows (--new-window while another instance is alive) still persist shared
// preferences (Folder Options, columns, pinned) but must not clobber the primary window's
// session (placement, tabs, active tab) in the shared settings.ini.
void merge_secondary_settings(Settings& incoming, const Settings& disk);
// Shared (cross-window) preferences vs per-window session fields. Shared preferences are
// merged read-modify-write against disk on every save using the caller's last-loaded baseline
// so one window never clobbers another window's changes; session fields stay with the primary
// window (secondary windows preserve the primary's placement/tabs from disk).
void merge_shared_settings(Settings& incoming, const Settings& disk);
Settings merge_settings_on_save(const Settings& incoming, const Settings& disk,
                                const Settings& baseline, bool secondary, bool have_baseline);
// Unique atomic-write temp sibling (path + ".tmp.<pid>.<tid>.<seq>") so concurrent windows
// never race on a shared fixed temp file.
std::wstring unique_temp_file_path(const std::wstring& path, unsigned long pid, unsigned long tid,
                                   uint64_t seq);
// Command-line quoting for spawning a new window (`--new-window --path <folder>`), including
// trailing-backslash drive roots (`C:\`) that would otherwise escape the closing quote.
std::wstring quote_command_line_arg(const std::wstring& arg);
std::wstring new_window_command_args(const std::wstring& path);
// Sidebar rows are single-click navigation: keyboard activation & typeahead live alongside.
bool is_nav_row_activation_key(int vk);
// Single-click point-to-select requires a settled view (no async batch/search rebuilding it).
bool hover_select_allowed(bool single_click, bool loading, bool entries_dirty, bool search_loading,
                          bool marquee, bool button_down, bool overlay_or_edit, bool armed_fresh_move);

// ---- settings ----
void settings_clamp(Settings& settings);
std::wstring settings_serialize(const Settings& settings);
Settings settings_parse(const std::wstring& text);

}  // namespace core
