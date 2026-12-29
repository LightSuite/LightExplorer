#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "core/caret_blink.h"
#include "core/hook_recovery.h"
#include "core/model.h"
#include "core/picker_protocol.h"
#include "core/ui_scale.h"
#include "core/update.h"
#include "fake_platform.h"

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool condition, const char* name)
{
    ++g_checks;
    if (!condition) {
        ++g_fails;
        std::printf("FAIL %s\n", name);
    }
}

const core::FileEntry* find_name(const std::vector<core::FileEntry>& list, const wchar_t* name)
{
    for (const auto& e : list)
        if (e.name == name)
            return &e;
    return nullptr;
}

core::FileEntry make_entry(const wchar_t* name, bool dir, uint64_t size, uint64_t mtime)
{
    core::FileEntry e;
    e.name = name;
    e.path = std::wstring(L"C:\\data\\") + name;
    e.is_dir = dir;
    e.size = size;
    e.mtime = mtime;
    e.ctime = mtime;
    e.type_name = core::type_name_for(name, dir);
    return e;
}

bool has_op(const tests::FakePlatform& fake, const std::wstring& prefix)
{
    for (const auto& op : fake.ops_log)
        if (op.rfind(prefix, 0) == 0)
            return true;
    return false;
}

void test_identity_and_dev()
{
    const core::AppIdentity prod = core::app_identity(false);
    const core::AppIdentity dev = core::app_identity(true);
    check(std::wstring(prod.data_leaf) == L"LightExplorer", "identity.prod_leaf");
    check(std::wstring(dev.data_leaf) == L"LightExplorer-DEV", "identity.dev_leaf");
    check(std::wstring(dev.window_class) == L"LightExplorerDevWindow", "identity.dev_class");
    check(std::wstring(dev.aumid) == L"Light.LightExplorer.DEV", "identity.dev_aumid");
    check(std::wstring(prod.mutex_name) != std::wstring(dev.mutex_name), "identity.mutex_isolated");
    check(core::exe_name_is_dev(L"C:\\Apps\\LightExplorer-DEV.exe"), "dev.exe_name");
    check(!core::exe_name_is_dev(L"C:\\Apps\\LightExplorer.exe"), "dev.prod_name");
    check(!core::exe_name_is_dev(L"C:\\Apps\\dev.exe"), "dev.short_name");

    const std::wstring base = L"C:\\Users\\Alex\\AppData\\Local";
    check(core::dev_data_dir_is_isolated(base + L"\\LightExplorer-DEV", base), "dev.isolated_valid");
    check(core::dev_data_dir_is_isolated(base + L"\\LightExplorer-DEV\\", base), "dev.isolated_trailing");
    check(!core::dev_data_dir_is_isolated(base + L"\\LightExplorer", base), "dev.isolated_prod_leaf");
    check(!core::dev_data_dir_is_isolated(base + L"\\..\\Local\\LightExplorer-DEV", base), "dev.isolated_dotdot");
    check(!core::dev_data_dir_is_isolated(L"LightExplorer-DEV", base), "dev.isolated_relative");
    check(!core::dev_data_dir_is_isolated(L"D:\\Local\\LightExplorer-DEV", base), "dev.isolated_wrong_base");
}

void test_paths_and_types()
{
    check(core::join_path(L"C:\\Users", L"Alex") == L"C:\\Users\\Alex", "path.join");
    check(core::join_path(L"C:\\", L"x") == L"C:\\x", "path.join_root");
    check(core::normalize_path_lexical(L"C:/Users//Alex/") == L"C:\\Users\\Alex", "path.normalize");
    check(core::parent_path(L"C:\\Users\\Alex\\Pictures") == L"C:\\Users\\Alex", "path.parent");
    check(core::parent_path(L"C:\\Users") == L"C:\\", "path.parent_root");
    check(core::parent_path(L"C:\\") == L"::thispc", "path.parent_drive");
    check(core::parent_path(L"::thispc").empty(), "path.parent_thispc");
    check(core::is_drive_root(L"C:\\"), "path.drive_root");
    check(!core::is_drive_root(L"C:\\Users"), "path.not_drive_root");
    check(core::file_name(L"C:\\Users\\Alex\\Pictures") == L"Pictures", "path.file_name");
    check(core::strip_extension(L"DumpStack.log") == L"DumpStack", "path.strip_ext");
    check(core::strip_extension(L".GamingRoot") == L".GamingRoot", "path.strip_dotfile");
    check(core::display_name(L".GamingRoot", false, false) == L".GamingRoot", "path.display_dotfile");
    check(core::display_name(L"DumpStack.log", false, false) == L"DumpStack", "path.display_hidden_ext");
    check(core::display_name(L"DumpStack.log", false, true) == L"DumpStack.log", "path.display_show_ext");
    check(core::display_name(L"Pictures", true, false) == L"Pictures", "path.display_dir");
    check(core::type_name_for(L"note.txt", false) == L"Text Document", "type.txt");
    check(core::type_name_for(L"folder", true) == L"File folder", "type.dir");
    check(core::type_name_for(L"photo.JPG", false) == L"JPG File", "type.jpg");
    check(core::is_image_file(L"Beach.JPG") && core::is_image_file(L"a.png"), "type.image_ext");
    check(core::is_audio_file(L"Track.MP3") && core::is_audio_file(L"a.flac") && !core::is_audio_file(L"a.txt"),
          "type.audio_ext");
    check(core::is_archive_file(L"Archive.zip") && core::is_archive_file(L"a.7z") &&
              core::is_archive_file(L"b.TAR.GZ") && !core::is_archive_file(L"note.txt") &&
              !core::is_archive_file(L"folder"),
          "type.archive_ext");
    check(!core::is_image_file(L"a.txt") && core::is_text_file(L"a.md"), "type.text_ext");
    check(core::format_drive_name(L"Windows", L"Local Disk", L'C') == L"Windows (C:)", "type.drive_name");
    check(core::format_drive_name(L"", L"USB Drive", L'E') == L"USB Drive (E:)", "type.drive_fallback");
    const auto parts = core::path_components(L"C:\\Users\\Alex\\Pictures");
    check(parts.size() == 3 && parts[0] == L"Users" && parts[2] == L"Pictures", "path.components");
}

void test_formatting()
{
    check(core::format_size(0) == L"0 KB", "fmt.size_zero");
    check(core::format_size(1024) == L"1 KB", "fmt.size_kb");
    check(core::format_size(645ull * 1024) == L"645 KB", "fmt.size_645kb");
    check(core::format_size(10ull * 1024 * 1024) == L"10.0 MB", "fmt.size_mb");
    check(core::format_size(1024ull * 1024 * 1024) == L"1.0 GB", "fmt.size_gb_small");
    check(core::format_size(163ull * 1024 * 1024 * 1024) == L"163 GB", "fmt.size_gb_large");
    const uint64_t gb = 1024ull * 1024 * 1024;
    check(core::format_capacity_line(163 * gb, 952 * gb) == L"163 GB free of 952 GB", "fmt.capacity");
    check(core::format_count_label(16, 0, 0) == L"16 items", "fmt.count_items");
    check(core::format_count_label(1, 0, 0) == L"1 item", "fmt.count_one");
    check(core::format_count_label(6, 1, 645ull * 1024) == L"6 items | 1 item selected 645 KB",
          "fmt.count_selected");
    check(core::format_count_label(2, 1, 0) == L"2 items | 1 item selected", "fmt.count_folder_sel");
    check(core::format_selection_summary(1, 645ull * 1024) == L"1 item selected 645 KB", "fmt.sel_summary_kb");
    check(core::format_selection_summary(12, 0) == L"12 items selected", "fmt.sel_summary_multi");
    check(core::format_selection_summary(0, 0).empty(), "fmt.sel_summary_none");
    check(core::format_drive_type(3) == L"Local Disk", "fmt.drive_fixed");
    check(core::format_drive_type(2) == L"USB Drive", "fmt.drive_removable");
    check(core::format_filetime(0).empty(), "fmt.filetime_zero");
}

void test_sort_filter_group()
{
    std::vector<std::wstring> names = { L"file10", L"file2", L"File1", L"file02" };
    std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) {
        if (core::natural_less(a, b)) return true;
        if (core::natural_less(b, a)) return false;
        return a < b;
    });
    check(names[0] == L"File1" && names[3] == L"file10", "sort.natural_edges");
    auto pos = [&](const wchar_t* n) {
        return std::find(names.begin(), names.end(), n) - names.begin();
    };
    check(pos(L"file02") < pos(L"file2") && pos(L"file2") < pos(L"file10"), "sort.natural_numeric");

    std::vector<core::FileEntry> list = {
        make_entry(L"c.txt", false, 10, 100),
        make_entry(L"b", true, 0, 300),
        make_entry(L"B.txt", false, 30, 400),
        make_entry(L"a", true, 0, 200),
        make_entry(L"a.txt", false, 50, 500),
    };
    auto by_name = list;
    core::sort_entries(by_name, core::SortField::Name, core::SortDirection::Ascending, false);
    check(by_name[0].name == L"a" && by_name[1].name == L"b", "sort.folders_first");
    check(by_name[2].name == L"a.txt" && by_name[3].name == L"B.txt" && by_name[4].name == L"c.txt",
          "sort.name_natural");
    auto by_size_desc = list;
    core::sort_entries(by_size_desc, core::SortField::Size, core::SortDirection::Descending, false);
    check(by_size_desc[0].is_dir && by_size_desc[1].is_dir, "sort.size_folders_first");
    check(by_size_desc[2].name == L"a.txt" && by_size_desc[4].name == L"c.txt", "sort.size_desc");
    auto by_date = list;
    core::sort_entries(by_date, core::SortField::DateModified, core::SortDirection::Descending, false);
    check(by_date[2].name == L"a.txt" && by_date[4].name == L"c.txt", "sort.date_desc");

    std::vector<core::FileEntry> mixed = {
        make_entry(L"apple", false, 5, 1), make_entry(L"Banana", false, 5, 1),
        make_entry(L"cherry", false, 5, 1), make_entry(L"123", false, 5, 1),
    };
    const core::Arrangement grouped = core::arrange_entries(mixed, core::SortField::Name,
                                                             core::SortDirection::Ascending,
                                                             core::GroupField::Name, false);
    check(grouped.groups.size() == 4 && grouped.groups[0] == L"#" && grouped.groups[1] == L"A" &&
              grouped.groups[3] == L"C", "group.name_buckets");
    check(grouped.items.size() == 4 && grouped.items[0].group == 0 && grouped.items[3].group == 3,
          "group.items_tagged");

    std::vector<core::FileEntry> types = {
        make_entry(L"a.txt", false, 5, 1), make_entry(L"folder", true, 0, 1),
        make_entry(L"b.png", false, 5, 1), make_entry(L"c.txt", false, 5, 1),
    };
    const core::Arrangement by_type = core::arrange_entries(types, core::SortField::Name,
                                                             core::SortDirection::Ascending,
                                                             core::GroupField::Type, false);
    check(by_type.groups.size() == 3, "group.type_buckets");
    check(by_type.groups[0] == L"File folder", "group.type_folder_first");
    // Entries of a bucket stay contiguous and keep their name order.
    check(by_type.items[0].group == 0 && by_type.items[1].group == 1 && by_type.items[2].group == 2 &&
              by_type.items[3].group == 2, "group.type_contiguous");
    check(types[by_type.items[1].index].name == L"b.png" && types[by_type.items[2].index].name == L"a.txt",
          "group.type_sorted_inside");

    const uint64_t kb = 1024;
    const uint64_t mb = 1024 * 1024;
    check(core::group_label_for(make_entry(L"x", false, 5 * kb, 1), core::GroupField::Size, 1, false) ==
              L"Tiny (0 - 10 KB)", "group.size_tiny");
    check(core::group_label_for(make_entry(L"x", false, 50 * kb, 1), core::GroupField::Size, 1, false) ==
              L"Small (10 - 100 KB)", "group.size_small");
    check(core::group_label_for(make_entry(L"x", false, 500 * kb, 1), core::GroupField::Size, 1, false) ==
              L"Medium (100 KB - 1 MB)", "group.size_medium");
    check(core::group_label_for(make_entry(L"x", false, 5 * mb, 1), core::GroupField::Size, 1, false) ==
              L"Large (1 - 16 MB)", "group.size_large");
    check(core::group_label_for(make_entry(L"x", false, 50 * mb, 1), core::GroupField::Size, 1, false) ==
              L"Huge (16 - 128 MB)", "group.size_huge");
    check(core::group_label_for(make_entry(L"x", false, 200 * mb, 1), core::GroupField::Size, 1, false) ==
              L"Gigantic (> 128 MB)", "group.size_gigantic");
    check(core::group_label_for(make_entry(L"x", true, 0, 1), core::GroupField::Size, 1, false) ==
              L"Unspecified", "group.size_dir");

    const uint64_t day = 864000000000ull;
    const uint64_t now = 1000 * day;
    check(core::group_label_for(make_entry(L"x", false, 1, now - 30 * 36000000000ull), core::GroupField::DateModified,
                                now, false) == L"Yesterday", "group.date_yesterday");
    check(core::group_label_for(make_entry(L"x", false, 1, now - 10 * day), core::GroupField::DateModified,
                                now, false) == L"Earlier this month", "group.date_month");
    check(core::group_label_for(make_entry(L"x", false, 1, now - 400 * day), core::GroupField::DateModified,
                                now, false) == L"A long time ago", "group.date_long_ago");

    struct Case { const wchar_t* name; const wchar_t* query; bool hidden_ext; bool want; };
    const Case cases[] = {
        { L"Beach.jpg", L"bea", false, true }, { L"Beach.jpg", L"jpg", false, true },
        { L"Beach.jpg", L"beach.j", false, true }, { L"Beach.jpg", L"beach.j", true, true },
        { L"Budget.xlsx", L"budget", false, true }, { L"Budget.xlsx", L"zzz", false, false },
        { L"Budget.xlsx", L"", false, true },
    };
    for (const auto& c : cases)
        check(core::matches_filter(make_entry(c.name, false, 1, 1), c.query, c.hidden_ext) == c.want,
              "filter.match");
    (void)now;
}

void test_names_selection_settings()
{
    check(core::default_new_folder_name({}) == L"New folder", "name.folder_default");
    check(core::default_new_folder_name({ L"New folder" }) == L"New folder (2)", "name.folder_2");
    check(core::default_new_folder_name({ L"New folder", L"new folder (2)" }) == L"New folder (3)",
          "name.folder_3_case");
    check(core::default_new_text_name({}) == L"New Text Document.txt", "name.text_default");
    check(core::default_new_text_name({ L"New Text Document.txt" }) == L"New Text Document (2).txt",
          "name.text_2");
    check(core::default_new_bitmap_name({}) == L"New Bitmap Image.bmp", "name.bmp_default");
    check(core::default_new_shortcut_name({}, L"C:\\Users\\Alex\\Pictures\\Beach.jpg") ==
              L"Beach - Shortcut.lnk", "name.shortcut");
    check(core::unique_child_name({ L"Photo.jpg" }, L"Photo", L".jpg") == L"Photo (2).jpg", "name.unique");
    check(core::unique_copy_name({ L"Other.txt" }, L"Report.txt", false) == L"Report.txt", "name.copy_free");
    check(core::unique_copy_name({ L"image.png" }, L"image.png", false) == L"image - Copy.png",
          "name.copy_file");
    check(core::unique_copy_name({ L"image.png", L"image - Copy.png" }, L"image.png", false) ==
              L"image - Copy (2).png",
          "name.copy_file2");
    check(core::unique_copy_name({ L"image.PNG" }, L"image.png", false) == L"image - Copy.png",
          "name.copy_case_insensitive");
    check(core::unique_copy_name({ L".gitignore" }, L".gitignore", false) == L".gitignore - Copy",
          "name.copy_dotfile");
    check(core::unique_copy_name({ L"README" }, L"README", false) == L"README - Copy", "name.copy_no_ext");
    check(core::unique_copy_name({ L"Folder" }, L"Folder", true) == L"Folder - Copy", "name.copy_folder");
    check(core::unique_copy_name({ L"Folder", L"Folder - Copy" }, L"Folder", true) == L"Folder - Copy (2)",
          "name.copy_folder2");
    check(core::unique_copy_name({ L".env.local" }, L".env.local", false) == L".env - Copy.local",
          "name.copy_dotfile_ext");
    {
        const std::wstring source = std::wstring(200, L'b') + L".txt";
        const std::wstring copy = core::unique_copy_name({ source }, source, false);
        check(copy.size() <= 255 && copy.size() > 200 && copy.find(L" - Copy") != std::wstring::npos &&
                  copy.size() >= 4 && copy.substr(copy.size() - 4) == L".txt",
              "name.copy_long");
    }
    std::vector<core::DriveInfo> drives;
    core::DriveInfo d;
    d.root = L"C:\\";
    d.display_name = L"Windows (C:)";
    drives.push_back(d);
    check(core::tab_title_for(L"::thispc", drives) == L"This PC", "name.tab_thispc");
    check(core::tab_title_for(L"C:\\", drives) == L"Windows (C:)", "name.tab_drive");
    check(core::tab_title_for(L"C:\\Users\\Alex\\Pictures", drives) == L"Pictures", "name.tab_folder");

    std::vector<char> sel;
    int anchor = -1;
    core::apply_click_selection(sel, 5, 2, false, false, anchor);
    check(core::selected_count(sel) == 1 && sel[2] && anchor == 2, "sel.click");
    core::apply_click_selection(sel, 5, 4, true, false, anchor);
    check(core::selected_count(sel) == 2 && sel[4] && anchor == 4, "sel.ctrl");
    core::apply_click_selection(sel, 5, 1, false, true, anchor);
    check(core::selected_count(sel) == 4 && sel[1] && sel[4] && !sel[0] && anchor == 4, "sel.shift_range");
    core::apply_click_selection(sel, 5, -1, false, false, anchor);
    check(core::selected_count(sel) == 0 && anchor == -1, "sel.clear_empty");
    core::select_all_items(sel, 5);
    check(core::selected_count(sel) == 5 && core::first_selected(sel) == 0, "sel.all");
    std::vector<core::FileEntry> entries;
    std::vector<core::OrderedItem> ordered;
    for (int i = 0; i < 5; ++i) {
        entries.push_back(make_entry(L"f", false, static_cast<uint64_t>(i + 1) * 1024, 1));
        ordered.push_back(core::OrderedItem{ i, -1 });
    }
    std::vector<char> pick = { 1, 0, 1, 0, 0 };
    check(core::selected_bytes(entries, ordered, pick) == 1024 + 3 * 1024, "sel.bytes");

    core::Settings s;
    s.window_x = 40;
    s.window_y = 60;
    s.window_w = 1400;
    s.window_h = 900;
    s.maximized = true;
    s.view_mode = static_cast<int>(core::ViewMode::Details);
    s.sort_field = static_cast<int>(core::SortField::Size);
    s.sort_dir = 1;
    s.group_field = static_cast<int>(core::GroupField::Type);
    s.show_hidden = true;
    s.show_extensions = true;
    s.show_nav_pane = false;
    s.compact_view = true;
    s.item_check_boxes = true;
    s.details_pane = true;
    s.preview_pane = false;
    s.nav_pane_width = 260;
    s.pane_width = 340;
    s.theme_mode = 2;
    s.tabs = { L"C:\\Users\\Alex\\Pictures", L"C:\\" };
    s.active_tab = 1;
    s.pinned = { L"C:\\Users\\Alex\\Desktop", L"C:\\Users\\Alex\\Pictures" };
    const core::Settings parsed = core::settings_parse(core::settings_serialize(s));
    check(parsed.window_x == 40 && parsed.window_w == 1400 && parsed.maximized, "settings.window");
    check(parsed.view_mode == static_cast<int>(core::ViewMode::Details) &&
              parsed.sort_field == static_cast<int>(core::SortField::Size) && parsed.sort_dir == 1 &&
              parsed.group_field == static_cast<int>(core::GroupField::Type), "settings.view");
    check(parsed.show_hidden && parsed.show_extensions && parsed.details_pane && !parsed.preview_pane,
          "settings.flags");
    check(!parsed.show_nav_pane && parsed.compact_view && parsed.item_check_boxes, "settings.show_menu_flags");
    check(parsed.nav_pane_width == 260 && parsed.pane_width == 340 && parsed.theme_mode == 2, "settings.metrics");
    check(core::settings_serialize(s).find(L"nav_pane_width=260") != std::wstring::npos, "settings.nav_key");
    check(core::settings_parse(L"nav_width=300\n").nav_pane_width == 300, "settings.nav_legacy_key");
    check(parsed.tabs.size() == 2 && parsed.tabs[0] == L"C:\\Users\\Alex\\Pictures" && parsed.tabs[1] == L"C:\\",
          "settings.tabs");
    check(parsed.active_tab == 1 && parsed.pinned.size() == 2, "settings.active_pins");
    const core::Settings bad = core::settings_parse(
        L"view_mode=99\nwindow_w=10\nnav_pane_width=9999\npane_width=1\ntheme_mode=7\n"
        L"tab0=C:\\A\ntab1=C:\\B\nactive_tab=5\npinned=zzz\nsort_dir=42\n");
    check(bad.view_mode == static_cast<int>(core::ViewMode::Tiles), "settings.clamp_view_default_tiles");
    const core::Settings defaults;
    check(defaults.view_mode == static_cast<int>(core::ViewMode::Tiles) && defaults.nav_pane_width == 197 &&
              defaults.pane_width == 275 && defaults.show_nav_pane && !defaults.compact_view &&
              !defaults.item_check_boxes, "settings.reference_defaults");
    check(bad.window_w == 640 && bad.nav_pane_width == 420 && bad.pane_width == 220 && bad.theme_mode == 0,
          "settings.clamp_ranges");
    check(core::settings_parse(L"nav_pane_width=10\n").nav_pane_width == 160, "settings.clamp_nav_min");
    check(bad.tabs.size() == 2 && bad.active_tab == 1, "settings.clamp_tabs");
    check(bad.sort_dir == 0, "settings.clamp_sort_dir");
    {
        core::Settings cols;
        cols.columns = { { 2, 2000, false }, { 2, 100, true }, { 99, 100, true }, { -1, 100, true },
                         { 0, 5, false }, { 1, -3, true } };
        core::settings_clamp(cols);
        const int n = static_cast<int>(core::ColumnId::Count);
        bool perm = static_cast<int>(cols.columns.size()) == n && cols.columns[0].id == 2 &&
                    cols.columns[1].id == 0 && cols.columns[2].id == 1;
        std::vector<int> seen;
        for (const auto& c : cols.columns) {
            if (c.id < 0 || c.id >= n || std::find(seen.begin(), seen.end(), c.id) != seen.end())
                perm = false;
            seen.push_back(c.id);
        }
        check(perm, "settings.columns_permutation");
        const auto find_col = [&](int id) -> const core::ColumnPref* {
            for (const auto& c : cols.columns)
                if (c.id == id)
                    return &c;
            return nullptr;
        };
        const core::ColumnPref* cname = find_col(static_cast<int>(core::ColumnId::Name));
        const core::ColumnPref* ctype = find_col(2);
        const core::ColumnPref* cmod = find_col(1);
        check(cname && cname->visible && cname->width == 80, "settings.columns_name_always_visible");
        check(ctype && ctype->width == 1200 && !ctype->visible && cmod &&
                  cmod->width == core::column_default_width(core::ColumnId::DateModified),
              "settings.columns_widths_clamped");
        cols.columns = core::default_column_prefs();
        cols.columns[1].width = 222;
        std::swap(cols.columns[1], cols.columns[2]);
        cols.columns[4].visible = true;
        cols.columns[9].visible = true;
        const core::Settings rt = core::settings_parse(core::settings_serialize(cols));
        bool rt_ok = rt.columns.size() == cols.columns.size();
        for (size_t i = 0; rt_ok && i < rt.columns.size(); ++i) {
            rt_ok = rt.columns[i].id == cols.columns[i].id &&
                    rt.columns[i].width == cols.columns[i].width &&
                    rt.columns[i].visible == cols.columns[i].visible;
        }
        check(rt_ok, "settings.columns_roundtrip");
    }
}

void test_fake_platform()
{
    tests::FakePlatform fake;
    fake.seed_standard();
    std::wstring err;
    auto root = fake.enumerate_dir(L"C:\\", false, err);
    check(err.empty() && root.size() == 16, "fake.root_16");
    check(find_name(root, L".GamingRoot") != nullptr && find_name(root, L"DumpStack.log") != nullptr,
          "fake.root_files");
    check(find_name(root, L".hidden-notes.txt") == nullptr, "fake.root_hidden_off");
    auto root_hidden = fake.enumerate_dir(L"C:\\", true, err);
    check(root_hidden.size() == 17 && find_name(root_hidden, L".hidden-notes.txt") != nullptr,
          "fake.root_hidden_on");
    check(root[0].is_dir && !root[0].is_hidden, "fake.entry_attrs");
    auto missing = fake.enumerate_dir(L"C:\\Nope", false, err);
    check(missing.empty() && !err.empty(), "fake.missing_dir");

    check(fake.list_drives().size() == 4, "fake.drives");
    check(fake.list_drives()[0].display_name == L"Windows (C:)", "fake.drive_name");
    check(fake.known_folder(core::KnownFolder::Pictures) == L"C:\\Users\\Alex\\Pictures", "fake.known_folder");
    check(fake.load_text_preview(L"C:\\Users\\Alex\\Documents\\Welcome.txt", 4096).find(L"LightExplorer") !=
              std::wstring::npos, "fake.text_preview");
    check(fake.dir_exists(L"C:\\Users\\Alex") && !fake.dir_exists(L"C:\\Nope"), "fake.dir_exists");

    auto op = fake.create_folder(L"C:\\Users\\Alex\\Documents", L"New folder");
    check(op.ok && op.path == L"C:\\Users\\Alex\\Documents\\New folder", "fake.create_folder");
    auto dup = fake.create_folder(L"C:\\Users\\Alex\\Documents", L"New folder");
    check(!dup.ok && !dup.error.empty(), "fake.create_folder_dup");
    auto text = fake.create_text_file(L"C:\\Users\\Alex\\Documents", L"New Text Document.txt");
    check(text.ok && fake.table(L"C:\\Users\\Alex\\Documents") != nullptr, "fake.create_text");
    auto bmp = fake.create_bitmap_file(L"C:\\Users\\Alex\\Documents", L"New Bitmap Image.bmp");
    check(bmp.ok, "fake.create_bitmap");
    auto lnk = fake.create_shortcut(L"C:\\Users\\Alex\\Documents", L"C:\\Users\\Alex\\Pictures\\Beach.jpg",
                                    L"Beach - Shortcut.lnk");
    check(lnk.ok && has_op(fake, L"create_shortcut:"), "fake.create_shortcut");
    auto ren = fake.rename_item(op.path, L"Trip");
    check(ren.ok && ren.path == L"C:\\Users\\Alex\\Documents\\Trip", "fake.rename");
    check(find_name(*fake.table(L"C:\\Users\\Alex\\Documents"), L"Trip") != nullptr &&
              find_name(*fake.table(L"C:\\Users\\Alex\\Documents"), L"New folder") == nullptr,
          "fake.rename_table");
    auto ren_bad = fake.rename_item(ren.path, L"bad/name");
    check(!ren_bad.ok, "fake.rename_invalid");

    auto cp = fake.copy_items({ L"C:\\Users\\Alex\\Documents\\Welcome.txt" }, L"C:\\Users\\Alex\\Projects", false);
    check(cp.ok && find_name(*fake.table(L"C:\\Users\\Alex\\Projects"), L"Welcome.txt") != nullptr,
          "fake.copy");
    auto cp2 = fake.copy_items({ L"C:\\Users\\Alex\\Documents\\Welcome.txt" }, L"C:\\Users\\Alex\\Projects", false);
    check(cp2.ok && find_name(*fake.table(L"C:\\Users\\Alex\\Projects"), L"Welcome - Copy.txt") != nullptr,
          "fake.copy_unique");
    auto cp3 = fake.copy_items({ L"C:\\Users\\Alex\\Documents\\Welcome.txt" }, L"C:\\Users\\Alex\\Projects", false);
    check(cp3.ok && find_name(*fake.table(L"C:\\Users\\Alex\\Projects"), L"Welcome - Copy (2).txt") != nullptr,
          "fake.copy_unique2");
    // Same-folder copy creates Explorer "- Copy" duplicates; repeated paste increments (2).
    auto same1 = fake.copy_items({ L"C:\\Users\\Alex\\Documents\\Welcome.txt" }, L"C:\\Users\\Alex\\Documents", false);
    auto same2 = fake.copy_items({ L"C:\\Users\\Alex\\Documents\\Welcome.txt" }, L"C:\\Users\\Alex\\Documents", false);
    check(same1.ok && same2.ok &&
              find_name(*fake.table(L"C:\\Users\\Alex\\Documents"), L"Welcome - Copy.txt") != nullptr &&
              find_name(*fake.table(L"C:\\Users\\Alex\\Documents"), L"Welcome - Copy (2).txt") != nullptr &&
              find_name(*fake.table(L"C:\\Users\\Alex\\Documents"), L"Welcome.txt") != nullptr,
          "fake.copy_same_folder");
    fake.put_dir(L"C:\\Users\\Alex\\Documents\\Trips", 700);
    auto fold1 = fake.copy_items({ L"C:\\Users\\Alex\\Documents\\Trips" }, L"C:\\Users\\Alex\\Documents", false);
    auto fold2 = fake.copy_items({ L"C:\\Users\\Alex\\Documents\\Trips" }, L"C:\\Users\\Alex\\Documents", false);
    check(fold1.ok && fold2.ok &&
              find_name(*fake.table(L"C:\\Users\\Alex\\Documents"), L"Trips - Copy") != nullptr &&
              find_name(*fake.table(L"C:\\Users\\Alex\\Documents"), L"Trips - Copy (2)") != nullptr &&
              fake.dir_exists(L"C:\\Users\\Alex\\Documents\\Trips - Copy"),
          "fake.copy_folder_same_folder");
    // Same-folder cut is a no-op (keeps the folder, creates no duplicate).
    auto cut_same = fake.copy_items({ L"C:\\Users\\Alex\\Documents\\Trips" }, L"C:\\Users\\Alex\\Documents", true);
    check(cut_same.ok && find_name(*fake.table(L"C:\\Users\\Alex\\Documents"), L"Trips") != nullptr &&
              find_name(*fake.table(L"C:\\Users\\Alex\\Documents"), L"Trips - Copy (3)") == nullptr,
          "fake.move_same_folder_noop");
    auto mv = fake.copy_items({ L"C:\\Users\\Alex\\Documents\\Budget.xlsx" }, L"C:\\Users\\Alex\\Projects", true);
    check(mv.ok && find_name(*fake.table(L"C:\\Users\\Alex\\Projects"), L"Budget.xlsx") != nullptr &&
              find_name(*fake.table(L"C:\\Users\\Alex\\Documents"), L"Budget.xlsx") == nullptr,
          "fake.move");

    auto del = fake.delete_items({ L"C:\\Users\\Alex\\Documents\\Notes.txt" }, false);
    check(del.ok && find_name(*fake.table(L"C:\\Users\\Alex\\Documents"), L"Notes.txt") == nullptr &&
              has_op(fake, L"delete_recycle:"), "fake.delete_recycle");
    auto delp = fake.delete_items({ L"C:\\Users\\Alex\\Documents\\Readme.docx" }, true);
    check(delp.ok && has_op(fake, L"delete_permanent:"), "fake.delete_permanent");

    check(fake.delete_calls == 2, "fake.delete_calls");
    fake.cancel_next_delete = true;
    auto delc = fake.delete_items({ L"C:\\Users\\Alex\\Documents\\Notes.txt" }, false);
    check(delc.cancelled && !delc.ok && has_op(fake, L"delete_recycle_cancel:"), "fake.delete_cancel_seam");
    fake.show_error_dialog(L"Paste failed", L"Access is denied");
    check(has_op(fake, L"error_dialog:Paste failed|Access is denied"), "fake.error_dialog");
    check(fake.set_clipboard_files({ L"C:\\Users\\Alex\\Documents\\Welcome.txt" }, true), "fake.clipboard_set");
    std::vector<std::wstring> clip;
    bool cut = false;
    check(fake.get_clipboard_files(clip, cut) && clip.size() == 1 && cut, "fake.clipboard_get");

    fake.dev_flag = true;
    auto bg_dev = fake.set_as_background(L"C:\\Users\\Alex\\Pictures\\Beach.jpg");
    check(!bg_dev.ok && !bg_dev.error.empty(), "fake.background_dev_blocked");
    auto integ_dev = fake.set_shell_integration(true, true);
    check(!integ_dev.ok, "fake.integration_dev_blocked");
    fake.dev_flag = false;
    auto bg = fake.set_as_background(L"C:\\Users\\Alex\\Pictures\\Beach.jpg");
    check(bg.ok, "fake.background_ok");
    auto integ = fake.set_shell_integration(true, true);
    check(integ.ok && fake.shell_folder_verb_registered() && fake.shell_default_manager(), "fake.integration_ok");
    auto integ_off = fake.set_shell_integration(false, false);
    check(integ_off.ok && !fake.shell_folder_verb_registered() && !fake.shell_default_manager(),
          "fake.integration_off");
    check(!fake.light_compressor_available(), "fake.no_archiver");

    auto zip = fake.create_zip_file(L"C:\\Users\\Alex\\Documents", L"New Compressed (zipped) Folder.zip");
    check(zip.ok && find_name(*fake.table(L"C:\\Users\\Alex\\Documents"), L"New Compressed (zipped) Folder.zip") != nullptr,
          "fake.create_zip");
    auto comp = fake.compress_to_zip({ L"C:\\Users\\Alex\\Documents\\Welcome.txt" }, L"C:\\Users\\Alex\\Documents", L"Welcome.zip");
    check(comp.ok && has_op(fake, L"compress_zip:"), "fake.compress_zip");
    auto extract = fake.extract_archive(L"C:\\Users\\Alex\\Documents\\Welcome.zip", L"C:\\Users\\Alex\\Documents\\Welcome");
    check(extract.ok && fake.dir_exists(L"C:\\Users\\Alex\\Documents\\Welcome") && has_op(fake, L"extract_zip:"),
          "fake.extract_zip");
    check(fake.set_clipboard_text(L"C:\\Users\\Alex\\Documents") && fake.clipboard_text == L"C:\\Users\\Alex\\Documents",
          "fake.clipboard_text");
    fake.open_new_window(L"C:\\Users\\Alex");
    fake.open_folder_options();
    check(has_op(fake, L"new_window:") && has_op(fake, L"folder_options"), "fake.window_options_logs");
    fake.dev_flag = true;
    auto elev_dev = fake.run_as_admin(L"C:\\Windows\\notepad.exe");
    check(!elev_dev.ok, "fake.run_as_admin_dev_blocked");
    fake.dev_flag = false;
    auto elev = fake.run_as_admin(L"C:\\Windows\\notepad.exe");
    check(elev.ok && has_op(fake, L"run_as_admin:"), "fake.run_as_admin_ok");
    fake.dev_flag = true;

    core::EnumResult enum_seen;
    fake.request_enum(77, L"C:\\", false, [&](core::EnumResult r) { enum_seen = std::move(r); });
    check(enum_seen.generation == 77 && enum_seen.path == L"C:\\" && enum_seen.entries.size() == 16,
          "fake.request_enum_sync");
    core::ThumbResult thumb;
    fake.request_thumb(L"C:\\Users\\Alex\\Pictures\\Beach.jpg", 80, [&](core::ThumbResult r) { thumb = std::move(r); });
    check(thumb.ok && thumb.w == 80 && thumb.h == 60 && thumb.bgra.size() == 80u * 60u, "fake.thumb_shape");
    check(!thumb.bgra.empty() && (thumb.bgra[0] >> 24) == 0xFF, "fake.thumb_opaque");
}

void test_icon_and_thumb_cache()
{
    const core::FileEntry dir = make_entry(L"Album", true, 0, 100);
    const core::FileEntry exe = make_entry(L"Editor.exe", false, 1024, 200);
    const core::FileEntry lnk = make_entry(L"Notepad.lnk", false, 512, 300);
    const core::FileEntry zip = make_entry(L"Archive.zip", false, 4096, 400);
    const core::FileEntry txt = make_entry(L"Notes.txt", false, 100, 500);
    const core::FileEntry pdf = make_entry(L"Manual.pdf", false, 100, 600);
    check(core::icon_path_based(dir) && core::icon_path_based(exe) && core::icon_path_based(lnk) &&
              core::icon_path_based(zip),
          "icon.path_based_true");
    check(!core::icon_path_based(txt) && !core::icon_path_based(pdf), "icon.path_based_false");

    const std::wstring k1 = core::path_icon_cache_key(L"C:\\Data\\Album", 500, 32);
    const std::wstring k2 = core::path_icon_cache_key(L"c:/data/album/", 500, 32);
    check(k1 == k2 && !k1.empty(), "icon.key_case_path_stable");
    check(k1 != core::path_icon_cache_key(L"C:\\Data\\Album", 501, 32), "icon.key_mtime");
    check(k1 != core::path_icon_cache_key(L"C:\\Data\\Album", 500, 64), "icon.key_px");
    check(k1 != core::path_icon_cache_key(L"C:\\Data\\Other", 500, 32), "icon.key_path");

    const std::wstring e1 = core::ext_icon_cache_key(L"Report.TXT", 16);
    check(e1 == core::ext_icon_cache_key(L"notes.txt", 16), "icon.ext_key_same_ext");
    check(e1 != core::ext_icon_cache_key(L"notes.txt", 32), "icon.ext_key_px");
    check(e1 != core::path_icon_cache_key(L"C:\\Data\\Notes.txt", 500, 16), "icon.ext_vs_path");

    const std::wstring t1 = core::thumb_cache_key(L"C:\\Data\\Album", 500, 64);
    check(t1 == core::thumb_cache_key(L"c:/data/album/", 500, 64), "thumb.key_stable");
    check(t1 != core::thumb_cache_key(L"C:\\Data\\Album", 501, 64), "thumb.key_mtime");
    check(t1 != core::thumb_cache_key(L"C:\\Data\\Album", 500, 96), "thumb.key_px");
    check(t1 != core::path_icon_cache_key(L"C:\\Data\\Album", 500, 64), "thumb.key_differs_from_icon");

    // Fake async icon provider mirrors the shell provider contract: dedup while pending,
    // cache hit after completion, new request when mtime changes.
    tests::FakeIconProvider icons;
    int done_calls = 0;
    check(icons.request_icon(exe, 64, [&]() { ++done_calls; }), "fake_icon.request");
    check(!icons.request_icon(exe, 64, [&]() { ++done_calls; }), "fake_icon.dedup_pending");
    check(!icons.request_icon(txt, 64, [&]() { ++done_calls; }), "fake_icon.skip_ext_entry");
    check(icons.request_count == 1 && icons.pending_count() == 1, "fake_icon.request_count");
    check(icons.file_icon(exe, 64) == nullptr, "fake_icon.fallback_while_pending");
    icons.complete_pending();
    check(done_calls == 1 && icons.pending_count() == 0, "fake_icon.complete_callback");
    const core::IconImage* cached = icons.file_icon(exe, 64);
    check(cached && cached->w == 64 && cached->h == 64 && !cached->bgra.empty(), "fake_icon.cached_hit");
    check(cached != icons.file_icon(exe, 32), "fake_icon.keyed_by_px");
    check(!icons.request_icon(exe, 64, [&]() { ++done_calls; }) && icons.request_count == 1,
          "fake_icon.dedup_cached");
    core::FileEntry changed = exe;
    changed.mtime = 999;
    check(icons.file_icon(changed, 64) == nullptr, "fake_icon.mtime_miss");
    check(icons.request_icon(changed, 64, [&]() { ++done_calls; }) && icons.request_count == 2,
          "fake_icon.mtime_new_request");

    // FakePlatform folder previews: folders with image children show a preview; others fail
    // so the UI falls back to the folder icon. Image files still get photo thumbnails.
    tests::FakePlatform fake;
    fake.seed_standard();
    fake.thumb_requests = 0;
    core::ThumbResult folder;
    fake.request_thumb(L"C:\\Users\\Alex\\Pictures", 64, [&](core::ThumbResult r) { folder = std::move(r); });
    check(folder.ok && folder.w == 64 && folder.h == 64 && !folder.bgra.empty(), "fake.folder_preview");
    core::ThumbResult empty_folder;
    fake.request_thumb(L"C:\\Users\\Alex\\Documents", 64, [&](core::ThumbResult r) { empty_folder = std::move(r); });
    check(!empty_folder.ok && empty_folder.bgra.empty(), "fake.folder_preview_none");
    core::ThumbResult photo;
    fake.request_thumb(L"C:\\Users\\Alex\\Pictures\\Beach.jpg", 64, [&](core::ThumbResult r) { photo = std::move(r); });
    check(photo.ok && photo.w == 64 && photo.h == 48, "fake.file_thumb");
    check(fake.thumb_requests == 3, "fake.thumb_request_count");
}

void test_explorer_integration_cli()
{
    core::ExplorerCliFlags flags;
    check(core::parse_explorer_cli_flag(L"--explorer-on", flags) && flags.on && !flags.off, "cli.on_flag");
    check(core::parse_explorer_cli_flag(L"--explorer-off", flags) && flags.off && flags.on, "cli.off_flag");
    check(core::parse_explorer_cli_flag(L"--silent", flags) && flags.silent, "cli.silent_flag");
    check(!core::parse_explorer_cli_flag(L"--path", flags), "cli.unknown_flag");

    tests::FakePlatform fake;
    fake.seed_standard();
    const auto on = core::run_explorer_integration(fake, true);
    check(on.exit_code == core::kExplorerCliOk && !on.error && fake.shell_folder_verb_registered() &&
              fake.shell_default_manager(),
          "cli.on_enables");
    check(on.message.find(L"default file manager") != std::wstring::npos, "cli.on_message");
    const auto on2 = core::run_explorer_integration(fake, true);
    check(on2.exit_code == core::kExplorerCliOk && fake.shell_folder_verb_registered() &&
              fake.shell_default_manager(),
          "cli.on_idempotent");
    const auto off = core::run_explorer_integration(fake, false);
    check(off.exit_code == core::kExplorerCliOk && !off.error && !fake.shell_folder_verb_registered() &&
              !fake.shell_default_manager(),
          "cli.off_disables");
    check(off.message.find(L"Windows Explorer") != std::wstring::npos, "cli.off_message");
    const auto off2 = core::run_explorer_integration(fake, false);
    check(off2.exit_code == core::kExplorerCliOk && !fake.shell_folder_verb_registered() &&
              !fake.shell_default_manager(),
          "cli.off_idempotent");

    fake.dev_flag = true;
    const auto dev = core::run_explorer_integration(fake, true);
    check(dev.exit_code == core::kExplorerCliDevBlocked && dev.error &&
              dev.message.find(L"DEV") != std::wstring::npos && !fake.shell_default_manager(),
          "cli.dev_blocked");
    fake.dev_flag = false;
    fake.fail_integration = true;
    const auto fail = core::run_explorer_integration(fake, true);
    check(fail.exit_code == core::kExplorerCliError && fail.error && !fail.message.empty() &&
              !fake.shell_default_manager(),
          "cli.error_code");
    fake.fail_integration = false;

    size_t count = 0;
    const core::ExplorerShortcutSpec* specs = core::explorer_start_menu_shortcuts(count);
    check(count == 3 && specs != nullptr, "setup.shortcut_count");
    bool has_main = false, has_on = false, has_off = false;
    for (size_t i = 0; i < count; ++i) {
        if (std::wstring(specs[i].file_name) == L"LightExplorer.lnk" && specs[i].args[0] == L'\0')
            has_main = true;
        if (std::wstring(specs[i].file_name) == L"LightExplorer (ON).lnk" &&
            std::wstring(specs[i].args) == L"--explorer-on")
            has_on = true;
        if (std::wstring(specs[i].file_name) == L"LightExplorer (OFF).lnk" &&
            std::wstring(specs[i].args) == L"--explorer-off")
            has_off = true;
    }
    check(has_main && has_on && has_off, "setup.shortcut_names_args_exact");
    check(std::wstring(core::explorer_desktop_shortcut_name()) == L"LightExplorer.lnk", "setup.desktop_name");
}

void test_update_helpers()
{
    check(core::compare_versions(L"v0.2.0", L"0.1.9") > 0, "update.compare_newer");
    check(core::compare_versions(L"0.1.9", L"v0.1.9") == 0, "update.compare_equal");
    check(core::compare_versions(L"v0.1.8", L"0.1.9") < 0, "update.compare_older");
    const std::wstring setup_json =
        L"{\"tag_name\":\"v0.2.0\",\"html_url\":\"https://github.com/LightSuite/LightExplorer/releases/tag/v0.2.0\","
        L"\"assets\":[{\"name\":\"LightExplorer-v0.2.0-win64-setup.exe\",\"size\":4200000,"
        L"\"browser_download_url\":\"https://github.com/LightSuite/LightExplorer/releases/download/v0.2.0/LightExplorer-v0.2.0-win64-setup.exe\"},"
        L"{\"name\":\"LightExplorer-v0.2.0-win64-setup.exe.sha256\",\"size\":80,"
        L"\"browser_download_url\":\"https://github.com/LightSuite/LightExplorer/releases/download/v0.2.0/LightExplorer-v0.2.0-win64-setup.exe.sha256\"},"
        L"{\"name\":\"LightExplorer-v0.2.0-win64.zip\",\"size\":4000000,"
        L"\"browser_download_url\":\"https://github.com/LightSuite/LightExplorer/releases/download/v0.2.0/LightExplorer-v0.2.0-win64.zip\"}]}";
    const core::UpdateReleaseInfo setup_rel = core::parse_latest_release_json(setup_json);
    bool is_setup = false;
    const core::UpdateAsset* setup_asset = core::pick_install_asset(setup_rel, is_setup);
    check(setup_rel.valid && setup_rel.tag == L"v0.2.0" && is_setup && setup_asset &&
              setup_asset->name == L"LightExplorer-v0.2.0-win64-setup.exe" &&
              core::find_checksum_asset(setup_rel, *setup_asset) != nullptr,
          "update.parse_setup_asset");
    const std::wstring zip_json =
        L"{\"tag_name\":\"v0.2.1\",\"html_url\":\"https://github.com/LightSuite/LightExplorer/releases/tag/v0.2.1\","
        L"\"assets\":[{\"name\":\"LightExplorer-v0.2.1-win64.zip\",\"size\":4000000,"
        L"\"browser_download_url\":\"https://github.com/LightSuite/LightExplorer/releases/download/v0.2.1/LightExplorer-v0.2.1-win64.zip\"},"
        L"{\"name\":\"LightExplorer-v0.2.1-win64.zip.sha256\",\"size\":80,"
        L"\"browser_download_url\":\"https://github.com/LightSuite/LightExplorer/releases/download/v0.2.1/LightExplorer-v0.2.1-win64.zip.sha256\"}]}";
    const core::UpdateReleaseInfo zip_rel = core::parse_latest_release_json(zip_json);
    bool zip_is_setup = true;
    const core::UpdateAsset* zip_asset = core::pick_install_asset(zip_rel, zip_is_setup);
    check(zip_rel.valid && !zip_is_setup && zip_asset && zip_asset->name == L"LightExplorer-v0.2.1-win64.zip" &&
              core::find_checksum_asset(zip_rel, *zip_asset) != nullptr,
          "update.parse_zip_fallback");
    const std::wstring bad_json =
        L"{\"tag_name\":\"v9.9.9\",\"html_url\":\"https://github.com/Evil/LightExplorer/releases/tag/v9.9.9\","
        L"\"assets\":[{\"name\":\"LightExplorer-v9.9.9-win64-setup.exe\","
        L"\"browser_download_url\":\"https://evil.example/LightExplorer-setup.exe\"}]}";
    check(!core::parse_latest_release_json(bad_json).valid && !core::is_allowed_update_url(L"https://evil.example/x.exe") &&
              core::is_allowed_update_url(L"https://github.com/LightSuite/LightExplorer/releases/download/v0.2.0/x.exe"),
          "update.reject_untrusted_url");
    const std::wstring hash = L"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    check(core::extract_sha256_hex(L"  " + hash + L"  LightExplorer-v0.2.0-win64-setup.exe\n") == hash &&
              core::sha256_equal_hex(hash, L"0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789ABCDEF") &&
              !core::sha256_equal_hex(hash, hash.substr(0, 63)) &&
              core::extract_sha256_hex(L"missing").empty(),
          "update.sha256_sidecar");
}

void test_ui_scale()
{
    check(core::resolve_ui_dpi(96, 1920, 1040, 1220, 780) == 96, "uiscale.1080p_baseline");
    check(core::resolve_ui_dpi(96, 2560, 1400, 1220, 780) == 129, "uiscale.1440p");
    check(core::resolve_ui_dpi(96, 3840, 2120, 1220, 780) == 196, "uiscale.4k_100pct");
    check(core::resolve_ui_dpi(144, 3840, 2120, 1220, 780) == 196, "uiscale.4k_monitor_dpi");
    check(core::resolve_ui_dpi(240, 2560, 1400, 1220, 780) == 151, "uiscale.1440p_250pct_fit");
    check(core::resolve_ui_dpi(96, 1366, 728, 1220, 780) == 80, "uiscale.768p_notebook");
    check(core::resolve_ui_dpi(0, 1920, 1040, 1220, 780) == 96, "uiscale.zero_dpi_fallback");
    check(core::resolve_ui_dpi(120, 0, 0, 1220, 780) == 120, "uiscale.no_work_area_fallback");
    check(core::resolve_ui_dpi(96, 7680, 4240, 1220, 780) == 240, "uiscale.max_clamp");
}

void test_picker_hook_recovery_caret()
{
    // Picker request/result protocol round-trip + legacy mode defaults.
    core::PickerRequest req;
    req.mode = static_cast<int>(core::PickerMode::SaveFile);
    req.title = L"Save Report";
    req.initial_dir = L"C:\\Users\\Alex\\Documents";
    req.filename = L"Draft.txt";
    req.default_extension = L"txt";
    req.ok_label = L"Save";
    req.multi_select = false;
    req.overwrite_prompt = true;
    req.show_hidden = true;
    req.owner = L"12345";
    req.result_path = L"C:\\Temp\\res.txt";
    req.ready_path = L"C:\\Temp\\ready.txt";
    req.filters.push_back({ L"Text documents (*.txt;*.md)", L"*.txt;*.md" });
    req.filters.push_back({ L"All files (*.*)", L"*.*" });
    const core::PickerRequest back = core::picker_request_parse(core::picker_request_serialize(req));
    check(back.mode == req.mode && back.title == req.title && back.initial_dir == req.initial_dir &&
              back.filename == req.filename && back.default_extension == L"txt" && back.ok_label == L"Save" &&
              !back.multi_select && back.overwrite_prompt && back.show_hidden && back.owner == L"12345" &&
              back.result_path == req.result_path && back.ready_path == req.ready_path &&
              back.filters.size() == 2 && back.filters[0].pattern == L"*.txt;*.md" &&
              back.filters[1].name == L"All files (*.*)",
          "picker.request_roundtrip");
    check(core::picker_strip_mnemonics(L"&Open") == L"Open" &&
              core::picker_strip_mnemonics(L"&Select folder") == L"Select folder" &&
              core::picker_strip_mnemonics(L"Save && exit") == L"Save & exit" &&
              core::picker_strip_mnemonics(L"Open") == L"Open",
          "picker.mnemonics_strip");
    const core::PickerRequest mnemonics_req = core::picker_request_parse(L"mode=2\r\nok_label=&Open\r\n");
    check(mnemonics_req.ok_label == L"Open", "picker.request_ok_label_mnemonics");
    const core::PickerRequest legacy = core::picker_request_parse(L"mode=1\r\n");
    check(legacy.mode == 1 && legacy.title == L"Open Folder" && legacy.ok_label == L"Select folder" &&
              legacy.filters.empty(),
          "picker.legacy_folder_defaults");
    const core::PickerRequest open_req = core::picker_request_parse(L"mode=2\r\n");
    check(open_req.mode == 2 && open_req.title == L"Open" && open_req.ok_label == L"Open" &&
              open_req.filters.size() == 1 && open_req.filters[0].pattern == L"*.*" && open_req.multi_select,
          "picker.legacy_files_defaults");
    core::PickerResult ok_res;
    ok_res.status = core::PickerResult::Status::Ok;
    ok_res.paths = { L"C:\\A\\one.txt", L"C:\\B\\two.txt" };
    const core::PickerResult ok_back = core::picker_result_parse(core::picker_result_serialize(ok_res));
    check(ok_back.status == core::PickerResult::Status::Ok && ok_back.paths.size() == 2 &&
              ok_back.paths[1] == L"C:\\B\\two.txt",
          "picker.result_ok");
    core::PickerResult cancel_res;
    cancel_res.status = core::PickerResult::Status::Cancel;
    check(core::picker_result_parse(core::picker_result_serialize(cancel_res)).status ==
              core::PickerResult::Status::Cancel,
          "picker.result_cancel");
    core::PickerResult err_res;
    err_res.status = core::PickerResult::Status::Error;
    err_res.error = L"boom";
    const core::PickerResult err_back = core::picker_result_parse(core::picker_result_serialize(err_res));
    check(err_back.status == core::PickerResult::Status::Error && err_back.error == L"boom", "picker.result_error");
    check(core::picker_pattern_matches(L"Notes.TXT", L"*.txt;*.md") &&
              core::picker_entry_allowed(L"Sub", true, L"*.txt") &&
              !core::picker_entry_allowed(L"image.png", false, L"*.txt;*.md"),
          "picker.patterns");

    // Crash-loop / health recovery state machine.
    core::HookHealth health;
    const uint64_t t0 = 1000;
    core::hook_health_record_failure(health, t0, L"picker_error");
    core::hook_health_record_failure(health, t0 + 100, L"picker_error");
    check(!core::hook_health_should_disable(health, t0 + 200) && health.failures_in_window == 2,
          "hook.health_two_failures_ok");
    core::hook_health_record_success(health, t0 + 150);
    check(health.consecutive_failures == 0 && health.failures_in_window == 2, "hook.health_success_resets_streak");
    core::hook_health_record_failure(health, t0 + 300, L"exit");
    check(core::hook_health_should_disable(health, t0 + 400), "hook.health_crash_loop_threshold");
    check(core::hook_health_disable(health, t0 + 400, L"crash_loop:exit") && !health.enabled &&
              !core::hook_health_should_disable(health, t0 + 500),
          "hook.health_disable");
    const core::HookHealth parsed_health = core::hook_health_parse(core::hook_health_serialize(health));
    check(!parsed_health.enabled && parsed_health.total_failures == 3 && parsed_health.disabled_reason == L"crash_loop:exit",
          "hook.health_roundtrip");
    core::HookHealth window_health;
    core::hook_health_record_failure(window_health, 10, L"a");
    core::hook_health_record_failure(window_health, 20, L"b");
    core::hook_health_record_failure(window_health, 20 + core::kHookFailureWindowMs + 1, L"c");
    check(window_health.failures_in_window == 1 && !core::hook_health_should_disable(window_health, 30 + core::kHookFailureWindowMs),
          "hook.health_window_resets");
    core::HookHealth event_health;
    check(core::hook_health_apply_event(event_health, core::hook_event_line(false, 50, L"ready_timeout"), 100) &&
              event_health.failures_in_window == 1 && event_health.disabled_reason == L"ready_timeout",
          "hook.event_apply_fail");
    core::hook_health_record_success(event_health, 110);
    check(event_health.consecutive_successes == 1 && !core::hook_health_should_disable(event_health, 120),
          "hook.event_success_decays");

    // Target policy: generic user-app allow, generic Windows-tree/shell/AppContainer/elevated/own
    // exclusions (no per-app allowlist); DEV allowlist.
    core::HookPolicyInput p;
    p.image_name = L"Code.exe";
    p.image_path = L"C:\\Users\\Alex\\AppData\\Local\\Programs\\Microsoft VS Code\\Code.exe";
    check(core::hook_target_decision(p).inject, "hook.policy_vscode_allowed");
    p.image_name = L"Notepad.exe";
    p.image_path = L"C:\\Program Files\\WindowsApps\\Microsoft.WindowsNotepad_1.0\\Notepad\\Notepad.exe";
    check(core::hook_target_decision(p).inject, "hook.policy_notepad_packaged_allowed");
    p.image_name = L"notepad.exe";
    p.image_path = L"C:\\Windows\\System32\\notepad.exe";
    check(!core::hook_target_decision(p).inject, "hook.policy_windows_tree_denied");
    p.image_name = L"explorer.exe";
    p.image_path = L"C:\\Windows\\explorer.exe";
    check(!core::hook_target_decision(p).inject, "hook.policy_explorer_denied");
    p.image_name = L"SearchHost.exe";
    p.image_path = L"C:\\Windows\\SystemApps\\MicrosoftWindows.Client.CBS_1\\SearchHost.exe";
    check(!core::hook_target_decision(p).inject, "hook.policy_shell_search_denied");
    p.image_name = L"LightExplorer.exe";
    p.image_path = L"C:\\Apps\\LightExplorer.exe";
    check(!core::hook_target_decision(p).inject, "hook.policy_self_denied");
    p.image_name = L"cmd.exe";
    p.image_path = L"C:\\Windows\\System32\\cmd.exe";
    check(!core::hook_target_decision(p).inject, "hook.policy_system32_denied");
    p.image_name = L"Code.exe";
    p.image_path = L"C:\\VSCode\\Code.exe";
    p.elevated = true;
    check(!core::hook_target_decision(p).inject, "hook.policy_elevated_denied");
    p.elevated = false;
    p.app_container = true;
    check(!core::hook_target_decision(p).inject, "hook.policy_appcontainer_denied");
    p.app_container = false;
    p.dev_test_mode = true;
    p.dev_allow_list = L"LightExplorerTestTarget.exe";
    check(!core::hook_target_decision(p).inject, "hook.policy_dev_allowlist_blocks_others");
    p.image_name = L"LightExplorerTestTarget.exe";
    p.image_path = L"C:\\build\\LightExplorerTestTarget.exe";
    check(core::hook_target_decision(p).inject, "hook.policy_dev_allowlist_allows_target");
    const core::HookPaths prod_paths = core::hook_paths(false, L"C:\\Local");
    const core::HookPaths dev_paths = core::hook_paths(true, L"C:\\Local");
    check(prod_paths.registry_key != dev_paths.registry_key && !prod_paths.run_key.empty() &&
              dev_paths.run_key.empty() && prod_paths.disabled_file != dev_paths.disabled_file &&
              prod_paths.state_file.find(L"LightExplorer\\hook") != std::wstring::npos,
          "hook.paths_isolated_dev");

    // Centralized caret blink model.
    check(core::caret_blink_interval_ms(0xFFFFFFFFu) == 0 && core::caret_blink_interval_ms(0) == 530 &&
              core::caret_blink_interval_ms(250) == 250,
          "caret.interval_system");
    check(core::caret_visible_at(1000, 1000, 500) && core::caret_visible_at(1499, 1000, 500) &&
              !core::caret_visible_at(1500, 1000, 500) && !core::caret_visible_at(1999, 1000, 500) &&
              core::caret_visible_at(2000, 1000, 500) && core::caret_visible_at(999999, 1000, 0),
          "caret.blink_phases");
    check(core::caret_next_toggle_ms(1000, 1000, 500) == 1500 && core::caret_next_toggle_ms(1600, 1000, 500) == 2000 &&
              core::caret_next_toggle_ms(100, 100, 0) == 0,
          "caret.next_toggle");
}

}  // namespace

int wmain()
{
    test_picker_hook_recovery_caret();
    test_ui_scale();
    test_identity_and_dev();
    test_paths_and_types();
    test_formatting();
    test_sort_filter_group();
    test_names_selection_settings();
    test_fake_platform();
    test_icon_and_thumb_cache();
    test_explorer_integration_cli();
    test_update_helpers();
    if (g_fails > 0) {
        std::printf("TEST_FAILED %d/%d\n", g_fails, g_checks);
        return 1;
    }
    std::printf("TEST_OK %d checks\n", g_checks);
    return 0;
}
