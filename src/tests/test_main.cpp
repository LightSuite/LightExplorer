#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "core/caret_blink.h"
#include "core/disk_usage.h"
#include "core/file_change.h"
#include "core/memory_trim.h"
#include "core/model.h"
#include "core/ooxml.h"
#include "core/picker_protocol.h"
#include "core/preview_formats.h"
#include "core/shell_menu_protocol.h"
#include "core/zip_reader.h"
#include "core/taskbar_pin.h"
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

    // Taskbar pin identity decision: legacy Taskband cache (pinned entry but no explicit AUMID)
    // requires implicit process identity; explicit or absent pins keep explicit AUMID mode.
    auto utf16 = [](const wchar_t* s) {
        std::vector<uint8_t> out;
        for (; *s; ++s) {
            const uint16_t c = static_cast<uint16_t>(*s);
            out.push_back(static_cast<uint8_t>(c & 0xFF));
            out.push_back(static_cast<uint8_t>(c >> 8));
        }
        return out;
    };
    auto append = [](std::vector<uint8_t>& dst, const std::vector<uint8_t>& src) {
        dst.insert(dst.end(), src.begin(), src.end());
    };
    std::vector<uint8_t> legacy_blob = { 0x01, 0x00, 0x02 };
    append(legacy_blob, utf16(L"lightexplorer.lnk"));
    append(legacy_blob, utf16(L"C:\\Apps\\LightExplorer.exe"));
    std::vector<uint8_t> explicit_blob = legacy_blob;
    append(explicit_blob, utf16(L"Light.LightExplorer"));
    check(core::taskbar_pin_uses_explicit_aumid({}, false) &&
              core::taskbar_pin_uses_explicit_aumid({}, true) &&
              !core::taskbar_pin_uses_explicit_aumid(legacy_blob, true) &&
              core::taskbar_pin_uses_explicit_aumid(explicit_blob, true),
          "taskbar_pin.identity_mode");
    // Clean/fresh install: a pin exists (written by setup) but the Taskband cache only has
    // other apps (or nothing) -> explicit AUMID mode, matching the setup-written shortcuts.
    std::vector<uint8_t> other_apps_blob = { 0x01, 0x00 };
    append(other_apps_blob, utf16(L"File Explorer.lnk"));
    append(other_apps_blob, utf16(L"Microsoft.Windows.Explorer"));
    check(core::taskbar_pin_uses_explicit_aumid(other_apps_blob, true) &&
              core::taskbar_pin_uses_explicit_aumid(other_apps_blob, false),
          "taskbar_pin.fresh_explicit_mode");
    check(core::taskbar_favorites_has_explorer_pin(other_apps_blob) &&
              core::taskbar_favorites_contains(other_apps_blob, L"file explorer.lnk") &&
              core::taskbar_favorites_contains(other_apps_blob, L"microsoft.windows.explorer"),
          "taskbar_pin.explorer_cache");
    // Clean Win11 profile: File Explorer.lnk pin exists -> hijack it in place (no pin API needed).
    core::TaskbarPinSnapshot fresh_pin;
    fresh_pin.explorer_pin_file = true;
    fresh_pin.explorer_in_favorites = true;
    check(core::plan_taskbar_pin(fresh_pin) == core::TaskbarPinMode::HijackExplorer,
          "taskbar_pin.plan_clean_hijack");
    // Upgrade from v0.1.38: pin file was deleted by the old installer, cache still has it.
    core::TaskbarPinSnapshot missing_file;
    missing_file.explorer_in_favorites = true;
    missing_file.own_pin_file = true;
    check(core::plan_taskbar_pin(missing_file) == core::TaskbarPinMode::RepairExplorer,
          "taskbar_pin.plan_repair_missing_pin");
    core::TaskbarPinSnapshot own_pin;
    own_pin.own_pin_file = true;
    check(core::plan_taskbar_pin(own_pin) == core::TaskbarPinMode::RefreshOwn,
          "taskbar_pin.plan_own_refresh");
    core::TaskbarPinSnapshot no_pin;
    check(core::plan_taskbar_pin(no_pin) == core::TaskbarPinMode::CreateOwn,
          "taskbar_pin.plan_create_own");
    // Restore safety: original backup wins; synthesized pin restores stock Explorer; only our
    // own pin is unpinned on default-manager disable; uninstall removes even a legacy pin.
    core::TaskbarRestoreSnapshot r1;
    r1.backup_file = true;
    r1.synthesized_explorer = true;
    const auto p1 = core::plan_taskbar_restore(r1);
    check(p1.restore_explorer_from_backup && !p1.recreate_explorer_pin && p1.delete_backup &&
              !p1.remove_own_pin,
          "taskbar_restore.backup_wins");
    core::TaskbarRestoreSnapshot r2;
    r2.synthesized_explorer = true;
    const auto p2 = core::plan_taskbar_restore(r2);
    check(!p2.restore_explorer_from_backup && p2.recreate_explorer_pin && p2.delete_backup,
          "taskbar_restore.synthesized_recreate");
    core::TaskbarRestoreSnapshot r3;
    r3.own_pin_file = true;
    const auto p3 = core::plan_taskbar_restore(r3);
    check(!p3.remove_own_pin, "taskbar_restore.keep_user_pin_on_disable");
    r3.uninstall = true;
    r3.own_owned = true;
    const auto p4 = core::plan_taskbar_restore(r3);
    check(p4.remove_own_pin && p4.delete_backup, "taskbar_restore.uninstall_removes_own_pin");
}

void test_paths_and_types()
{
    check(core::join_path(L"C:\\Users", L"Alex") == L"C:\\Users\\Alex", "path.join");
    check(core::join_path(L"C:\\", L"x") == L"C:\\x", "path.join_root");
    check(core::normalize_path_lexical(L"C:/Users//Alex/") == L"C:\\Users\\Alex", "path.normalize");
    check(core::normalize_path_lexical(L"\\\\srv\\share//Dir/") == L"\\\\srv\\share\\Dir",
          "path.normalize_unc_prefix");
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
    check(core::is_image_file(L"Beach.JPG") && core::is_image_file(L"a.png") &&
              core::is_image_file(L"photo.jfif") && core::is_image_file(L"phone.HEIC") &&
              core::is_image_file(L"modern.avif") && core::is_image_file(L"raw.cr3") &&
              !core::is_image_file(L"notes.txt"),
          "type.image_ext");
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

    // OneDrive folder resolution: env vars (legacy/consumer/commercial) -> registry UserFolder ->
    // home\OneDrive fallback, only accepting existing absolute directories.
    auto exists_in = [](const std::vector<std::wstring>& list) {
        return [list](const std::wstring& p) {
            for (const auto& d : list)
                if (core::iequals(d, p))
                    return true;
            return false;
        };
    };
    check(core::resolve_onedrive_folder(L"C:\\OD\\Env", L"D:\\Consumer", L"E:\\Business",
                                        { L"F:\\Registry" }, L"C:\\Users\\Alex",
                                        exists_in({ L"C:\\OD\\Env", L"D:\\Consumer", L"F:\\Registry" })) ==
              L"C:\\OD\\Env",
          "onedrive.env_first");
    check(core::resolve_onedrive_folder(L"C:\\Missing", L"D:\\Consumer", L"E:\\Business",
                                        { L"F:\\Registry" }, L"C:\\Users\\Alex",
                                        exists_in({ L"D:\\Consumer", L"F:\\Registry" })) == L"D:\\Consumer",
          "onedrive.env_missing_falls_through");
    check(core::resolve_onedrive_folder(L"", L"", L"E:\\Business", {},
                                        L"C:\\Users\\Alex",
                                        exists_in({ L"E:\\Business" })) == L"E:\\Business",
          "onedrive.commercial_env");
    check(core::resolve_onedrive_folder(L"", L"", L"",
                                        { L"F:\\Missing", L"G:\\OneDrive - Contoso" },
                                        L"C:\\Users\\Alex",
                                        exists_in({ L"G:\\OneDrive - Contoso" })) ==
              L"G:\\OneDrive - Contoso",
          "onedrive.registry_userfolder");
    check(core::resolve_onedrive_folder(L"", L"", L"", {}, L"C:\\Users\\Alex",
                                        exists_in({ L"C:\\Users\\Alex\\OneDrive" })) ==
              L"C:\\Users\\Alex\\OneDrive",
          "onedrive.home_fallback_existing");
    check(core::resolve_onedrive_folder(L"relative\\OneDrive", L"", L"", { L"C:\\Missing" },
                                        L"C:\\Users\\Alex",
                                        exists_in({ L"relative\\OneDrive" }))
              .empty(),
          "onedrive.none_valid_omitted");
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
    s.context_menu_modern = true;
    s.details_pane = true;
    s.preview_pane = false;
    s.nav_pane_width = 260;
    s.restore_tabs_on_startup = false;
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
    check(!parsed.show_nav_pane && parsed.compact_view && parsed.item_check_boxes &&
              parsed.context_menu_modern, "settings.show_menu_flags");
    check(core::Settings{}.context_menu_modern &&
              core::settings_parse(L"").context_menu_modern &&
              !core::settings_parse(L"context_menu_modern=0\n").context_menu_modern,
          "settings.context_menu_modern_default");
    check(parsed.nav_pane_width == 260 && parsed.pane_width == 340 && parsed.theme_mode == 2, "settings.metrics");
    check(parsed.nav_font_size == 13 && core::Settings{}.nav_font_size == 13 &&
              core::settings_parse(L"nav_font_size=99\n").nav_font_size == 14 &&
              core::settings_parse(L"nav_font_size=1\n").nav_font_size == 12 &&
              core::Settings{}.main_font_size == 13 && core::Settings{}.menu_font_size == 14 &&
              core::Settings{}.chrome_font_size == 13 &&
              core::settings_parse(L"main_font_size=99\nmenu_font_size=1\nchrome_font_size=99\n")
                      .main_font_size == 15 &&
              core::settings_parse(L"main_font_size=99\nmenu_font_size=1\nchrome_font_size=99\n")
                      .menu_font_size == 13 &&
              core::settings_parse(L"main_font_size=99\nmenu_font_size=1\nchrome_font_size=99\n")
                      .chrome_font_size == 15,
          "settings.font_sizes");
    check(core::Settings{}.thispc_usage_open == false &&
              core::Settings{}.thispc_usage_height == 210 &&
              core::settings_parse(L"thispc_usage_open=1\nthispc_usage_height=9999\n")
                      .thispc_usage_open &&
              core::settings_parse(L"thispc_usage_height=9999\n").thispc_usage_height == 520 &&
              core::settings_parse(L"thispc_usage_height=1\n").thispc_usage_height == 140,
          "settings.thispc_usage");
    {
        core::DiskUsageTree t;
        t.ok = true;
        t.root = L"C:\\";
        t.root_node.name = L"C:";
        t.root_node.path = L"C:\\";
        t.root_node.size = 100;
        auto add = [&](const wchar_t* n, uint64_t s) {
            core::DiskUsageNode c;
            c.name = n;
            c.path = std::wstring(L"C:\\") + n;
            c.size = s;
            c.is_dir = true;
            t.root_node.children.push_back(std::move(c));
        };
        add(L"Windows", 60);
        add(L"Users", 30);
        add(L"ProgramData", 10);
        const auto cells = core::treemap_layout(t, 400, 200);
        bool bounds = !cells.empty();
        uint64_t sum = 0;
        for (const auto& c : cells) {
            bounds = bounds && c.left >= 0 && c.top >= 0 && c.right <= 400 && c.bottom <= 200 &&
                     c.right > c.left && c.bottom > c.top;
            sum += c.size;
        }
        check(bounds && cells.size() <= 400 && sum <= t.root_node.size, "disk_usage.treemap_bounds");
        core::DiskUsageTree gt;
        gt.ok = true;
        gt.root = L"C:\\";
        gt.root_node.name = L"C:";
        for (int i = 0; i < 20; ++i) {
            core::DiskUsageNode c;
            c.name = L"Dir" + std::to_wstring(i);
            c.path = L"C:\\" + c.name;
            c.size = static_cast<uint64_t>((i + 1) * 10);
            gt.root_node.children.push_back(std::move(c));
            gt.root_node.size += static_cast<uint64_t>((i + 1) * 10);
        }
        core::DiskUsageNode files;
        files.name = L"Docs";
        files.path = L"C:\\Docs";
        files.size = 500;
        files.is_dir = false;
        files.is_files = true;
        files.file_count = 4;
        gt.root_node.children.push_back(std::move(files));
        gt.root_node.size += 500;
        gt.total_bytes = gt.root_node.size;
        const auto gcells = core::treemap_layout(gt, 800, 400, 60);
        bool grouped = false, files_ok = false;
        for (const auto& c : gcells) {
            if (c.name == L"Other (10 items)" && c.size == 550)
                grouped = true;
            if (c.name == L"Docs" && c.is_files && c.file_count == 4)
                files_ok = true;
        }
        check(grouped && files_ok && gcells.size() <= 20, "disk_usage.treemap_grouping_files_meta");
        check(core::classify_file_category(L"x.rpf") == core::FileCategory::Games &&
                  core::classify_file_category(L"x.pak") == core::FileCategory::Archives &&
                  core::classify_file_category(L"x.psd") == core::FileCategory::Design &&
                  core::classify_file_category(L"x.cpp") == core::FileCategory::Development &&
                  core::classify_file_category(L"x.obj") == core::FileCategory::Development &&
                  core::classify_file_category(L"x.dds") == core::FileCategory::Images &&
                  core::classify_file_category(L"x.sig") == core::FileCategory::Other,
              "disk_usage.categories");
    }
    check(core::settings_serialize(s).find(L"nav_pane_width=260") != std::wstring::npos, "settings.nav_key");
    check(!parsed.restore_tabs_on_startup &&
              core::settings_serialize(s).find(L"restore_tabs_on_startup=0") != std::wstring::npos &&
              core::Settings{}.restore_tabs_on_startup,
          "settings.restore_tabs_default_on");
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
        // Folder Options: defaults match the pre-existing behavior (no surprise changes on upgrade).
        const core::FolderOptions def = core::default_folder_options();
        check(!def.open_new_window && !def.single_click && !def.show_hidden && def.hide_extensions &&
                  def.hide_os_files && !def.always_show_icons && !def.compact_view && !def.item_check_boxes &&
                  !def.full_path_title,
              "folder_options.defaults");
        const core::Settings old = core::settings_parse(L"show_hidden=0\nshow_extensions=0\n");
        check(old.hide_os_files && !old.always_show_icons && !old.single_click && !old.open_new_window &&
                  !old.full_path_title,
              "folder_options.legacy_settings_defaults");
        core::Settings opt = s;
        core::FolderOptions fo;
        fo.open_new_window = true;
        fo.single_click = true;
        fo.show_hidden = true;
        fo.hide_extensions = false;
        fo.hide_os_files = false;
        fo.always_show_icons = true;
        fo.compact_view = true;
        fo.item_check_boxes = true;
        fo.full_path_title = true;
        core::apply_folder_options(opt, fo);
        const core::Settings back = core::settings_parse(core::settings_serialize(opt));
        const core::FolderOptions back_fo = core::folder_options_from_settings(back);
        check(core::folder_options_equal(back_fo, fo) && back.single_click && back.open_new_window &&
                  back.hide_os_files == false && back.always_show_icons && back.full_path_title &&
                  back.show_extensions && back.show_hidden && back.compact_view && back.item_check_boxes,
              "folder_options.settings_roundtrip");
        const core::Settings min_ini = core::settings_parse(L"hide_os_files=0\nalways_show_icons=1\n");
        check(!min_ini.hide_os_files && min_ini.always_show_icons && !min_ini.single_click,
              "folder_options.parse_flags");
    }
    {
        // Quick access merge: existing pins keep priority/order, incoming duplicates
        // (case-insensitive) and This PC/empty entries are skipped, 24-entry cap respected.
        const auto merged = core::merge_pinned_folders(
            { L"C:\\Users\\Alex\\Documents", L"C:\\Work" },
            { L"c:\\users\\alex\\documents", L"", L"::thispc", L"C:\\Projects", L"C:\\Projects",
              L"C:\\Music" });
        check(merged.size() == 4 && merged[0] == L"C:\\Users\\Alex\\Documents" &&
                  merged[1] == L"C:\\Work" && merged[2] == L"C:\\Projects" &&
                  merged[3] == L"C:\\Music",
              "pins.merge_dedupe_order");
        std::vector<std::wstring> many_existing, many_incoming;
        for (int i = 0; i < 20; ++i)
            many_existing.push_back(L"C:\\E" + std::to_wstring(i));
        for (int i = 0; i < 20; ++i)
            many_incoming.push_back(L"C:\\I" + std::to_wstring(i));
        const auto capped = core::merge_pinned_folders(many_existing, many_incoming, 24);
        check(capped.size() == 24 && capped[0] == L"C:\\E0" && capped[19] == L"C:\\E19" &&
                  capped[20] == L"C:\\I0" && capped[23] == L"C:\\I3",
              "pins.merge_cap");
        // OneDrive/cloud pin candidates survive missing/non-hydrated paths; missing local paths
        // and plain files are rejected; path containment is separator-boundary aware.
        const std::vector<std::wstring> cloud_roots = { L"C:\\Users\\Alex\\OneDrive" };
        check(core::path_under_folder(L"C:\\Users\\Alex\\OneDrive\\Docs", L"C:\\Users\\Alex\\OneDrive") &&
                  !core::path_under_folder(L"C:\\Users\\Alex\\OneDrive2\\Docs",
                                           L"C:\\Users\\Alex\\OneDrive"),
              "pins.path_under_folder");
        check(core::keep_pinned_folder_path(L"C:\\Users\\Alex\\OneDrive\\CloudDocs", 0xFFFFFFFFu,
                                            cloud_roots) &&
                  core::keep_pinned_folder_path(L"C:\\Other\\PlainDir", 0x10u, cloud_roots) &&
                  core::keep_pinned_folder_path(L"C:\\Other\\OnlineOnly", 0x400000u, cloud_roots) &&
                  !core::keep_pinned_folder_path(L"C:\\Missing\\Gone", 0xFFFFFFFFu, cloud_roots) &&
                  !core::keep_pinned_folder_path(L"C:\\Other\\file.txt", 0x20u, cloud_roots),
              "pins.keep_cloud_and_existing_folders");
        // Quick access ordered model + removed-defaults state round-trip through settings.ini.
        core::Settings qs;
        qs.pinned = { L"C:\\Users\\Alex\\Videos", L"C:\\Users\\Alex\\Music",
                      L"C:\\Users\\Alex\\Documents\\Notes.txt" };
        qs.quick_removed_defaults = { 0, 2, 4 };
        qs.quick_model = true;
        const core::Settings qp = core::settings_parse(core::settings_serialize(qs));
        check(qp.quick_model && qp.pinned.size() == 3 &&
                  qp.pinned[0] == L"C:\\Users\\Alex\\Videos" &&
                  qp.pinned[1] == L"C:\\Users\\Alex\\Music" &&
                  qp.pinned[2] == L"C:\\Users\\Alex\\Documents\\Notes.txt" &&
                  qp.quick_removed_defaults == qs.quick_removed_defaults,
              "pins.quick_order_removed_roundtrip");
        const core::Settings legacy_no_key = core::settings_parse(L"pin0=C:\\A\npin1=C:\\B\n");
        check(!legacy_no_key.quick_model && legacy_no_key.pinned.size() == 2 &&
                  legacy_no_key.quick_removed_defaults.empty(),
              "pins.legacy_settings_detected");
    }
    {
        // Launch decision: taskbar middle-click executes the pinned shortcut (--new-window), a
        // normal taskbar click never launches, --navigate forwards, pickers always open a window.
        const auto bare = core::decide_launch(true, false, false, false);
        const auto fresh = core::decide_launch(false, false, false, false);
        const auto middle = core::decide_launch(true, true, false, false);
        const auto path = core::decide_launch(true, false, true, false);
        const auto picker = core::decide_launch(true, false, false, true);
        check(bare.toggle_existing && !bare.create_window && !bare.forward_path,
              "launch.bare_activates_or_toggles");
        check(fresh.create_window && !fresh.toggle_existing, "launch.first_instance");
        check(middle.create_window && !middle.toggle_existing, "launch.new_window_flag");
        check(path.forward_path && !path.toggle_existing && !path.create_window && !path.create_window,
              "launch.start_path_forwarded");
        check(picker.create_window, "launch.picker_new_window");
    }
    {
        // Spawn arguments must survive spaces and trailing-backslash drive roots ("C:\").
        check(core::quote_command_line_arg(L"C:\\Users\\Alex") == L"C:\\Users\\Alex",
              "launch.quote_plain");
        check(core::quote_command_line_arg(L"C:\\Program Files\\Light Explorer") ==
                  L"\"C:\\Program Files\\Light Explorer\"",
              "launch.quote_spaces");
        check(core::quote_command_line_arg(L"C:\\") == L"C:\\", "launch.quote_drive_root");
        check(core::quote_command_line_arg(L"D:\\My Files\\") == L"\"D:\\My Files\\\\\"",
              "launch.quote_trailing_backslash");
        const std::wstring args_root = core::new_window_command_args(L"C:\\");
        check(args_root == L"--new-window --path C:\\", "launch.new_window_args_root");
        const std::wstring args_space = core::new_window_command_args(L"D:\\My Files\\Pics\\");
        check(args_space == L"--new-window --path \"D:\\My Files\\Pics\"", "launch.new_window_args_space");
    }
    {
        // Secondary window saves shared preferences but preserves primary session fields on disk.
        core::Settings primary;
        primary.window_x = 100;
        primary.window_y = 120;
        primary.window_w = 1400;
        primary.window_h = 900;
        primary.maximized = true;
        primary.tabs = { L"C:\\Users\\Alex\\Pictures", L"C:\\Users\\Alex\\Documents" };
        primary.active_tab = 1;
        primary.open_new_window = false;
        core::Settings secondary;
        secondary.window_x = 400;
        secondary.window_y = 400;
        secondary.window_w = 800;
        secondary.window_h = 600;
        secondary.tabs = { L"::thispc" };
        secondary.active_tab = 0;
        secondary.open_new_window = true;
        secondary.single_click = true;
        secondary.show_hidden = true;
        core::merge_secondary_settings(secondary, primary);
        check(secondary.window_x == 100 && secondary.window_y == 120 && secondary.window_w == 1400 &&
                  secondary.window_h == 900 && secondary.maximized && secondary.tabs.size() == 2 &&
                  secondary.active_tab == 1,
              "launch.secondary_preserves_session");
        check(secondary.open_new_window && secondary.single_click && secondary.show_hidden,
              "launch.secondary_keeps_preferences");
    }
    {
        // H3 shared-key read-modify-write: a stale window A saving its session preserves shared
        // changes made by window B (and vice versa), while shared fields A changed itself win.
        core::Settings baseline;
        baseline.window_x = 10;
        baseline.window_y = 20;
        baseline.tabs = { L"C:\\Users\\Alex\\Documents" };
        baseline.show_hidden = false;
        baseline.show_extensions = false;
        baseline.pinned = { L"C:\\Users\\Alex\\Pictures" };
        baseline.columns = core::default_column_prefs();

        // Window B changes a shared preference (columns + pinned + show_extensions).
        core::Settings b = baseline;
        b.show_extensions = true;
        b.pinned = { L"C:\\Users\\Alex\\Music" };
        b.columns = core::default_column_prefs();
        b.columns[1].width = 333;
        b.window_x = 300;  // secondary placement must not clobber primary session
        b.tabs = { L"::thispc" };
        const core::Settings disk_after_b =
            core::merge_settings_on_save(b, baseline, baseline, true, true);
        check(disk_after_b.show_extensions && disk_after_b.pinned.size() == 1 &&
                  disk_after_b.pinned[0] == L"C:\\Users\\Alex\\Music" &&
                  disk_after_b.columns[1].width == 333 && disk_after_b.window_x == 10 &&
                  disk_after_b.tabs.size() == 1 && disk_after_b.tabs[0] == baseline.tabs[0],
              "settings.secondary_shared_merge");

        // Window A (stale baseline) changed only show_hidden and placement, then saves.
        core::Settings a = baseline;
        a.show_hidden = true;
        a.window_x = 77;
        a.tabs = { L"C:\\" };
        const core::Settings merged_a =
            core::merge_settings_on_save(a, disk_after_b, baseline, false, true);
        check(merged_a.show_hidden && merged_a.show_extensions && merged_a.pinned[0] == L"C:\\Users\\Alex\\Music" &&
                  merged_a.columns[1].width == 333 && merged_a.window_x == 77 &&
                  merged_a.tabs[0] == L"C:\\",
              "settings.primary_stale_shared_merge");

        // Window A later saves only session fields; shared fields untouched since its baseline
        // (its post-merge baseline) come from disk (B's newer values survive).
        core::Settings a2 = merged_a;
        a2.window_x = 88;
        const core::Settings merged_a2 =
            core::merge_settings_on_save(a2, merged_a, merged_a, false, true);
        check(merged_a2.window_x == 88 && merged_a2.show_hidden && merged_a2.show_extensions &&
                  merged_a2.pinned[0] == L"C:\\Users\\Alex\\Music" && merged_a2.columns[1].width == 333,
              "settings.primary_session_save_preserves_shared");

        const std::wstring t1 = core::unique_temp_file_path(L"C:\\data\\settings.ini", 100, 200, 1);
        const std::wstring t2 = core::unique_temp_file_path(L"C:\\data\\settings.ini", 100, 200, 2);
        const std::wstring t3 = core::unique_temp_file_path(L"C:\\data\\settings.ini", 101, 200, 1);
        check(t1 != t2 && t1 != t3 && t1.rfind(L"C:\\data\\settings.ini.tmp.", 0) == 0 &&
                  t1.find(L"100") != std::wstring::npos && t1.find(L"200") != std::wstring::npos,
              "settings.unique_temp_path");
    }
    {
        // Point-to-select gate: only single-click, settled view, no button/overlay, fresh move.
        check(core::hover_select_allowed(true, false, false, false, false, false, false, true) &&
                  !core::hover_select_allowed(false, false, false, false, false, false, false, true) &&
                  !core::hover_select_allowed(true, true, false, false, false, false, false, true) &&
                  !core::hover_select_allowed(true, false, true, false, false, false, false, true) &&
                  !core::hover_select_allowed(true, false, false, true, false, false, false, true) &&
                  !core::hover_select_allowed(true, false, false, false, true, false, false, true) &&
                  !core::hover_select_allowed(true, false, false, false, false, true, false, true) &&
                  !core::hover_select_allowed(true, false, false, false, false, false, true, true) &&
                  !core::hover_select_allowed(true, false, false, false, false, false, false, false),
              "hover_select.gate");
    }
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
    {
        // Optional Folder size column: off by default, own default width/label, sortable, and
        // sorting places known folder sizes before unknown/pending ones (unknown last).
        const std::vector<core::ColumnPref> defs = core::default_column_prefs();
        const core::ColumnPref* fsz = nullptr;
        for (const auto& c : defs)
            if (c.id == static_cast<int>(core::ColumnId::FolderSize))
                fsz = &c;
        check(fsz && !fsz->visible && fsz->width == 120 &&
                  std::wstring(core::column_label(core::ColumnId::FolderSize)) == L"Folder size" &&
                  core::column_is_sortable(core::ColumnId::FolderSize) &&
                  core::column_sort_field(core::ColumnId::FolderSize) == core::SortField::FolderSize &&
                  std::wstring(core::sort_field_label(core::SortField::FolderSize)) == L"Folder size",
              "folder_size.column_defaults_off");
        core::Settings fs;
        fs.columns = core::default_column_prefs();
        for (auto& c : fs.columns) {
            if (c.id == static_cast<int>(core::ColumnId::FolderSize)) {
                c.visible = true;
                c.width = 145;
            }
        }
        std::swap(fs.columns[0], fs.columns[1]);
        const core::Settings fs2 = core::settings_parse(core::settings_serialize(fs));
        bool fs_rt = fs2.columns.size() == fs.columns.size();
        for (size_t i = 0; fs_rt && i < fs2.columns.size(); ++i)
            fs_rt = fs2.columns[i].id == fs.columns[i].id && fs2.columns[i].width == fs.columns[i].width &&
                    fs2.columns[i].visible == fs.columns[i].visible;
        const bool fs_vis = std::any_of(fs2.columns.begin(), fs2.columns.end(), [](const core::ColumnPref& c) {
            return c.id == static_cast<int>(core::ColumnId::FolderSize) && c.visible && c.width == 145;
        });
        check(fs_rt && fs_vis, "folder_size.persist");
        // Canonical grouped column order: Folder size right after Size; More columns lists it
        // first; legacy settings with Folder size stuck at the end migrate after Size.
        auto col_index = [](const std::vector<core::ColumnPref>& cols, core::ColumnId id) {
            for (size_t i = 0; i < cols.size(); ++i)
                if (cols[i].id == static_cast<int>(id))
                    return static_cast<int>(i);
            return -1;
        };
        const auto defs2 = core::default_column_prefs();
        const int i_size = col_index(defs2, core::ColumnId::Size);
        const int i_fs = col_index(defs2, core::ColumnId::FolderSize);
        bool defaults_ok = i_fs == i_size + 1 &&
                           defs2[static_cast<size_t>(i_fs + 1)].id ==
                               static_cast<int>(core::ColumnId::DateCreated) &&
                           defs2[0].id == static_cast<int>(core::ColumnId::Name) &&
                           !defs2[static_cast<size_t>(i_fs)].visible;
        const auto extra = core::extra_column_order();
        defaults_ok = defaults_ok && extra.size() == 4 && extra[0] == core::ColumnId::FolderSize &&
                      extra[1] == core::ColumnId::FolderPath &&
                      extra[2] == core::ColumnId::FileExtension &&
                      extra[3] == core::ColumnId::Attributes;
        check(defaults_ok, "folder_size.canonical_defaults_order");
        core::Settings legacy_cols;
        legacy_cols.columns.clear();
        for (int id = 0; id < static_cast<int>(core::ColumnId::Count); ++id) {
            core::ColumnPref p;
            p.id = id;
            p.width = core::column_default_width(static_cast<core::ColumnId>(id));
            p.visible = id == 3 || id == 12;
            legacy_cols.columns.push_back(p);
        }
        core::settings_clamp(legacy_cols);
        const int mig_size = col_index(legacy_cols.columns, core::ColumnId::Size);
        const int mig_fs = col_index(legacy_cols.columns, core::ColumnId::FolderSize);
        check(mig_fs == mig_size + 1 && mig_fs >= 0 &&
                  legacy_cols.columns[static_cast<size_t>(mig_fs)].visible,
              "folder_size.legacy_migration");
        // A user-customized order that is not the legacy default is preserved.
        core::Settings custom_cols;
        custom_cols.columns = defs2;
        std::swap(custom_cols.columns[0], custom_cols.columns[1]);
        custom_cols.columns.erase(
            std::remove_if(custom_cols.columns.begin(), custom_cols.columns.end(),
                           [](const core::ColumnPref& x) {
                               return x.id == static_cast<int>(core::ColumnId::FolderSize);
                           }),
            custom_cols.columns.end());
        core::ColumnPref fpref;
        fpref.id = static_cast<int>(core::ColumnId::FolderSize);
        fpref.width = 120;
        fpref.visible = false;
        custom_cols.columns.push_back(fpref);
        const std::vector<core::ColumnPref> before_custom = custom_cols.columns;
        core::settings_clamp(custom_cols);
        check(custom_cols.columns.size() == before_custom.size() &&
                  custom_cols.columns[0].id == before_custom[0].id &&
                  custom_cols.columns.back().id == static_cast<int>(core::ColumnId::FolderSize),
              "folder_size.custom_order_preserved");
        core::FileEntry a, b, c, file;
        a.name = L"Alpha"; a.is_dir = true;
        b.name = L"Beta"; b.is_dir = true;
        c.name = L"Gamma"; c.is_dir = true;
        file.name = L"File.txt"; file.is_dir = false;
        const std::vector<core::FileEntry> list = { a, b, c, file };
        const auto resolve = [](const core::FileEntry& e, uint64_t& bytes) {
            if (e.name == L"Beta") { bytes = 200; return true; }
            if (e.name == L"Gamma") { bytes = 50; return true; }
            return false;
        };
        const auto asc = core::arrange_entries(list, core::SortField::FolderSize,
                                               core::SortDirection::Ascending, core::GroupField::None,
                                               false, 0, resolve);
        const auto desc = core::arrange_entries(list, core::SortField::FolderSize,
                                                core::SortDirection::Descending, core::GroupField::None,
                                                false, 0, resolve);
        auto names_of = [&](const core::Arrangement& ar) {
            std::vector<std::wstring> out;
            for (const auto& it : ar.items)
                out.push_back(list[static_cast<size_t>(it.index)].name);
            return out;
        };
        const auto an = names_of(asc);
        const auto dn = names_of(desc);
        check(an.size() == 4 && an[0] == L"Gamma" && an[1] == L"Beta" && an[2] == L"Alpha" &&
                  an[3] == L"File.txt",
              "folder_size.sort_asc_unknown_last");
        check(dn.size() == 4 && dn[0] == L"Beta" && dn[1] == L"Gamma" && dn[2] == L"Alpha" &&
                  dn[3] == L"File.txt",
              "folder_size.sort_desc_unknown_last");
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
    {
        std::wstring pasted;
        check(fake.get_clipboard_text(pasted) && pasted == L"C:\\Users\\Alex\\Documents",
              "fake.clipboard_get_text");
        fake.set_clipboard_files({ L"C:\\Users\\Alex\\Documents\\Welcome.txt" }, false);
        check(!fake.get_clipboard_text(pasted), "fake.clipboard_files_shadow_no_text");
        fake.set_clipboard_text(L"D:\\Reports");
        std::vector<std::wstring> no_files;
        bool no_cut = false;
        check(fake.get_clipboard_text(pasted) && pasted == L"D:\\Reports" &&
                  !fake.get_clipboard_files(no_files, no_cut),
              "fake.clipboard_text_replaces_files");
        // FakePlatform folder-size seam: pending request, value completion and cancel.
        fake.set_folder_size(L"C:\\Users\\Alex\\Pictures", 123456);
        std::wstring last_path;
        uint64_t last_bytes = 0;
        bool last_ok = false;
        int completed = 0;
        auto tok = fake.request_folder_size(L"C:\\Users\\Alex\\Pictures",
                                            [&](core::FolderSizeResult r) {
                                                last_path = r.path;
                                                last_bytes = r.bytes;
                                                last_ok = r.ok;
                                                ++completed;
                                            });
        check(tok && fake.pending_folder_size_count() == 1 && fake.folder_size_requests == 1,
              "fake.folder_size_pending");
        fake.complete_pending_folder_sizes();
        check(completed == 1 && last_ok && last_bytes == 123456 &&
                  last_path == L"C:\\Users\\Alex\\Pictures",
              "fake.folder_size_complete");
        bool cancelled = false;
        auto tok2 = fake.request_folder_size(L"C:\\Users\\Alex\\Documents",
                                             [&](core::FolderSizeResult r) { cancelled = r.cancelled; });
        fake.cancel_folder_size(tok2);
        fake.complete_pending_folder_sizes();
        check(fake.folder_size_cancels == 1 && cancelled, "fake.folder_size_cancel");
        fake.explorer_pinned_folders = { L"C:\\Users\\Alex\\Documents" };
        check(fake.read_explorer_pinned_folders().size() == 1, "fake.explorer_pinned_folders");
        fake.explorer_pinned_folders.clear();
    }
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
    check(core::parse_explorer_cli_flag(L"--no-taskbar-pin", flags) && flags.no_taskbar,
          "cli.no_taskbar_flag");
    check(!core::parse_explorer_cli_flag(L"--path", flags), "cli.unknown_flag");

    tests::FakePlatform fake;
    fake.seed_standard();
    const auto on = core::run_explorer_integration(fake, true);
    check(on.exit_code == core::kExplorerCliOk && !on.error && fake.shell_folder_verb_registered() &&
              fake.shell_default_manager() && fake.taskbar_integration &&
              !fake.ops_log.empty() && fake.ops_log.back() == L"taskbar_integration:1",
          "cli.on_enables");
    check(on.message.find(L"default file manager") != std::wstring::npos, "cli.on_message");
    const auto on2 = core::run_explorer_integration(fake, true);
    check(on2.exit_code == core::kExplorerCliOk && fake.shell_folder_verb_registered() &&
              fake.shell_default_manager() && fake.taskbar_integration,
          "cli.on_idempotent");
    const auto off_verb = core::run_explorer_integration(fake, true, true, 0);
    check(off_verb.exit_code == core::kExplorerCliOk && !fake.shell_folder_verb_registered() &&
              fake.shell_default_manager(),
          "cli.folder_verb_off");
    const auto keep_off = core::run_explorer_integration(fake, true);
    check(keep_off.exit_code == core::kExplorerCliOk && !fake.shell_folder_verb_registered() &&
              fake.shell_default_manager(),
          "cli.folder_verb_preserved");
    const auto off = core::run_explorer_integration(fake, false);
    check(off.exit_code == core::kExplorerCliOk && !off.error && !fake.shell_folder_verb_registered() &&
              !fake.shell_default_manager() && !fake.taskbar_integration &&
              !fake.ops_log.empty() && fake.ops_log.back() == L"taskbar_integration:0",
          "cli.off_disables");
    check(off.message.find(L"Windows Explorer") != std::wstring::npos, "cli.off_message");
    const auto off2 = core::run_explorer_integration(fake, false);
    check(off2.exit_code == core::kExplorerCliOk && !fake.shell_folder_verb_registered() &&
              !fake.shell_default_manager() && !fake.taskbar_integration,
          "cli.off_idempotent");
    // Windows 11 refuses new programmatic pins: folder default succeeds, exit 0, message carries
    // the exact manual pin fallback instead of silently pretending the taskbar changed.
    fake.fail_taskbar = true;
    const auto manual = core::run_explorer_integration(fake, true);
    check(manual.exit_code == core::kExplorerCliOk && !manual.error && fake.shell_default_manager() &&
              !fake.taskbar_integration && manual.message.find(L"Pin to taskbar") != std::wstring::npos,
          "cli.taskbar_manual_fallback");
    fake.fail_taskbar = false;
    core::run_explorer_integration(fake, false);
    // --no-taskbar-pin (setup --no-taskbar): only the folder default changes.
    const auto no_tb = core::run_explorer_integration(fake, true, false);
    check(no_tb.exit_code == core::kExplorerCliOk && fake.shell_default_manager() &&
              !fake.taskbar_integration,
          "cli.no_taskbar_pin");
    core::run_explorer_integration(fake, false, false);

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
        if (std::wstring(specs[i].file_name) == L"LightExplorer.lnk" &&
            std::wstring(specs[i].args) == L"--new-window")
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
    check(core::resolve_ui_dpi(120, 1920, 1032, 1220, 780) == 115, "uiscale.1080p_125pct_fit");
    check(core::resolve_ui_dpi(144, 2560, 1380, 1220, 780) == 144, "uiscale.1440p_150pct");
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

void test_shell_menu_protocol()
{
    // Helper-process context-menu transport: requests and the bounded entry tree (submenus,
    // flags, icons) round-trip losslessly; malformed payloads are rejected fail-closed.
    core::ShellMenuRequest enum_req;
    enum_req.type = core::ShellMenuRequestType::Enumerate;
    enum_req.owner_hwnd = 0x1234ABCDULL;
    enum_req.folder_path = L"F:\\SoulseekQt\\complete";
    enum_req.paths = { L"F:\\SoulseekQt\\complete\\a.flac", L"F:\\SoulseekQt\\complete\\b.mp3" };
    core::ShellMenuRequest enum_back;
    const auto enum_bytes = core::encode_shell_menu_request(enum_req);
    const bool enum_ok = core::decode_shell_menu_request(
        enum_bytes.data(), enum_bytes.size(), enum_back);
    core::ShellMenuRequest invoke_req;
    invoke_req.type = core::ShellMenuRequestType::Invoke;
    invoke_req.command_id = 42;
    const auto invoke_bytes = core::encode_shell_menu_request(invoke_req);
    core::ShellMenuRequest invoke_back;
    check(enum_ok && enum_back.type == core::ShellMenuRequestType::Enumerate &&
              enum_back.owner_hwnd == 0x1234ABCDULL &&
              enum_back.folder_path == enum_req.folder_path && enum_back.paths == enum_req.paths &&
              core::decode_shell_menu_request(invoke_bytes.data(), invoke_bytes.size(), invoke_back) &&
              invoke_back.type == core::ShellMenuRequestType::Invoke && invoke_back.command_id == 42,
          "shellmenu.request_roundtrip");
    core::ShellMenuRequest submenu_req;
    submenu_req.type = core::ShellMenuRequestType::EnumerateSubmenu;
    submenu_req.submenu_path = { 5, 2 };
    const auto submenu_bytes = core::encode_shell_menu_request(submenu_req);
    core::ShellMenuRequest submenu_back;
    check(core::decode_shell_menu_request(submenu_bytes.data(), submenu_bytes.size(), submenu_back) &&
              submenu_back.type == core::ShellMenuRequestType::EnumerateSubmenu &&
              submenu_back.submenu_path == submenu_req.submenu_path,
          "shellmenu.submenu_request_roundtrip");
    const uint8_t bad_type[] = { 99 };
    core::ShellMenuRequest bad_req;
    check(!core::decode_shell_menu_request(bad_type, sizeof(bad_type), bad_req),
          "shellmenu.request_bad_type");

    core::ShellMenuEntry open;
    open.label = L"Open";
    open.shortcut = L"Enter";
    open.command_id = 7;
    open.menu_index = 5;
    open.icon_w = 2;
    open.icon_h = 1;
    open.icon_bgra = { 0xFF112233u, 0x80445566u };
    core::ShellMenuEntry sep;
    sep.separator = true;
    core::ShellMenuEntry sub;
    sub.label = L"Open with";
    sub.enabled = false;
    sub.checked = true;
    sub.radio = true;
    sub.has_submenu = true;
    sub.menu_index = 2;
    core::ShellMenuEntry child;
    child.label = L"Notepad";
    child.command_id = 11;
    sub.submenu = { child };
    const std::vector<core::ShellMenuEntry> entries = { open, sep, sub };
    const auto enc = core::encode_shell_menu_entries(true, entries);
    bool ok = false;
    std::vector<core::ShellMenuEntry> back;
    const bool entries_ok = core::decode_shell_menu_entries(enc.data(), enc.size(), ok, back);
    check(entries_ok && ok && back.size() == 3 && back[0].label == L"Open" &&
              back[0].shortcut == L"Enter" && back[0].command_id == 7 && back[0].menu_index == 5 &&
              back[0].icon_w == 2 && back[0].icon_h == 1 && back[0].icon_bgra == open.icon_bgra &&
              back[1].separator && back[2].label == L"Open with" && !back[2].enabled &&
              back[2].checked && back[2].radio && back[2].has_submenu && back[2].menu_index == 2 &&
              back[2].submenu.size() == 1 && back[2].submenu[0].label == L"Notepad" &&
              back[2].submenu[0].command_id == 11,
          "shellmenu.entries_roundtrip");
    std::vector<uint8_t> trailing = enc;
    trailing.push_back(0);
    bool fail_ok = true;
    std::vector<core::ShellMenuEntry> fail_entries;
    check(!core::decode_shell_menu_entries(trailing.data(), trailing.size(), fail_ok, fail_entries) &&
              !core::decode_shell_menu_entries(enc.data(), enc.size() - 1, fail_ok, fail_entries),
          "shellmenu.entries_reject_truncated_trailing");
    // Icon pixel count must match w*h (rejects corrupt/hostile payloads before allocation).
    std::vector<uint8_t> bad_icon = enc;
    // bytes before first entry's pixels field: ok(1) + count(4) + flags(1) + command(4) +
    // menu_index(4) + label-len(4)+"Open"(8) + shortcut-len(4)+"Enter"(10) + icon_w(4)+icon_h(4).
    const size_t pixel_count_off = 1 + 4 + 1 + 4 + 4 + 4 + 8 + 4 + 10 + 4 + 4;
    bad_icon[pixel_count_off] = 3;
    check(!core::decode_shell_menu_entries(bad_icon.data(), bad_icon.size(), fail_ok, fail_entries) &&
              !core::decode_shell_menu_invoke_reply(bad_type, sizeof(bad_type), fail_ok),
          "shellmenu.entries_reject_bad_icon");
}

void test_file_change()
{
    using core::FileChangeKind;
    const std::wstring folder = L"C:\\Users\\Alex\\Music";
    check(core::file_change_affects_folder(FileChangeKind::Delete, L"C:\\Users\\Alex\\Music\\a.mp3", L"", folder),
          "filechange.delete_parent");
    check(core::file_change_affects_folder(FileChangeKind::Create, L"c:/users/alex/music/b.mp3", L"", folder) &&
              core::file_change_affects_folder(FileChangeKind::UpdateItem,
                                               L"C:\\Users\\Alex\\Music\\sub\\c.mp3", L"", folder) == false,
          "filechange.case_slash_and_subdir");
    check(core::file_change_affects_folder(FileChangeKind::RenameItem, L"C:\\Users\\Alex\\Documents\\x.mp3",
                                           L"C:\\Users\\Alex\\Music\\x.mp3", folder) &&
              core::file_change_affects_folder(FileChangeKind::RenameFolder, L"C:\\Users\\Alex\\Music\\OldName",
                                               L"C:\\Users\\Alex\\NewName", folder),
          "filechange.rename_either_parent");
    check(core::file_change_affects_folder(FileChangeKind::UpdateDir, L"C:\\Users\\Alex\\Music\\", L"", folder) &&
              !core::file_change_affects_folder(FileChangeKind::UpdateDir, L"C:\\Users\\Alex\\Pictures", L"", folder) &&
              !core::file_change_affects_folder(FileChangeKind::Delete, L"C:\\Users\\Alex\\Pictures\\x.mp3", L"", folder) &&
              !core::file_change_affects_folder(FileChangeKind::Delete, L"C:\\Users\\Alex\\Music\\x.mp3", L"", L"::thispc"),
          "filechange.update_dir_and_nonmatch");
    check(core::file_change_affects_folder(FileChangeKind::Mkdir, L"C:\\Users\\Alex\\Music\\New", L"", folder) &&
              core::file_change_affects_folder(FileChangeKind::Rmdir, L"C:\\Users\\Alex\\Music\\Old", L"", folder) &&
              core::file_change_affects_folder(FileChangeKind::Attributes, L"C:\\Users\\Alex\\Music\\a.mp3", L"", folder) &&
              core::file_change_affects_folder(FileChangeKind::Delete, L"C:\\x", L"", L"C:\\"),
          "filechange.mkdir_rmdir_attrs_and_drive_root");
}

void test_memory_trim()
{
    const uint64_t hidden_quiet = core::kIdleTrimHiddenQuietMs;
    const uint64_t visible_quiet = core::kIdleTrimVisibleQuietMs;
    const uint64_t min_interval = core::kIdleTrimMinIntervalMs;
    // Hidden/minimized: trims once 3 s of quiet elapsed, not at 2.999 s.
    check(!core::should_trim_idle(1000 + hidden_quiet - 1, 1000, 0, true, false),
          "trim.hidden_quiet_not_yet");
    check(core::should_trim_idle(1000 + hidden_quiet, 1000, 0, true, false),
          "trim.hidden_quiet_reached");
    // Visible: requires the longer 15 s quiet threshold.
    check(!core::should_trim_idle(1000 + visible_quiet - 1, 1000, 0, false, false),
          "trim.visible_quiet_not_yet");
    check(!core::should_trim_idle(1000 + hidden_quiet + 1000, 1000, 0, false, false),
          "trim.visible_not_hidden_threshold");
    check(core::should_trim_idle(1000 + visible_quiet, 1000, 0, false, false),
          "trim.visible_quiet_reached");
    // Busy (pending async work, dialogs, animations, refresh timers) always blocks.
    check(!core::should_trim_idle(100000, 1000, 0, true, true), "trim.busy_blocks_hidden");
    check(!core::should_trim_idle(100000, 1000, 0, false, true), "trim.busy_blocks_visible");
    // Throttle: consecutive trims are at least 30 s apart even when idle continues.
    const uint64_t last_trim = 100000;
    check(!core::should_trim_idle(last_trim + min_interval - 1, 1000, last_trim, false, false),
          "trim.throttle_not_yet");
    check(core::should_trim_idle(last_trim + min_interval, 1000, last_trim, false, false),
          "trim.throttle_interval_elapsed");
    // Clock going backwards (wrap / adjustment) must never be treated as idle.
    check(!core::should_trim_idle(500, 1000, 0, true, false), "trim.activity_in_future_rejected");
    check(!core::should_trim_idle(200000, 1000, 250000, false, false), "trim.last_trim_in_future_rejected");
}

void test_preview_formats()
{
    auto rd32le = [](const uint8_t* p) {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    };
    // base64 + PDF detection + cache key.
    std::vector<unsigned char> b64out;
    check(core::base64_decode("SGVsbG8=", 8, b64out) && b64out.size() == 5 && b64out[0] == 'H' &&
              b64out[4] == 'o' && !core::base64_decode("!!!", 3, b64out),
          "preview.base64");
    std::vector<unsigned char> pdfhdr = { '%', 'P', 'D', 'F', '-', '1', '.', '7' };
    std::vector<unsigned char> notpdf = { '8', 'B', 'P', 'S' };
    check(core::preview_bytes_are_pdf(pdfhdr) && !core::preview_bytes_are_pdf(notpdf),
          "preview.pdf_header");
    check(core::preview_cache_key(L"C:\\A\\x.png", 7, 99) ==
                  core::preview_cache_key(L"c:\\a\\X.PNG", 7, 99) &&
              core::preview_cache_key(L"C:\\A\\x.png", 7, 99) !=
                  core::preview_cache_key(L"C:\\A\\x.png", 8, 99) &&
              core::preview_cache_key(L"C:\\A\\x.png", 7, 99) !=
                  core::preview_cache_key(L"C:\\A\\x.png", 7, 100),
          "preview.cache_key_path_mtime_size");

    // Hand-built PSD (v1 raw composite 2x2 + resource 1036 JPEG thumbnail).
    const std::vector<unsigned char> jpeg = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00,
                                              0x01, 0x01, 0x00, 0xFF, 0xD9 };
    auto make_resource = [&](uint16_t id, const std::vector<unsigned char>& img, bool legacy_header) {
        std::vector<unsigned char> res;
        auto put32 = [&](std::vector<unsigned char>& v, uint32_t x) {
            v.push_back(static_cast<unsigned char>((x >> 24) & 0xFF));
            v.push_back(static_cast<unsigned char>((x >> 16) & 0xFF));
            v.push_back(static_cast<unsigned char>((x >> 8) & 0xFF));
            v.push_back(static_cast<unsigned char>(x & 0xFF));
        };
        auto put16 = [&](std::vector<unsigned char>& v, uint16_t x) {
            v.push_back(static_cast<unsigned char>((x >> 8) & 0xFF));
            v.push_back(static_cast<unsigned char>(x & 0xFF));
        };
        res.insert(res.end(), { '8', 'B', 'I', 'M' });
        put16(res, id);
        res.push_back(0);
        res.push_back(0);
        std::vector<unsigned char> data;
        put32(data, 1);
        put32(data, 2);
        put32(data, 2);
        put32(data, 8);
        put32(data, 8);
        put32(data, static_cast<uint32_t>(img.size()));
        put16(data, 24);
        put16(data, 1);
        data.insert(data.end(), img.begin(), img.end());
        (void)legacy_header;
        put32(res, static_cast<uint32_t>(data.size()));
        res.insert(res.end(), data.begin(), data.end());
        if (data.size() & 1)
            res.push_back(0);
        return res;
    };
    auto make_psd = [&](uint16_t version, const std::vector<unsigned char>& resource, bool include_composite,
                        bool rle, bool psb_rle4) {
        std::vector<unsigned char> f;
        auto put16 = [&](std::vector<unsigned char>& v, uint16_t x) {
            v.push_back(static_cast<unsigned char>((x >> 8) & 0xFF));
            v.push_back(static_cast<unsigned char>(x & 0xFF));
        };
        auto put32 = [&](std::vector<unsigned char>& v, uint32_t x) {
            v.push_back(static_cast<unsigned char>((x >> 24) & 0xFF));
            v.push_back(static_cast<unsigned char>((x >> 16) & 0xFF));
            v.push_back(static_cast<unsigned char>((x >> 8) & 0xFF));
            v.push_back(static_cast<unsigned char>(x & 0xFF));
        };
        f.insert(f.end(), { '8', 'B', 'P', 'S' });
        put16(f, version);
        f.insert(f.end(), 6, 0);
        put16(f, 3);    // channels
        put32(f, 2);    // height
        put32(f, 2);    // width
        put16(f, 8);    // depth
        put16(f, 3);    // RGB
        put32(f, 0);    // color mode data length (always 4 bytes)
        put32(f, static_cast<uint32_t>(resource.size()));
        f.insert(f.end(), resource.begin(), resource.end());
        if (version == 2) {
            put32(f, 0);
            put32(f, 0);  // layer/mask length 8 bytes PSB
        } else {
            put32(f, 0);
        }
        if (include_composite) {
            // 2x2 pixels: R plane {255,0, 0,255}, G plane {0,255, 0,128}, B plane {0,0, 255,255}.
            const std::vector<unsigned char> planes = { 255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 255 };
            if (!rle) {
                put16(f, 0);
                f.insert(f.end(), planes.begin(), planes.end());
            } else {
                put16(f, 1);
                // Literal rows of 2 bytes -> [1, b0, b1] len 3; 6 rows.
                std::vector<std::vector<unsigned char>> rows;
                for (size_t ch = 0; ch < 3; ++ch)
                    for (size_t y = 0; y < 2; ++y)
                        rows.push_back({ 1, planes[ch * 4 + y * 2], planes[ch * 4 + y * 2 + 1] });
                for (const auto& row : rows) {
                    if (psb_rle4) {
                        put32(f, static_cast<uint32_t>(row.size()));
                    } else {
                        put16(f, static_cast<uint16_t>(row.size()));
                    }
                }
                for (const auto& row : rows)
                    f.insert(f.end(), row.begin(), row.end());
            }
        }
        return f;
    };
    const auto res1036 = make_resource(1036, jpeg, false);
    std::vector<unsigned char> thumb;
    const auto psd = make_psd(1, res1036, true, false, false);
    check(core::extract_psd_thumbnail(psd, thumb) && thumb == jpeg, "preview.psd_thumbnail_1036");
    int cw = 0, ch = 0;
    std::vector<uint32_t> comp;
    check(core::decode_psd_composite(psd, cw, ch, comp) && cw == 2 && ch == 2 && comp.size() == 4 &&
              (comp[0] >> 24) == 255 && ((comp[0] >> 16) & 0xFF) == 255 && (comp[0] & 0xFF) == 0 &&
              ((comp[1] >> 16) & 0xFF) == 0 && ((comp[1] >> 8) & 0xFF) == 255 &&
              ((comp[3] >> 16) & 0xFF) == 255 && ((comp[3] >> 8) & 0xFF) == 128 &&
              (comp[3] & 0xFF) == 255,
          "preview.psd_composite_raw");
    const auto res1033 = make_resource(1033, jpeg, true);
    const auto psd_legacy = make_psd(1, res1033, false, false, false);
    thumb.clear();
    check(core::extract_psd_thumbnail(psd_legacy, thumb) && thumb == jpeg && !core::decode_psd_composite(psd_legacy, cw, ch, comp),
          "preview.psd_thumbnail_1033_legacy");
    const auto psd_rle = make_psd(1, res1036, true, true, false);
    cw = ch = 0;
    comp.clear();
    check(core::decode_psd_composite(psd_rle, cw, ch, comp) && cw == 2 && ch == 2 && comp.size() == 4 &&
              ((comp[1] >> 8) & 0xFF) == 255 && ((comp[3] >> 16) & 0xFF) == 255 &&
              ((comp[3] >> 8) & 0xFF) == 128,
          "preview.psd_composite_rle");
    const auto psb = make_psd(2, res1036, true, true, true);
    // PSB layer length widened to 8 bytes; resource length stays 4 bytes.
    thumb.clear();
    cw = ch = 0;
    comp.clear();
    check(core::extract_psd_thumbnail(psb, thumb) && thumb == jpeg &&
              core::decode_psd_composite(psb, cw, ch, comp) && cw == 2 && ch == 2 && comp.size() == 4,
          "preview.psb_thumbnail_and_rle4_composite");
    // Corrupt/truncated containers never throw or allocate unbounded.
    std::vector<unsigned char> bad = psd;
    bad.resize(bad.size() / 2);
    thumb.clear();
    comp.clear();
    check(!core::extract_psd_thumbnail(bad, thumb) && !core::decode_psd_composite(bad, cw, ch, comp),
          "preview.psd_corrupt_truncated");
    std::vector<unsigned char> huge = psd;
    huge[12] = 0;
    huge[13] = 3;
    huge[14] = 0;
    huge[15] = 0;
    huge[16] = 0;
    huge[17] = 0;
    huge[18] = 0;
    huge[19] = 0;
    huge[20] = 0;
    huge[21] = 0;
    huge[22] = 0;
    huge[23] = 0;
    huge[14] = 0x75;
    huge[15] = 0x30;  // 30000 height
    huge[18] = 0x75;
    huge[19] = 0x30;  // 30000 width
    check(!core::decode_psd_composite(huge, cw, ch, comp), "preview.psd_huge_rejected");

    // DOS EPS binary header TIFF preview and EPSI hex bitmap -> BMP.
    std::vector<unsigned char> eps = { 0xC5, 0xD0, 0xD3, 0xC6 };
    auto put32le = [&](std::vector<unsigned char>& v, uint32_t x) {
        v.push_back(static_cast<unsigned char>(x & 0xFF));
        v.push_back(static_cast<unsigned char>((x >> 8) & 0xFF));
        v.push_back(static_cast<unsigned char>((x >> 16) & 0xFF));
        v.push_back(static_cast<unsigned char>((x >> 24) & 0xFF));
    };
    put32le(eps, 38);  // ps start
    put32le(eps, 0);   // ps len
    put32le(eps, 0);
    put32le(eps, 0);
    put32le(eps, 38);  // tiff start
    const std::vector<unsigned char> tiff = { 'I', 'I', 42, 0, 8, 0, 0, 0 };
    put32le(eps, static_cast<uint32_t>(tiff.size()));
    eps.push_back(0xFF);
    eps.push_back(0xFF);
    eps.insert(eps.end(), 8, 0);  // pad to 38
    eps.insert(eps.end(), tiff.begin(), tiff.end());
    std::vector<unsigned char> out;
    check(core::extract_eps_preview(eps, out) && out == tiff, "preview.eps_dos_tiff");
    eps[22] = 0xFF;
    eps[23] = 0xFF;
    eps[24] = 0xFF;
    eps[25] = 0xFF;
    out.clear();
    check(!core::extract_eps_preview(eps, out), "preview.eps_corrupt_tiff");
    const std::string epsi = "%!PS-Adobe-3.0 EPSF-3.0\n%%BeginPreview: 8 2 1 2\nFF\n0F\n%%EndPreview\n";
    std::vector<unsigned char> epd(epsi.begin(), epsi.end());
    out.clear();
    check(core::extract_eps_preview(epd, out) && out.size() >= 54 && out[0] == 'B' && out[1] == 'M' &&
              rd32le(out.data() + 14) == 40 && rd32le(out.data() + 18) == 8 && rd32le(out.data() + 22) == 2 &&
              out[54] == 0 && out[54 + 24] == 255 && out[54 + 24 + 3] == 255,
          "preview.epsi_hex_to_bmp");
    const std::string epsi_bad = "%%BeginPreview: 8 2 1 2\nFF\n";
    std::vector<unsigned char> epdb(epsi_bad.begin(), epsi_bad.end());
    out.clear();
    check(!core::extract_eps_preview(epdb, out), "preview.epsi_truncated");

    // XMP base64 thumbnail and embedded JPEG fallback.
    const std::string b64 = "data:image/jpeg;base64,/9j/4AAQSkZJRgABAQAAAQABAAD/wAARCAABAAEDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAv/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/9oADAMBAAIQAxAAAAF//8QAFBABAAAAAAAAAAAAAAAAAAAAAP/aAAgBAQABBQJ//8QAFBEBAAAAAAAAAAAAAAAAAAAAAP/aAAgBAwEBPwF//8QAFBEBAAAAAAAAAAAAAAAAAAAAAP/aAAgBAgEBPwF//8QAFBABAAAAAAAAAAAAAAAAAAAAAP/aAAgBAQAGPwJ//8QAFBABAAAAAAAAAAAAAAAAAAAAAP/aAAgBAQABPyF//9oADAMBAAIAAwAAABD/xAAUEQEAAAAAAAAAAAAAAAAAAAAA/9oACAEDAQE/EB//xAAUEQEAAAAAAAAAAAAAAAAAAAAA/9oACAECAQE/EB//xAAUEAEAAAAAAAAAAAAAAAAAAAAA/9oACAEBAAE/EB//2Q==";
    std::vector<unsigned char> xmp(b64.begin(), b64.end());
    out.clear();
    check(core::extract_xmp_thumbnail(xmp, out) && out.size() > 16 && out[0] == 0xFF && out[1] == 0xD8 &&
              out[out.size() - 2] == 0xFF && out[out.size() - 1] == 0xD9,
          "preview.xmp_data_uri_base64");
    std::vector<unsigned char> xmp_bad = { '<', 'x', 'a', 'p', 'G', 'I', 'm', 'g', ':', 'i', 'm', 'a', 'g', 'e', '>',
                                          '!', '!', '!', '<', '/' };
    out.clear();
    check(!core::extract_xmp_thumbnail(xmp_bad, out), "preview.xmp_invalid_base64");
    std::vector<unsigned char> emb = { 0x00, 0x00, 0x00 };
    for (size_t i = 0; i < 100; ++i)
        emb.push_back(static_cast<unsigned char>(i));
    std::vector<unsigned char> long_jpeg = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10 };
    for (size_t i = 0; i < 150; ++i)
        long_jpeg.push_back(static_cast<unsigned char>(i & 0x7F));
    long_jpeg.push_back(0xFF);
    long_jpeg.push_back(0xD9);
    emb.insert(emb.end(), long_jpeg.begin(), long_jpeg.end());
    out.clear();
    check(core::extract_embedded_jpeg(emb, out) && out == long_jpeg, "preview.embedded_jpeg_scan");
    // ID3v2.3 APIC attached picture extraction.
    std::vector<unsigned char> id3 = { 'I', 'D', '3', 3, 0, 0, 0, 0, 0, 0 };
    std::vector<unsigned char> apic_body = { 0, 'i', 'm', 'a', 'g', 'e', '/', 'j', 'p', 'e', 'g', 0, 3, 0 };
    apic_body.insert(apic_body.end(), jpeg.begin(), jpeg.end());
    const uint32_t apic_size = static_cast<uint32_t>(apic_body.size());
    id3.insert(id3.end(), { 'A', 'P', 'I', 'C', static_cast<unsigned char>((apic_size >> 24) & 0xFF),
                            static_cast<unsigned char>((apic_size >> 16) & 0xFF),
                            static_cast<unsigned char>((apic_size >> 8) & 0xFF),
                            static_cast<unsigned char>(apic_size & 0xFF), 0, 0 });
    id3.insert(id3.end(), apic_body.begin(), apic_body.end());
    const size_t tag_len = id3.size() - 10;
    id3[6] = static_cast<unsigned char>((tag_len >> 21) & 0x7F);
    id3[7] = static_cast<unsigned char>((tag_len >> 14) & 0x7F);
    id3[8] = static_cast<unsigned char>((tag_len >> 7) & 0x7F);
    id3[9] = static_cast<unsigned char>(tag_len & 0x7F);
    out.clear();
    check(core::extract_id3_apic(id3, out) && out == jpeg, "preview.id3_apic");
    std::vector<unsigned char> id3_bad = id3;
    id3_bad.resize(12);
    out.clear();
    check(!core::extract_id3_apic(id3_bad, out), "preview.id3_truncated");
    std::vector<unsigned char> tags = { 'I', 'D', '3', 3, 0, 0, 0, 0, 0, 28,
                                        'T', 'I', 'T', '2', 0, 0, 0, 4, 0, 0, 0, 'T', 'i', 't',
                                        'T', 'P', 'E', '1', 0, 0, 0, 4, 0, 0, 0, 'A', 'r', 't' };
    check(core::extract_id3_summary(tags) == L"Tit \u00B7 Art", "preview.id3_summary_tags");
    // Settings persistence for preview_pane_width + clamps.
    core::Settings st;
    st.preview_pane_width = 480;
    const auto parsed = core::settings_parse(core::settings_serialize(st));
    check(parsed.preview_pane_width == 480, "settings.preview_pane_width_roundtrip");
    core::Settings low;
    low.preview_pane_width = 10;
    core::Settings high;
    high.preview_pane_width = 9999;
    check(core::settings_parse(core::settings_serialize(low)).preview_pane_width == 220 &&
              core::settings_parse(core::settings_serialize(high)).preview_pane_width == 640,
          "settings.preview_pane_width_clamps");
}

void test_zip_ooxml()
{
    auto put16 = [](std::vector<uint8_t>& v, uint16_t x) {
        v.push_back(static_cast<uint8_t>(x & 0xFF));
        v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
    };
    auto put32 = [](std::vector<uint8_t>& v, uint32_t x) {
        for (int i = 0; i < 4; ++i)
            v.push_back(static_cast<uint8_t>((x >> (8 * i)) & 0xFF));
    };
    auto put64 = [](std::vector<uint8_t>& v, uint64_t x) {
        for (int i = 0; i < 8; ++i)
            v.push_back(static_cast<uint8_t>((x >> (8 * i)) & 0xFF));
    };
    struct Entry { std::string name; std::vector<uint8_t> data; bool enc = false; bool dir = false; };
    auto make_zip = [&](const std::vector<Entry>& entries, bool zip64 = false) {
        std::vector<uint8_t> body, central;
        for (const Entry& e : entries) {
            const uint32_t off = static_cast<uint32_t>(body.size());
            const uint16_t flags = static_cast<uint16_t>((e.enc ? 1 : 0) | 0x0800);
            put32(body, 0x04034b50); put16(body, 20); put16(body, flags); put16(body, 0); put16(body, 0); put16(body, 0);
            put32(body, 0); put32(body, static_cast<uint32_t>(e.data.size())); put32(body, static_cast<uint32_t>(e.data.size()));
            put16(body, static_cast<uint16_t>(e.name.size())); put16(body, 0);
            body.insert(body.end(), e.name.begin(), e.name.end());
            body.insert(body.end(), e.data.begin(), e.data.end());
            put32(central, 0x02014b50); put16(central, 20); put16(central, 20); put16(central, flags);
            put16(central, 0); put16(central, 0); put16(central, 0); put32(central, 0);
            if (zip64) {
                put32(central, 0xFFFFFFFFu);
                put32(central, 0xFFFFFFFFu);
            } else {
                put32(central, static_cast<uint32_t>(e.data.size()));
                put32(central, static_cast<uint32_t>(e.data.size()));
            }
            put16(central, static_cast<uint16_t>(e.name.size()));
            put16(central, zip64 ? 28 : 0);  // extra: id(2)+size(2)+24 bytes
            put16(central, 0); put16(central, 0); put16(central, 0);
            put32(central, e.dir ? 0x10 : 0);
            put32(central, zip64 ? 0xFFFFFFFFu : off);
            central.insert(central.end(), e.name.begin(), e.name.end());
            if (zip64) {
                put16(central, 0x0001); put16(central, 24);
                put64(central, e.data.size()); put64(central, e.data.size()); put64(central, off);
            }
        }
        const uint32_t cd_off = static_cast<uint32_t>(body.size());
        std::vector<uint8_t> out = body;
        out.insert(out.end(), central.begin(), central.end());
        if (zip64) {
            const uint64_t z64_off = out.size();
            put32(out, 0x06064b50); put64(out, 44); put16(out, 45); put16(out, 45);
            put32(out, 0); put32(out, 0);
            put64(out, entries.size()); put64(out, entries.size());
            put64(out, central.size()); put64(out, cd_off);
            put32(out, 0x07064b50); put32(out, 0); put64(out, z64_off); put32(out, 1);
            put32(out, 0x06054b50); put16(out, 0); put16(out, 0);
            put16(out, 0xFFFF); put16(out, 0xFFFF); put32(out, 0xFFFFFFFFu); put32(out, 0xFFFFFFFFu); put16(out, 0);
        } else {
            put32(out, 0x06054b50); put16(out, 0); put16(out, 0);
            put16(out, static_cast<uint16_t>(entries.size())); put16(out, static_cast<uint16_t>(entries.size()));
            put32(out, static_cast<uint32_t>(central.size())); put32(out, cd_off); put16(out, 0);
        }
        return out;
    };
    const std::vector<uint8_t> hello = { 'h', 'e', 'l', 'l', 'o' };
    const std::vector<uint8_t> defl = { 0xCB, 0x48, 0xCD, 0xC9, 0xC9, 0x07, 0x00 };
    std::vector<unsigned char> out;
    check(core::inflate_raw_deflate(defl.data(), defl.size(), 100, out) && out == hello,
          "zip.inflate_raw_deflate");
    const std::string uname = "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E.txt";
    const auto zip_bytes = make_zip({
        { "folder/", {}, false, true },
        { "secret.txt", { 's', 'e', 'c' }, true, false },
        { "hello.txt", hello, false, false },
        { uname, { 1, 2, 3 }, false, false },
    });
    core::ZipArchive zip;
    check(zip.parse(zip_bytes) && zip.total_entries() == 4 && zip.entries().size() == 4 &&
              zip.entries()[0].is_dir && zip.entries()[1].encrypted &&
              zip.entries()[3].name == uname && !zip.entries_truncated(),
          "zip.central_listing");
    std::vector<unsigned char> data;
    check(zip.extract("hello.txt", data) && data == hello && !zip.extract("secret.txt", data) &&
              !zip.extract("missing.txt", data),
          "zip.extract_stored_encrypted_reject");
    check(core::utf8_to_wstring(uname) == L"\u65E5\u672C\u8A9E.txt", "zip.utf8_names");
    std::vector<uint8_t> bad_zip = zip_bytes;
    bad_zip.resize(bad_zip.size() / 2);
    core::ZipArchive bad;
    check(!bad.parse(bad_zip) && !bad.parse(std::vector<uint8_t>{ 'P', 'K', 3, 4 }), "zip.corrupt_truncated_rejected");
    const auto zip64 = make_zip({ { "z64.txt", hello, false, false } }, true);
    core::ZipArchive z64;
    data.clear();
    check(z64.parse(zip64) && z64.total_entries() == 1 && z64.entries().size() == 1 &&
              z64.entries()[0].name == "z64.txt" && z64.entries()[0].uncomp_size == 5 &&
              z64.extract("z64.txt", data) && data == hello,
          "zip.zip64_eocd_extra");

    // OOXML parsers on in-memory stored ZIP packages.
    const std::string docxml =
        "<w:document><w:body>"
        "<w:p><w:pPr><w:pStyle w:val=\"Heading1\"/></w:pPr><w:r><w:t>Head</w:t></w:r></w:p>"
        "<w:p><w:r><w:t>Body text</w:t></w:r></w:p>"
        "<w:tbl><w:tr><w:tc><w:p><w:r><w:t>Item</w:t></w:r></w:p></w:tc>"
        "<w:tc><w:p><w:r><w:t>Value</w:t></w:r></w:p></w:tc></w:tr>"
        "<w:tr><w:tc><w:p><w:r><w:t>Alpha</w:t></w:r></w:p></w:tc>"
        "<w:tc><w:p><w:r><w:t>10</w:t></w:r></w:p></w:tc></w:tr></w:tbl>"
        "<w:p><w:r><w:t>End &amp; done</w:t></w:r></w:p>"
        "</w:body></w:document>";
    auto doczip_bytes = make_zip({ { "word/document.xml", std::vector<uint8_t>(docxml.begin(), docxml.end()) } });
    core::ZipArchive doczip;
    core::DocxDocument doc;
    check(doczip.parse(doczip_bytes) && core::parse_docx(doczip, doc) && doc.blocks.size() == 4 &&
              doc.blocks[0].type == core::DocxBlock::Type::Heading && doc.blocks[0].heading_level == 1 &&
              doc.blocks[0].text == L"Head" && doc.blocks[1].text == L"Body text" &&
              doc.blocks[2].type == core::DocxBlock::Type::Table && doc.blocks[2].rows.size() == 2 &&
              doc.blocks[2].rows[1][0] == L"Alpha" && doc.blocks[3].text == L"End & done",
          "zip.ooxml_docx_parse");
    const std::string wbxml =
        "<workbook><sheets><sheet name=\"QA\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>";
    const std::string wbrels =
        "<Relationships><Relationship Id=\"rId1\" Target=\"worksheets/sheet1.xml\"/></Relationships>";
    const std::string shxml =
        "<worksheet><cols><col min=\"1\" max=\"1\" width=\"22\"/></cols><sheetData>"
        "<row r=\"1\"><c r=\"A1\" t=\"inlineStr\"><is><t>Item</t></is></c><c r=\"B1\" t=\"s\"><v>0</v></c></row>"
        "<row r=\"2\"><c r=\"A2\" t=\"inlineStr\"><is><t>Alpha</t></is></c><c r=\"B2\"><v>10</v></c></row>"
        "</sheetData></worksheet>";
    const std::string ssxml = "<sst><si><t>Value</t></si></sst>";
    auto xlsx_bytes = make_zip({
        { "xl/workbook.xml", std::vector<uint8_t>(wbxml.begin(), wbxml.end()) },
        { "xl/_rels/workbook.xml.rels", std::vector<uint8_t>(wbrels.begin(), wbrels.end()) },
        { "xl/worksheets/sheet1.xml", std::vector<uint8_t>(shxml.begin(), shxml.end()) },
        { "xl/sharedStrings.xml", std::vector<uint8_t>(ssxml.begin(), ssxml.end()) },
    });
    core::ZipArchive xlsxzip;
    core::SheetData sheet;
    check(xlsxzip.parse(xlsx_bytes) && core::parse_xlsx(xlsxzip, sheet) && sheet.name == L"QA" &&
              sheet.max_row == 2 && sheet.max_col == 2 && sheet.cells[1][1].text == L"Item" &&
              sheet.cells[1][2].text == L"Value" && sheet.cells[2][2].text == L"10" &&
              sheet.col_widths.size() == 2 && sheet.col_widths[0] > 20.0,
          "zip.ooxml_xlsx_parse");
    const std::string presxml =
        "<p:presentation><p:sldIdLst><p:sldId id=\"1\" r:id=\"rId2\"/></p:sldIdLst>"
        "<p:sldSz cx=\"9144000\" cy=\"6858000\"/></p:presentation>";
    const std::string presrels = "<Relationships><Relationship Id=\"rId2\" Target=\"slides/slide1.xml\"/></Relationships>";
    const std::string slxml =
        "<p:sld><p:cSld><p:spTree><p:sp><p:spPr><a:xfrm><a:off x=\"914400\" y=\"914400\"/>"
        "<a:ext cx=\"7315200\" cy=\"1371600\"/></a:xfrm><a:prstGeom prst=\"rect\"/>"
        "<a:solidFill><a:srgbClr val=\"1F4E9C\"/></a:solidFill></p:spPr>"
        "<p:txBody><a:p><a:r><a:rPr sz=\"3600\" b=\"1\"><a:solidFill><a:srgbClr val=\"FFFFFF\"/></a:solidFill>"
        "</a:rPr><a:t>Slide Title</a:t></a:r></a:p></p:txBody></p:sp></p:spTree></p:cSld></p:sld>";
    auto pptx_bytes = make_zip({
        { "ppt/presentation.xml", std::vector<uint8_t>(presxml.begin(), presxml.end()) },
        { "ppt/_rels/presentation.xml.rels", std::vector<uint8_t>(presrels.begin(), presrels.end()) },
        { "ppt/slides/slide1.xml", std::vector<uint8_t>(slxml.begin(), slxml.end()) },
    });
    core::ZipArchive pptxzip;
    core::SlideData slide;
    check(pptxzip.parse(pptx_bytes) && core::parse_pptx(pptxzip, slide) && slide.shapes.size() == 1 &&
              slide.shapes[0].fill_rgb == 0x1F4E9C && slide.shapes[0].text == L"Slide Title" &&
              slide.shapes[0].font_pt == 36.0 && slide.shapes[0].bold && slide.shapes[0].text_rgb == 0xFFFFFF &&
              slide.plain_text == L"Slide Title",
          "zip.ooxml_pptx_parse");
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
    test_shell_menu_protocol();
    test_file_change();
    test_memory_trim();
    test_preview_formats();
    test_zip_ooxml();
    if (g_fails > 0) {
        std::printf("TEST_FAILED %d/%d\n", g_fails, g_checks);
        return 1;
    }
    std::printf("TEST_OK %d checks\n", g_checks);
    return 0;
}
