#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Pure LightExplorer domain model and helpers: no Win32 UI, no global state.
namespace core {

constexpr wchar_t kThisPcPath[] = L"::thispc";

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

struct FileEntry {
    std::wstring name;       // on-disk name
    std::wstring path;       // absolute path
    std::wstring type_name;  // friendly type label, e.g. "Text Document"
    bool is_dir = false;
    bool is_drive = false;
    bool is_hidden = false;
    bool is_image = false;
    bool is_text = false;
    uint64_t size = 0;
    uint64_t mtime = 0;  // FILETIME as uint64
    uint64_t ctime = 0;  // FILETIME as uint64
    uint32_t attrs = 0;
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
    bool show_nav_pane = true;
    bool compact_view = false;
    bool item_check_boxes = false;
    bool details_pane = false;
    bool preview_pane = false;
    bool show_in_taskbar = true;
    int nav_pane_width = 197;  // resizable navigation pane (160..420 logical px)
    int pane_width = 275;       // details pane width (220..640 logical px)
    int preview_pane_width = 320;  // resizable preview pane width (220..640 logical px)
    int theme_mode = 0;  // 0 system, 1 light, 2 dark
    std::vector<std::wstring> tabs;
    int active_tab = 0;
    std::vector<std::wstring> pinned;  // quick access folder paths (known folder keys or paths)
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

Arrangement arrange_entries(const std::vector<FileEntry>& entries, SortField sort,
                            SortDirection dir, GroupField group, bool show_extensions,
                            uint64_t now_filetime = 0);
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

// ---- settings ----
void settings_clamp(Settings& settings);
std::wstring settings_serialize(const Settings& settings);
Settings settings_parse(const std::wstring& text);

}  // namespace core
