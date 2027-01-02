#include "fake_platform.h"

#include <algorithm>
#include <cmath>

namespace tests {

namespace {

constexpr uint64_t kBaseTime = 134116992000000000ull;  // 2026-01-01
constexpr uint64_t kHour = 36000000000ull;
constexpr uint64_t kDay = 24ull * kHour;

uint64_t ago_hours(uint64_t hours) { return kBaseTime - hours * kHour; }
uint64_t ago_days(uint64_t days) { return kBaseTime - days * kDay; }

}  // namespace

FakePlatform::FakePlatform() = default;

std::wstring FakePlatform::key(const std::wstring& path)
{
    return core::to_lower(core::normalize_path_lexical(path));
}

void FakePlatform::put_dir(const std::wstring& full_path, uint64_t mtime, bool hidden)
{
    const std::wstring norm = core::normalize_path_lexical(full_path);
    const std::wstring k = key(norm);
    if (tables_.find(k) == tables_.end())
        tables_[k] = {};
    const std::wstring parent = core::parent_path(norm);
    if (parent.empty() || parent == core::kThisPcPath)
        return;
    auto& list = tables_[key(parent)];
    const std::wstring name = core::file_name(norm);
    for (const auto& entry : list)
        if (core::iequals(entry.name, name))
            return;
    core::FileEntry e;
    e.name = name;
    e.path = norm;
    e.is_dir = true;
    e.is_hidden = hidden;
    e.type_name = L"File folder";
    e.mtime = mtime;
    e.ctime = mtime;
    e.attrs = 0x10 | (hidden ? 0x2u : 0u);
    list.push_back(std::move(e));
}

void FakePlatform::put_file(const std::wstring& full_path, uint64_t size, uint64_t mtime,
                            bool hidden, const std::wstring& preview_text, bool system)
{
    const std::wstring norm = core::normalize_path_lexical(full_path);
    const std::wstring parent = core::parent_path(norm);
    auto& list = tables_[key(parent)];
    const std::wstring name = core::file_name(norm);
    for (const auto& entry : list)
        if (core::iequals(entry.name, name))
            return;
    core::FileEntry e;
    e.name = name;
    e.path = norm;
    e.is_dir = false;
    e.is_hidden = hidden;
    e.is_image = core::is_image_file(name);
    e.is_text = core::is_text_file(name);
    if (e.is_image) {
        e.image_w = 1024;
        e.image_h = 1024;
    }
    e.type_name = core::type_name_for(name, false);
    e.size = size;
    e.mtime = mtime;
    e.ctime = mtime;
    e.attrs = 0x80 | (hidden ? 0x2u : 0u) | (system ? 0x4u : 0u);
    list.push_back(std::move(e));
    if (!preview_text.empty())
        text_files_[key(norm)] = preview_text;
}

void FakePlatform::seed_standard()
{
    tables_.clear();
    text_files_.clear();
    drives_.clear();
    ops_log.clear();

    auto add_drive = [&](wchar_t letter, const wchar_t* label, const wchar_t* type, uint64_t total_gb,
                         uint64_t free_gb) {
        core::DriveInfo d;
        d.letter = letter;
        d.root = std::wstring(1, letter) + L":\\";
        d.label = label;
        d.fs = L"NTFS";
        d.type_name = type;
        d.display_name = core::format_drive_name(label, type, letter);
        d.total = total_gb * 1024ull * 1024ull * 1024ull;
        d.free = free_gb * 1024ull * 1024ull * 1024ull;
        d.drive_type = 3;  // DRIVE_FIXED
        drives_.push_back(std::move(d));
    };
    add_drive(L'C', L"Windows", L"Local Disk", 512, 120);
    add_drive(L'D', L"Data", L"Local Disk", 1000, 400);
    add_drive(L'E', L"Games", L"Local Disk", 500, 200);
    add_drive(L'F', L"Backup", L"Local Disk", 2000, 800);

    const std::wstring home = L"C:\\Users\\Alex";
    auto ensure = [&](const std::wstring& path, uint64_t mtime) { put_dir(path, mtime); };
    tables_[key(L"C:\\")] = {};
    tables_[key(L"D:\\")] = {};
    tables_[key(L"E:\\")] = {};
    tables_[key(L"F:\\")] = {};
    ensure(L"C:\\Users", ago_days(40));
    ensure(home, ago_days(20));
    ensure(home + L"\\Desktop", ago_days(12));
    ensure(home + L"\\Downloads", ago_days(2));
    ensure(home + L"\\Documents", ago_days(3));
    ensure(home + L"\\Pictures", ago_days(1));
    ensure(home + L"\\Music", ago_days(9));
    ensure(home + L"\\Videos", ago_days(15));
    ensure(home + L"\\Projects", ago_days(5));

    // C:\ root — 16 visible entries matching the reference folder view, plus one hidden probe.
    struct DirSeed { const wchar_t* name; uint64_t hours_ago; };
    const DirSeed root_dirs[] = {
        { L".cache", 52 }, { L"AMD", 190 }, { L"dev", 8 }, { L"inetpub", 420 },
        { L"LightEQ", 26 }, { L"OneDriveTemp", 71 }, { L"PerfLogs", 310 },
        { L"Program Files", 30 }, { L"Program Files (x86)", 31 }, { L"ProgramData", 29 },
        { L"Temp", 2 }, { L"Users", 4 }, { L"Windows", 6 }, { L"XboxGames", 140 }
    };
    for (const auto& d : root_dirs) {
        const std::wstring full = core::join_path(L"C:\\", d.name);
        put_dir(full, ago_hours(d.hours_ago));
        tables_[key(full)] = {};
    }
    put_file(L"C:\\.GamingRoot", 28, ago_hours(240));
    put_file(L"C:\\DumpStack.log", 253952, ago_hours(5), false,
             L"2026-01-01 09:14:02, Info  [DumpStack] Session started\r\n"
             L"2026-01-01 09:14:03, Info  [DumpStack] Telemetry pipeline ready\r\n"
             L"2026-01-01 09:15:44, Info  [DumpStack] Snapshot buffer flushed\r\n");
    put_file(L"C:\\.hidden-notes.txt", 96, ago_hours(12), true,
             L"Hidden notes are only visible with Hidden items enabled.\r\n");

    // Secondary drives stay small but navigable.
    put_dir(L"D:\\Games", ago_days(3));
    put_dir(L"E:\\SteamLibrary", ago_days(5));
    put_dir(L"F:\\Backups", ago_days(9));

    // User folders.
    put_file(home + L"\\Desktop\\Readme.txt", 420, ago_days(1), false,
             L"LightExplorer desktop fixture.\r\n");
    put_file(home + L"\\Downloads\\Setup.exe", 12ull * 1024 * 1024, ago_hours(9));
    put_file(home + L"\\Downloads\\Archive.zip", 45ull * 1024 * 1024, ago_days(2));
    put_file(home + L"\\Downloads\\Manual.pdf", 3ull * 1024 * 1024, ago_days(4));

    put_file(home + L"\\Documents\\Welcome.txt", 645, ago_hours(3), false,
             L"Welcome to LightExplorer.\r\n\r\n"
             L"This is a native Win32 file manager with Windows 11 styling:\r\n"
             L"tabs, breadcrumbs, command bar, all views, sort and group,\r\n"
             L"preview pane and real file operations.\r\n\r\n"
             L"Keyboard: Ctrl+C/X/V/A, F2, F5, Delete, Ctrl+L, Ctrl+F, Ctrl+T/W.\r\n");
    put_file(home + L"\\Documents\\Project Plan.md", 2048, ago_days(1), false,
             L"# Project Plan\r\n\r\n- [x] Shell chrome\r\n- [x] Views and menus\r\n- [ ] Recursive search\r\n");
    put_file(home + L"\\Documents\\Budget.xlsx", 48213, ago_days(5));
    put_file(home + L"\\Documents\\Notes.txt", 980, ago_hours(8), false,
             L"Shopping list\r\n- Coffee\r\n- Notebook\r\n- USB-C cable\r\n");
    put_file(home + L"\\Documents\\Readme.docx", 26400, ago_days(11));

    // Pictures — 6 images; Beach.jpg is 645 KB to match the status bar reference.
    put_file(home + L"\\Pictures\\Beach.jpg", 645ull * 1024, ago_hours(6));
    put_file(home + L"\\Pictures\\Mountains.jpg", 1840ull * 1024, ago_hours(30));
    put_file(home + L"\\Pictures\\Forest.png", 2458ull * 1024, ago_days(3));
    put_file(home + L"\\Pictures\\City.jpg", 912ull * 1024, ago_days(5));
    put_file(home + L"\\Pictures\\Desert.jpg", 1126ull * 1024, ago_days(8));
    put_file(home + L"\\Pictures\\Lake.jpg", 780ull * 1024, ago_days(12));

    put_file(home + L"\\Music\\Track 01.mp3", 6ull * 1024 * 1024, ago_days(6));
    put_file(home + L"\\Music\\Track 02.mp3", 7ull * 1024 * 1024, ago_days(6));
    put_file(home + L"\\Music\\Track 03.mp3", 5ull * 1024 * 1024, ago_days(6));
    put_file(home + L"\\Videos\\Holiday.mp4", 48ull * 1024 * 1024, ago_days(10));

    put_file(home + L"\\Projects\\main.cpp", 4096, ago_days(2), false,
             L"#include <iostream>\r\nint main() { return 0; }\r\n");
    put_file(home + L"\\Projects\\notes.txt", 128, ago_days(3), false,
             L"Project notes.\r\n");
    put_file(home + L"\\Projects\\build.log", 16384, ago_days(2), false,
             L"build started\r\nbuild ok\r\n");

    // Recycle Bin fixture (read-only fake; restore/permanent delete mutate only this vector).
    recycle_items.clear();
    auto add_recycle = [&](const wchar_t* name, const std::wstring& from, uint64_t size, bool is_dir,
                           uint64_t deleted_hours, uint64_t modified_hours) {
        core::FileEntry e;
        e.name = name;
        e.path = std::wstring(L"::{645FF040-5081-101B-9F08-00AA002F954E}\\$R") + name;
        e.original_location = from;
        e.size = size;
        e.is_dir = is_dir;
        e.type_name = is_dir ? L"File folder" : core::type_name_for(name, false);
        e.deleted_time = ago_hours(deleted_hours);
        e.mtime = ago_hours(modified_hours);
        e.ctime = ago_hours(modified_hours + 24);
        e.attrs = is_dir ? 0x10u : 0x80u;
        recycle_items.push_back(std::move(e));
    };
    add_recycle(L"Notes.txt", L"C:\\Users\\Alex\\Documents", 980, false, 3, 8);
    add_recycle(L"Beach.jpg", L"C:\\Users\\Alex\\Pictures", 645ull * 1024, false, 6, 30);
    add_recycle(L"Old Project", L"C:\\Users\\Alex\\Projects", 0, true, 26, 50);
}

std::wstring FakePlatform::known_folder(core::KnownFolder folder) const
{
    static const wchar_t* const kNames[] = { L"Desktop", L"Downloads", L"Documents",
                                             L"Pictures", L"Music", L"Videos" };
    const int index = static_cast<int>(folder);
    if (index < 0 || index >= 6)
        return home_dir();
    return home_dir() + L"\\" + kNames[index];
}

std::vector<core::FileEntry> FakePlatform::enumerate_dir(const std::wstring& path, bool show_hidden,
                                                         std::wstring& error) const
{
    error.clear();
    if (core::is_recycle_bin_path(path)) {
        std::vector<core::FileEntry> bin;
        bin.reserve(recycle_items.size());
        for (const auto& entry : recycle_items)
            if (show_hidden || !entry.is_hidden)
                bin.push_back(entry);
        return bin;
    }
    const auto it = tables_.find(key(path));
    if (it == tables_.end()) {
        error = L"Path not found";
        return {};
    }
    std::vector<core::FileEntry> out;
    out.reserve(it->second.size());
    for (const auto& entry : it->second) {
        if (!show_hidden && entry.is_hidden)
            continue;
        out.push_back(entry);
    }
    return out;
}

std::shared_ptr<core::CancelToken> FakePlatform::request_enum(uint64_t generation,
                                                               const std::wstring& path,
                                                               bool show_hidden,
                                                               std::function<void(core::EnumResult)> done)
{
    auto token = std::make_shared<core::CancelToken>();
    if (defer_enums) {
        pending_enums.push_back(PendingEnum{ generation, path, show_hidden, std::move(done) });
        return token;
    }
    core::EnumResult result;
    result.generation = generation;
    result.path = path;
    result.entries = enumerate_dir(path, show_hidden, result.error);
    if (token->cancelled.load())
        result.cancelled = true;
    if (done)
        done(std::move(result));
    return token;
}

void FakePlatform::emit_partial_enum(size_t index, const std::vector<std::wstring>& names)
{
    if (index >= pending_enums.size())
        return;
    PendingEnum pe = pending_enums[index];
    core::EnumResult result;
    result.generation = pe.generation;
    result.path = pe.path;
    result.partial = true;
    const auto* list = table(pe.path);
    if (list) {
        for (const auto& want : names) {
            for (const auto& e : *list) {
                if (core::iequals(e.name, want)) {
                    result.entries.push_back(e);
                    break;
                }
            }
        }
    }
    if (pe.done)
        pe.done(std::move(result));
}

void FakePlatform::finish_pending_enum(size_t index)
{
    if (index >= pending_enums.size())
        return;
    PendingEnum pe = pending_enums[index];
    core::EnumResult result;
    result.generation = pe.generation;
    result.path = pe.path;
    result.entries = enumerate_dir(pe.path, pe.show_hidden, result.error);
    if (pe.done)
        pe.done(std::move(result));
}

void FakePlatform::cancel_enum(const std::shared_ptr<core::CancelToken>& token)
{
    if (token)
        token->cancelled.store(true);
}

std::shared_ptr<core::CancelToken> FakePlatform::request_search(const std::wstring& folder,
                                                                const std::wstring& query,
                                                                bool show_hidden, uint64_t generation,
                                                                std::function<void(core::SearchResult)> done)
{
    auto token = std::make_shared<core::CancelToken>();
    search_requests++;
    search_queries.push_back(query);
    core::SearchResult result;
    result.generation = generation;
    result.folder = folder;
    result.query = query;
    result.cache_hit = true;
    // In-memory recursive walk over the fake folder tree (skips hidden unless enabled).
    std::vector<std::pair<std::wstring, size_t>> pending;
    std::vector<std::wstring> dirs{ folder };
    auto table_it = tables_.find(key(folder));
    if (table_it == tables_.end()) {
        result.done = true;
        if (done) done(std::move(result));
        return token;
    }
    std::vector<const std::vector<core::FileEntry>*> stack{ &table_it->second };
    (void)pending;
    (void)dirs;
    std::vector<std::wstring> dir_paths{ folder };
    while (!stack.empty() && !token->cancelled.load()) {
        const auto* list = stack.back();
        const std::wstring base = dir_paths.back();
        stack.pop_back();
        dir_paths.pop_back();
        for (const auto& e : *list) {
            if (!show_hidden && e.is_hidden)
                continue;
            if (core::matches_filter(e, query, false))
                result.entries.push_back(e);
            if (e.is_dir) {
                const auto it = tables_.find(key(e.path));
                if (it != tables_.end()) {
                    stack.push_back(&it->second);
                    dir_paths.push_back(e.path);
                }
            }
        }
        (void)base;
    }
    if (token->cancelled.load()) {
        result.cancelled = true;
        result.entries.clear();
        result.done = true;
    } else {
        result.done = true;
    }
    result.indexed_entries = result.entries.size();
    if (!result.cancelled && done)
        done(std::move(result));
    return token;
}

void FakePlatform::cancel_search(const std::shared_ptr<core::CancelToken>& token)
{
    if (token) {
        if (!token->cancelled.load())
            search_cancels++;
        token->cancelled.store(true);
    }
}

void FakePlatform::invalidate_search_cache(const std::wstring&) {}

void FakePlatform::request_drives(std::function<void(std::vector<core::DriveInfo>)> done)
{
    const std::vector<core::DriveInfo> snapshot = drives_;
    if (done)
        done(snapshot);
}

core::ThumbResult FakePlatform::make_photo(const std::wstring& name, int px)
{
    core::ThumbResult result;
    result.path = name;
    result.size = px;
    if (px <= 0)
        return result;
    const int w = px;
    const int h = std::max(1, px * 3 / 4);
    result.w = w;
    result.h = h;
    result.image_w = 1024;
    result.image_h = 1024;
    result.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h));

    unsigned hash = 2166136261u;
    for (wchar_t ch : name)
        hash = (hash ^ static_cast<unsigned>(ch)) * 16777619u;
    const int variant = static_cast<int>(hash % 5u);
    auto clamp8 = [](double v) { return static_cast<int>(std::lround(std::clamp(v, 0.0, 255.0))); };
    auto pack = [](int r, int g, int b) {
        return 0xFF000000u | (static_cast<uint32_t>(std::clamp(r, 0, 255)) << 16) |
               (static_cast<uint32_t>(std::clamp(g, 0, 255)) << 8) |
               static_cast<uint32_t>(std::clamp(b, 0, 255));
    };

    static const int kTop[5][3] = {
        { 46, 108, 196 }, { 38, 84, 150 }, { 255, 138, 96 }, { 62, 140, 178 }, { 96, 92, 168 }
    };
    static const int kBottom[5][3] = {
        { 152, 204, 240 }, { 238, 182, 128 }, { 255, 214, 150 }, { 196, 232, 224 }, { 244, 170, 192 }
    };
    static const int kHills[5][3] = {
        { 36, 82, 92 }, { 58, 42, 74 }, { 92, 48, 60 }, { 28, 88, 104 }, { 44, 58, 102 }
    };
    static const int kNear[5][3] = {
        { 24, 58, 64 }, { 34, 28, 52 }, { 58, 32, 42 }, { 18, 58, 72 }, { 28, 38, 72 }
    };

    const double horizon = 0.62;
    const double sun_x = 0.24 + 0.52 * static_cast<double>((hash >> 8) % 100u) / 100.0;
    const double sun_y = 0.2 + 0.16 * static_cast<double>((hash >> 16) % 100u) / 100.0;
    const double sun_r = 0.075 + 0.02 * static_cast<double>(variant % 3);
    const double phase = static_cast<double>((hash >> 4) % 628u) / 100.0;

    for (int y = 0; y < h; ++y) {
        const double fy = static_cast<double>(y) / static_cast<double>(h);
        for (int x = 0; x < w; ++x) {
            const double fx = static_cast<double>(x) / static_cast<double>(w);
            int r, g, b;
            if (fy < horizon) {
                const double t = fy / horizon;
                r = clamp8(kTop[variant][0] * (1 - t) + kBottom[variant][0] * t);
                g = clamp8(kTop[variant][1] * (1 - t) + kBottom[variant][1] * t);
                b = clamp8(kTop[variant][2] * (1 - t) + kBottom[variant][2] * t);
                const double dx = (fx - sun_x) * (static_cast<double>(w) / h);
                const double dy = fy - sun_y;
                const double d = std::sqrt(dx * dx + dy * dy);
                if (d < sun_r) {
                    const double glow = 0.55 + 0.45 * (1.0 - d / sun_r);
                    r = clamp8(r * (1 - glow) + 255 * glow);
                    g = clamp8(g * (1 - glow) + 238 * glow);
                    b = clamp8(b * (1 - glow) + 178 * glow);
                } else if (d < sun_r * 2.1) {
                    const double glow = 0.22 * (1.0 - (d - sun_r) / (sun_r * 1.1));
                    r = clamp8(r + 255 * glow);
                    g = clamp8(g + 220 * glow);
                    b = clamp8(b + 140 * glow);
                }
                // Far hills rising toward the horizon.
                const double ridge = 0.52 + 0.045 * std::sin(fx * 9.0 + phase) +
                                     0.03 * std::sin(fx * 21.0 + phase * 2.0);
                if (fy > ridge) {
                    const double shade = 0.85 + 0.15 * (fy - ridge) / (horizon - ridge);
                    r = clamp8(kHills[variant][0] * shade);
                    g = clamp8(kHills[variant][1] * shade);
                    b = clamp8(kHills[variant][2] * shade);
                }
            } else {
                // Water / foreground with soft vertical bands.
                const double t = (fy - horizon) / (1.0 - horizon);
                const double wave = 0.5 + 0.5 * std::sin((fx * 26.0 + phase * 3.0) + fy * 60.0);
                const double band = (std::sin(fy * 90.0 + phase * 5.0) > 0.55) ? 0.12 : 0.0;
                const double mix = 0.28 + 0.22 * t + 0.10 * wave + band;
                r = clamp8(kNear[variant][0] * (1 - mix) + kBottom[variant][0] * mix);
                g = clamp8(kNear[variant][1] * (1 - mix) + kBottom[variant][1] * mix);
                b = clamp8(kNear[variant][2] * (1 - mix) + kBottom[variant][2] * mix);
                // Sun reflection column.
                const double refl = std::exp(-std::pow((fx - sun_x) * 5.0, 2.0)) *
                                    (0.28 * (1.0 - t)) * (0.6 + 0.4 * wave);
                r = clamp8(r + 255 * refl);
                g = clamp8(g + 228 * refl);
                b = clamp8(b + 168 * refl);
            }
            result.bgra[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] =
                pack(r, g, b);
        }
    }
    result.ok = true;
    return result;
}

core::ThumbResult FakePlatform::make_folder_preview(const std::wstring& path, int px) const
{
    core::ThumbResult result;
    result.path = path;
    result.size = px;
    result.ok = false;
    if (px <= 0)
        return result;
    const auto it = tables_.find(key(path));
    if (it == tables_.end())
        return result;
    std::vector<std::wstring> images;
    for (const auto& child : it->second) {
        if (!child.is_dir && core::is_image_file(child.name)) {
            images.push_back(child.name);
            if (images.size() >= 4)
                break;
        }
    }
    if (images.empty())
        return result;
    result.w = px;
    result.h = px;
    result.bgra.assign(static_cast<size_t>(px) * static_cast<size_t>(px), 0);
    const int gap = std::max(1, px / 32);
    const int half = std::max(1, (px - gap) / 2);
    const int w2 = std::max(1, px - gap - half);
    const int h2 = std::max(1, px - gap - half);
    for (size_t i = 0; i < images.size(); ++i) {
        const int qx = (i == 1 || i == 3) ? half + gap : 0;
        const int qy = (i >= 2) ? half + gap : 0;
        const int qw = (qx == 0) ? half : w2;
        const int qh = (qy == 0) ? half : h2;
        const core::ThumbResult tile = make_photo(images[i], std::max(qw, qh));
        for (int y = 0; y < qh; ++y) {
            if (qy + y >= px)
                break;
            const int sy = std::min(tile.h - 1, y * tile.h / qh);
            for (int x = 0; x < qw; ++x) {
                if (qx + x >= px)
                    break;
                const int sx = std::min(tile.w - 1, x * tile.w / qw);
                const uint32_t src = tile.bgra[static_cast<size_t>(sy) * tile.w + sx];
                const uint32_t a = src >> 24;
                if (a == 0)
                    continue;
                const uint32_t r = (((src >> 16) & 0xFF) * a + 127) / 255;
                const uint32_t g = (((src >> 8) & 0xFF) * a + 127) / 255;
                const uint32_t b = ((src & 0xFF) * a + 127) / 255;
                result.bgra[static_cast<size_t>(qy + y) * px + (qx + x)] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
    }
    result.ok = true;
    return result;
}

std::shared_ptr<core::CancelToken> FakePlatform::request_thumb(const std::wstring& path, int px,
                                                                std::function<void(core::ThumbResult)> done)
{
    auto token = std::make_shared<core::CancelToken>();
    ++thumb_requests;
    core::ThumbResult result;
    const bool is_dir = tables_.find(key(path)) != tables_.end();
    if (is_dir) {
        result = make_folder_preview(path, px);
    } else if (core::is_image_file(core::file_name(path))) {
        result = make_photo(path, px);
    } else {
        result.path = path;
        result.size = px;
        result.ok = false;
    }
    if (done)
        done(std::move(result));
    return token;
}

const core::IconImage* FakeIconProvider::file_icon(const core::FileEntry& entry, int px)
{
    if (px <= 0)
        return nullptr;
    if (!core::icon_path_based(entry))
        return nullptr;
    const auto it = cache_.find(core::path_icon_cache_key(entry.path, entry.mtime, px));
    return it == cache_.end() ? nullptr : &it->second;
}

const core::IconImage* FakeIconProvider::folder_icon(int px)
{
    if (!folder_icon_enabled || px <= 0)
        return nullptr;
    auto it = folder_icons_.find(px);
    if (it != folder_icons_.end())
        return &it->second;
    core::IconImage img;
    img.w = px;
    img.h = px;
    img.bgra.assign(static_cast<size_t>(px) * static_cast<size_t>(px), 0xFFFFD24Au);
    return &folder_icons_.emplace(px, std::move(img)).first->second;
}

bool FakeIconProvider::request_icon(const core::FileEntry& entry, int px, std::function<void()> done)
{
    if (px <= 0 || !core::icon_path_based(entry))
        return false;
    const std::wstring cache_key = core::path_icon_cache_key(entry.path, entry.mtime, px);
    if (cache_.count(cache_key) || pending_.count(cache_key))
        return false;
    pending_[cache_key] = Pending{ entry.path, px, entry.is_dir, std::move(done) };
    ++request_count;
    return true;
}

void FakeIconProvider::complete_pending()
{
    for (auto& kv : pending_) {
        if (kv.second.is_dir && folder_icon_enabled) {
            if (const core::IconImage* folder = folder_icon(kv.second.px)) {
                cache_[kv.first] = *folder;
                continue;
            }
        }
        core::IconImage img;
        img.w = kv.second.px;
        img.h = kv.second.px;
        img.bgra.assign(static_cast<size_t>(img.w) * static_cast<size_t>(img.h), 0xFF2A6FB0u);
        cache_[kv.first] = std::move(img);
    }
    std::vector<std::function<void()>> callbacks;
    callbacks.reserve(pending_.size());
    for (auto& kv : pending_)
        callbacks.push_back(std::move(kv.second.done));
    pending_.clear();
    for (auto& cb : callbacks)
        if (cb)
            cb();
}

void FakePlatform::cancel_thumb(const std::shared_ptr<core::CancelToken>& token)
{
    if (token)
        token->cancelled.store(true);
}

std::shared_ptr<core::CancelToken> FakePlatform::request_preview(const std::wstring& path, int max_w, int max_h,
                                                                 std::function<void(core::PreviewResult)> done)
{
    auto token = std::make_shared<core::CancelToken>();
    ++preview_requests;
    if (defer_previews) {
        pending_previews_.push_back(PendingPreview{ path, max_w, max_h, token, std::move(done) });
        return token;
    }
    core::PreviewResult result;
    result.path = path;
    result.max_w = max_w;
    result.max_h = max_h;
    const std::wstring name = core::file_name(path);
    const std::wstring ext = core::extension_lower(name);
    if (real_preview_decoder) {
        real_preview_decoder(path, max_w, max_h, result);
    } else if (core::is_text_file(name)) {
        result.kind = core::PreviewKind::Text;
        result.text = load_text_preview(path, 16384);
        result.ok = true;
    } else if (core::is_image_file(name)) {
        const core::ThumbResult th = make_photo(path, 512);
        result.kind = core::PreviewKind::Image;
        result.w = th.w;
        result.h = th.h;
        result.bgra = th.bgra;
        result.ok = true;
    } else if (ext == L".pdf" || ext == L".ai" || ext == L".docx" || ext == L".xlsx" || ext == L".pptx") {
        const bool pdf = ext == L".pdf" || ext == L".ai";
        const double aspect = pdf ? (ext == L".ai" ? 1.5 : 1.5)
                                  : (ext == L".docx" ? (850.0 / 1100.0)
                                                     : (ext == L".xlsx" ? 1.6 : (4.0 / 3.0)));
        const double base_h = 1000.0 / aspect;
        const double scale = std::min(static_cast<double>(max_w) / 1000.0,
                                      static_cast<double>(max_h) / base_h);
        const int w = std::max(1, static_cast<int>(std::lround(1000.0 * scale)));
        const int h = std::max(1, static_cast<int>(std::lround(base_h * scale)));
        result.kind = pdf ? core::PreviewKind::Pdf : core::PreviewKind::Office;
        result.format = ext == L".pdf" ? L"PDF" : ext == L".ai" ? L"AI" : ext == L".docx" ? L"DOCX"
                                      : ext == L".xlsx" ? L"XLSX" : L"PPTX";
        result.w = w;
        result.h = h;
        const uint32_t fill = 0xFF000000u |
                              ((static_cast<uint32_t>((path.size() * 37) % 160u) + 48u) << 16) | (0x90u << 8) | 0x70u;
        result.bgra.assign(static_cast<size_t>(w) * static_cast<size_t>(h), fill);
        result.vector_source = true;
        result.target_w = max_w;
        result.target_h = max_h;
        result.ok = true;
    } else if (ext == L".zip" || ext == L".zipx" || ext == L".cbz") {
        result.kind = core::PreviewKind::Archive;
        result.format = L"ZIP";
        result.archive_total = 3;
        result.archive_files = 2;
        result.archive_dirs = 1;
        result.archive_uncompressed = 4096;
        result.archive_compressed = 2048;
        core::ArchiveEntry dir;
        dir.name = L"folder/";
        dir.is_dir = true;
        core::ArchiveEntry file;
        file.name = L"folder/file.txt";
        file.uncompressed = 2048;
        file.compressed = 1024;
        core::ArchiveEntry other;
        other.name = L"readme.txt";
        other.uncompressed = 2048;
        other.compressed = 1024;
        result.archive_entries = { dir, file, other };
        result.ok = true;
    } else if (core::is_audio_file(name)) {
        result.kind = core::PreviewKind::Audio;
        result.ok = false;
    } else {
        result.kind = core::PreviewKind::Unsupported;
        result.ok = false;
    }
    if (done)
        done(std::move(result));
    return token;
}

void FakePlatform::cancel_preview(const std::shared_ptr<core::CancelToken>& token)
{
    ++preview_cancels;
    if (token)
        token->cancelled.store(true);
}

std::shared_ptr<core::CancelToken> FakePlatform::request_folder_size(
    const std::wstring& path, std::function<void(core::FolderSizeResult)> done)
{
    auto token = std::make_shared<core::CancelToken>();
    ++folder_size_requests;
    if (defer_folder_sizes) {
        pending_folder_sizes_.push_back(PendingFolderSize{ path, token, std::move(done) });
        return token;
    }
    core::FolderSizeResult result;
    result.path = path;
    const std::wstring k = key(path);
    if (std::find(folder_size_failures.begin(), folder_size_failures.end(), k) !=
        folder_size_failures.end()) {
        result.ok = false;
    } else {
        result.bytes = folder_size_values.count(k) ? folder_size_values[k] : 0;
        result.ok = true;
    }
    if (token->cancelled.load()) {
        result.cancelled = true;
        result.ok = false;
    }
    if (done)
        done(std::move(result));
    return token;
}

void FakePlatform::cancel_folder_size(const std::shared_ptr<core::CancelToken>& token)
{
    ++folder_size_cancels;
    if (token)
        token->cancelled.store(true);
}

core::DiskUsageTree FakePlatform::make_default_disk_usage_tree(const std::wstring& root) const
{
    if (next_disk_usage_tree.ok || !next_disk_usage_tree.root_node.children.empty())
        return next_disk_usage_tree;
    using core::FileCategory;
    core::DiskUsageTree t;
    t.root = root;
    t.ok = true;
    const uint64_t GB = 1024ull * 1024ull * 1024ull;
    t.root_node.name = root.size() >= 2 ? root.substr(0, 2) : root;
    t.root_node.path = root;
    core::DiskUsageNode windows;
    windows.name = L"Windows";
    windows.path = root.back() == L'\\' ? root + L"Windows" : root + L"\\Windows";
    windows.size = 32 * GB;
    windows.is_dir = true;
    windows.category = FileCategory::System;
    {
        core::DiskUsageNode win_sxs;
        win_sxs.name = L"WinSxS";
        win_sxs.path = windows.path + L"\\WinSxS";
        win_sxs.size = 11 * GB;
        win_sxs.category = FileCategory::System;
        windows.children.push_back(std::move(win_sxs));
        core::DiskUsageNode sys32;
        sys32.name = L"System32";
        sys32.path = windows.path + L"\\System32";
        sys32.size = 16 * GB;
        sys32.category = FileCategory::System;
        windows.children.push_back(std::move(sys32));
    }
    core::DiskUsageNode users;
    users.name = L"Users";
    users.path = root.back() == L'\\' ? root + L"Users" : root + L"\\Users";
    users.size = 28 * GB;
    users.is_dir = true;
    users.category = FileCategory::Documents;
    {
        auto add_child = [&](const wchar_t* name, uint64_t size, FileCategory cat) {
            core::DiskUsageNode c;
            c.name = name;
            c.path = users.path + L"\\" + name;
            c.size = size;
            c.is_dir = true;
            c.category = cat;
            users.children.push_back(std::move(c));
        };
        add_child(L"Pictures", 9 * GB, FileCategory::Images);
        add_child(L"Music", 6 * GB, FileCategory::Music);
        add_child(L"Videos", 5 * GB, FileCategory::Videos);
        add_child(L"Documents", 4 * GB, FileCategory::Documents);
        add_child(L"Downloads", 3 * GB, FileCategory::Archives);
    }
    core::DiskUsageNode prog_files;
    prog_files.name = L"Program Files";
    prog_files.path = root.back() == L'\\' ? root + L"Program Files" : root + L"\\Program Files";
    prog_files.size = 18 * GB;
    prog_files.is_dir = true;
    prog_files.category = FileCategory::System;
    core::DiskUsageNode backups;
    backups.name = L"Backups";
    backups.path = root.back() == L'\\' ? root + L"Backups" : root + L"\\Backups";
    backups.size = 8 * GB;
    backups.is_dir = true;
    backups.category = FileCategory::DiskImages;
    core::DiskUsageNode games;
    games.name = L"Games";
    games.path = root.back() == L'\\' ? root + L"Games" : root + L"\\Games";
    games.size = 22 * GB;
    games.is_dir = true;
    games.category = FileCategory::Games;
    {
        core::DiskUsageNode g1;
        g1.name = L"Common";
        g1.path = games.path + L"\\Common";
        g1.size = 12 * GB;
        g1.category = FileCategory::Games;
        core::DiskUsageNode g2;
        g2.name = L"Workshop";
        g2.path = games.path + L"\\Workshop";
        g2.size = 10 * GB;
        g2.category = FileCategory::Games;
        games.children.push_back(std::move(g1));
        games.children.push_back(std::move(g2));
    }
    t.root_node.children.push_back(std::move(windows));
    t.root_node.children.push_back(std::move(users));
    t.root_node.children.push_back(std::move(prog_files));
    t.root_node.children.push_back(std::move(backups));
    t.root_node.children.push_back(std::move(games));
    t.root_node.size = 108 * GB;
    t.total_bytes = t.root_node.size;
    t.entries = 1234;
    t.category_bytes = { 50 * GB, 22 * GB, 9 * GB, 6 * GB, 5 * GB, 4 * GB,
                         3 * GB, 8 * GB, 0, 0, 1 * GB };
    t.category_files = { 420, 600, 180, 140, 35, 210, 90, 12, 0, 0, 147 };
    t.top_extensions = {
        { L".pak", 40 * GB, 120, FileCategory::Games },
        { L".dll", 20 * GB, 900, FileCategory::System },
        { L".jpg", 6 * GB, 500, FileCategory::Images },
        { L".mp3", 5 * GB, 300, FileCategory::Music },
        { L".zip", 3 * GB, 40, FileCategory::Archives },
        { L".iso", 8 * GB, 3, FileCategory::DiskImages },
    };
    const std::wstring rroot = root.back() == L'\\' ? root : root + L"\\";
    t.top_files = {
        { rroot + L"Games\\Common\\packed.pak", 18 * GB, FileCategory::Games },
        { rroot + L"Windows\\System32\\shell32.dll", 14 * GB, FileCategory::System },
        { rroot + L"Backups\\image.iso", 8 * GB, FileCategory::DiskImages },
    };
    return t;
}

void FakePlatform::start_disk_usage_scan(const std::wstring& root, uint64_t generation,
                                         std::function<void(uint64_t, uint64_t)> progress,
                                         std::function<void(core::DiskUsageTree)> done)
{
    ++disk_usage_requests;
    last_disk_usage_root = root;
    last_disk_usage_generation = generation;
    if (defer_disk_usage) {
        disk_usage_pending = true;
        pending_disk_usage_progress = std::move(progress);
        pending_disk_usage_done = std::move(done);
        return;
    }
    if (progress)
        progress(1234, 100ull * 1024 * 1024 * 1024);
    if (done)
        done(make_default_disk_usage_tree(root));
}

void FakePlatform::cancel_disk_usage_scan()
{
    ++disk_usage_cancels;
    disk_usage_pending = false;
    pending_disk_usage_progress = nullptr;
    pending_disk_usage_done = nullptr;
}

void FakePlatform::complete_disk_usage_scan()
{
    if (!disk_usage_pending)
        return;
    disk_usage_pending = false;
    auto progress = std::move(pending_disk_usage_progress);
    auto done = std::move(pending_disk_usage_done);
    pending_disk_usage_progress = nullptr;
    pending_disk_usage_done = nullptr;
    if (progress)
        progress(2048, 3ull * 1024 * 1024 * 1024);
    if (done)
        done(make_default_disk_usage_tree(last_disk_usage_root));
}

bool FakePlatform::complete_folder_size(const std::wstring& path)
{
    const std::wstring k = key(path);
    for (auto it = pending_folder_sizes_.begin(); it != pending_folder_sizes_.end(); ++it) {
        if (key(it->path) != k)
            continue;
        PendingFolderSize p = std::move(*it);
        pending_folder_sizes_.erase(it);
        core::FolderSizeResult result;
        result.path = p.path;
        if (std::find(folder_size_failures.begin(), folder_size_failures.end(), k) !=
            folder_size_failures.end()) {
            result.ok = false;
        } else {
            result.bytes = folder_size_values.count(k) ? folder_size_values[k] : 0;
            result.ok = true;
        }
        if (p.token && p.token->cancelled.load()) {
            result.cancelled = true;
            result.ok = false;
        }
        if (p.done)
            p.done(std::move(result));
        return true;
    }
    return false;
}

int FakePlatform::complete_pending_folder_sizes()
{
    std::vector<PendingFolderSize> pending;
    pending.swap(pending_folder_sizes_);
    for (auto& p : pending) {
        core::FolderSizeResult result;
        result.path = p.path;
        const std::wstring k = key(p.path);
        if (std::find(folder_size_failures.begin(), folder_size_failures.end(), k) !=
            folder_size_failures.end()) {
            result.ok = false;
        } else {
            result.bytes = folder_size_values.count(k) ? folder_size_values[k] : 0;
            result.ok = true;
        }
        if (p.token && p.token->cancelled.load()) {
            result.cancelled = true;
            result.ok = false;
        }
        if (p.done)
            p.done(std::move(result));
    }
    return static_cast<int>(pending.size());
}

void FakePlatform::complete_pending_previews()
{
    std::vector<PendingPreview> pending;
    pending.swap(pending_previews_);
    for (auto& p : pending) {
        core::PreviewResult result;
        result.path = p.path;
        result.max_w = p.max_w;
        result.max_h = p.max_h;
        const std::wstring name = core::file_name(p.path);
        const std::wstring ext = core::extension_lower(name);
        if (p.token && p.token->cancelled.load()) {
            result.cancelled = true;
            result.ok = false;
        } else if (core::is_image_file(name)) {
            const core::ThumbResult th = make_photo(p.path, 512);
            result.kind = core::PreviewKind::Image;
            result.w = th.w;
            result.h = th.h;
            result.bgra = th.bgra;
            result.ok = true;
        } else if (core::is_text_file(name)) {
            result.kind = core::PreviewKind::Text;
            result.text = load_text_preview(p.path, 16384);
            result.ok = true;
        } else if (ext == L".pdf" || ext == L".docx" || ext == L".xlsx" || ext == L".pptx") {
            const double aspect = ext == L".docx" ? (850.0 / 1100.0) : (ext == L".xlsx" ? 1.6 : (ext == L".pptx" ? 4.0 / 3.0 : 1.5));
            const double base_h = 1000.0 / aspect;
            const double scale = std::min(static_cast<double>(p.max_w) / 1000.0,
                                          static_cast<double>(p.max_h) / base_h);
            const int w = std::max(1, static_cast<int>(std::lround(1000.0 * scale)));
            const int h = std::max(1, static_cast<int>(std::lround(base_h * scale)));
            result.kind = ext == L".pdf" ? core::PreviewKind::Pdf : core::PreviewKind::Office;
            result.w = w;
            result.h = h;
            result.bgra.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0xFF4C8CC8u);
            result.vector_source = true;
            result.target_w = p.max_w;
            result.target_h = p.max_h;
            result.ok = true;
        }
        if (p.done)
            p.done(std::move(result));
    }
}

std::wstring FakePlatform::load_text_preview(const std::wstring& path, size_t max_bytes)
{
    const auto it = text_files_.find(key(path));
    if (it == text_files_.end())
        return std::wstring();
    std::wstring text = it->second;
    if (text.size() > max_bytes)
        text.resize(max_bytes);
    return text;
}

bool FakePlatform::dir_exists(const std::wstring& path) const
{
    return tables_.find(key(path)) != tables_.end();
}

bool FakePlatform::file_exists(const std::wstring& path) const
{
    const std::wstring norm = core::normalize_path_lexical(path);
    const std::wstring parent = core::parent_path(norm);
    const auto it = tables_.find(key(parent));
    if (it == tables_.end())
        return false;
    const std::wstring name = core::file_name(norm);
    for (const auto& entry : it->second)
        if (!entry.is_dir && core::iequals(entry.name, name))
            return true;
    return false;
}

const std::vector<core::FileEntry>* FakePlatform::table(const std::wstring& dir) const
{
    const auto it = tables_.find(key(dir));
    return it == tables_.end() ? nullptr : &it->second;
}

std::vector<std::wstring> FakePlatform::names_in(const std::wstring& dir) const
{
    std::vector<std::wstring> names;
    const auto it = tables_.find(key(dir));
    if (it == tables_.end())
        return names;
    for (const auto& entry : it->second)
        names.push_back(entry.name);
    return names;
}

core::FileEntry* FakePlatform::find_entry(const std::wstring& path, std::wstring* parent_key)
{
    const std::wstring norm = core::normalize_path_lexical(path);
    const std::wstring parent = core::parent_path(norm);
    if (parent.empty())
        return nullptr;
    if (parent_key)
        *parent_key = key(parent);
    auto it = tables_.find(key(parent));
    if (it == tables_.end())
        return nullptr;
    for (auto& entry : it->second)
        if (core::iequals(entry.name, core::file_name(norm)))
            return &entry;
    return nullptr;
}

core::OpResult FakePlatform::create_folder(const std::wstring& dir, const std::wstring& name)
{
    ops_log.push_back(L"create_folder:" + core::join_path(dir, name));
    core::OpResult result;
    if (core::is_this_pc(dir)) {
        result.error = L"Cannot create items here";
        return result;
    }
    if (tables_.find(key(dir)) == tables_.end()) {
        result.error = L"Destination folder does not exist";
        return result;
    }
    for (const auto& existing : tables_[key(dir)]) {
        if (core::iequals(existing.name, name)) {
            result.error = L"An item named that already exists";
            return result;
        }
    }
    const std::wstring full = core::join_path(dir, name);
    core::FileEntry e;
    e.name = name;
    e.path = full;
    e.is_dir = true;
    e.type_name = L"File folder";
    e.mtime = kBaseTime;
    e.ctime = kBaseTime;
    e.attrs = 0x10;
    tables_[key(dir)].push_back(e);
    tables_[key(full)] = {};
    result.ok = true;
    result.path = full;
    return result;
}

core::OpResult FakePlatform::create_text_file(const std::wstring& dir, const std::wstring& name)
{
    ops_log.push_back(L"create_text:" + core::join_path(dir, name));
    core::OpResult result;
    if (tables_.find(key(dir)) == tables_.end()) {
        result.error = L"Destination folder does not exist";
        return result;
    }
    const std::wstring full = core::join_path(dir, name);
    put_file(full, 0, kBaseTime, false, std::wstring());
    result.ok = true;
    result.path = full;
    return result;
}

core::OpResult FakePlatform::create_bitmap_file(const std::wstring& dir, const std::wstring& name)
{
    ops_log.push_back(L"create_bitmap:" + core::join_path(dir, name));
    core::OpResult result;
    if (tables_.find(key(dir)) == tables_.end()) {
        result.error = L"Destination folder does not exist";
        return result;
    }
    const std::wstring full = core::join_path(dir, name);
    put_file(full, 16438, kBaseTime);
    result.ok = true;
    result.path = full;
    return result;
}

core::OpResult FakePlatform::create_shortcut(const std::wstring& dir, const std::wstring& target,
                                             const std::wstring& name)
{
    ops_log.push_back(L"create_shortcut:" + core::join_path(dir, name) + L"->" + target);
    core::OpResult result;
    if (tables_.find(key(dir)) == tables_.end()) {
        result.error = L"Destination folder does not exist";
        return result;
    }
    const std::wstring full = core::join_path(dir, name);
    put_file(full, 1024, kBaseTime);
    result.ok = true;
    result.path = full;
    return result;
}

core::OpResult FakePlatform::create_zip_file(const std::wstring& dir, const std::wstring& name)
{
    ops_log.push_back(L"create_zip:" + core::join_path(dir, name));
    core::OpResult result;
    if (tables_.find(key(dir)) == tables_.end()) {
        result.error = L"Destination folder does not exist";
        return result;
    }
    const std::wstring full = core::join_path(dir, name);
    put_file(full, 22, kBaseTime);
    result.ok = true;
    result.path = full;
    return result;
}

core::OpResult FakePlatform::compress_to_zip(const std::vector<std::wstring>& paths,
                                             const std::wstring& dir, const std::wstring& zip_name)
{
    ops_log.push_back(L"compress_zip:" + core::join_path(dir, zip_name));
    core::OpResult result;
    if (paths.empty() || tables_.find(key(dir)) == tables_.end()) {
        result.error = L"Nothing to compress";
        return result;
    }
    const std::wstring full = core::join_path(dir, zip_name);
    put_file(full, 135, kBaseTime);
    result.ok = true;
    result.path = full;
    return result;
}

core::OpResult FakePlatform::extract_archive(const std::wstring& zip_path, const std::wstring& dest_dir)
{
    ops_log.push_back(L"extract_zip:" + zip_path + L"->" + dest_dir);
    core::OpResult result;
    if (fail_extract) {
        result.error = L"Access is denied";
        return result;
    }
    const std::wstring parent = core::parent_path(dest_dir);
    if (tables_.find(key(parent)) == tables_.end()) {
        result.error = L"Destination folder does not exist";
        return result;
    }
    put_dir(dest_dir, kBaseTime);
    result.ok = true;
    result.path = dest_dir;
    return result;
}

core::OpResult FakePlatform::rename_item(const std::wstring& path, const std::wstring& new_name)
{
    ops_log.push_back(L"rename:" + path + L"->" + new_name);
    core::OpResult result;
    std::wstring parent_key;
    core::FileEntry* entry = find_entry(path, &parent_key);
    if (!entry) {
        result.error = L"The item could not be found";
        return result;
    }
    if (new_name.empty() || new_name.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) {
        result.error = L"The file name is not valid";
        return result;
    }
    const std::wstring parent = core::parent_path(path);
    for (const auto& existing : tables_[parent_key]) {
        if (&existing != entry && core::iequals(existing.name, new_name)) {
            result.error = L"An item with that name already exists";
            return result;
        }
    }
    const bool was_dir = entry->is_dir;
    const std::wstring old_norm = core::normalize_path_lexical(path);
    const std::wstring new_path = core::join_path(parent, new_name);
    entry->name = new_name;
    entry->path = new_path;
    entry->is_image = !was_dir && core::is_image_file(new_name);
    entry->is_text = !was_dir && core::is_text_file(new_name);
    entry->type_name = core::type_name_for(new_name, was_dir);
    if (was_dir) {
        auto node = tables_.extract(key(old_norm));
        if (!node.empty()) {
            for (auto& child : node.mapped()) {
                child.path = core::join_path(new_path, child.name);
                if (child.is_dir)
                    tables_[key(child.path)] = {};
            }
            node.key() = key(new_path);
            tables_.insert(std::move(node));
        }
    } else {
        auto text = text_files_.find(key(old_norm));
        if (text != text_files_.end()) {
            const std::wstring value = text->second;
            text_files_.erase(text);
            text_files_[key(new_path)] = value;
        }
    }
    result.ok = true;
    result.path = new_path;
    return result;
}

core::OpResult FakePlatform::delete_items(const std::vector<std::wstring>& paths, bool permanent)
{
    core::OpResult result;
    ++delete_calls;
    if (cancel_next_delete) {
        cancel_next_delete = false;
        ops_log.push_back(std::wstring(permanent ? L"delete_permanent_cancel:" : L"delete_recycle_cancel:") +
                          (paths.empty() ? std::wstring() : paths[0]));
        result.ok = false;
        result.cancelled = true;
        result.error = L"The operation was canceled.";
        return result;
    }
    if (fail_delete) {
        ops_log.push_back(std::wstring(permanent ? L"delete_permanent:" : L"delete_recycle:") +
                          (paths.empty() ? std::wstring() : paths[0]));
        result.error = L"Access is denied";
        return result;
    }
    result.ok = true;
    std::vector<UndoEntry> removed;
    for (const auto& path : paths) {
        ops_log.push_back(std::wstring(permanent ? L"delete_permanent:" : L"delete_recycle:") + path);
        std::wstring parent_key;
        core::FileEntry* entry = find_entry(path, &parent_key);
        if (!entry) {
            result.ok = false;
            result.error = L"The item could not be found";
            continue;
        }
        if (!permanent) {
            UndoEntry ue;
            ue.parent_key = parent_key;
            ue.entry = *entry;
            auto text = text_files_.find(key(path));
            if (text != text_files_.end()) {
                ue.text = text->second;
                ue.has_text = true;
            }
            removed.push_back(std::move(ue));
            // Deterministic recycle-bin mirror: the recycled item becomes a shell Recycle Bin
            // entry (restorable via restore_recycle_items / empty_recycle_bin seams).
            core::FileEntry rec = *entry;
            rec.path = L"::{645FF040-5081-101B-9F08-00AA002F954E}\\$R" + entry->name;
            rec.original_location = core::parent_path(core::normalize_path_lexical(path));
            rec.deleted_time = 134116992000000000ull;
            recycle_items.push_back(std::move(rec));
        }
        const bool was_dir = entry->is_dir;
        auto& list = tables_[parent_key];
        list.erase(std::remove_if(list.begin(), list.end(), [&](const core::FileEntry& e) {
            return core::iequals(e.path, core::normalize_path_lexical(path));
        }), list.end());
        if (was_dir)
            tables_.erase(key(path));
        text_files_.erase(key(path));
        result.path = core::parent_path(path);
    }
    if (result.ok) {
        undo_entries_.clear();
        if (permanent) {
            undo_available = false;
        } else {
            undo_entries_ = std::move(removed);
            undo_available = !undo_entries_.empty();
        }
    }
    return result;
}

core::OpResult FakePlatform::undo_delete()
{
    ops_log.push_back(L"undo_delete");
    core::OpResult result;
    if (!undo_available || undo_entries_.empty()) {
        result.error = L"Nothing to undo.";
        return result;
    }
    for (auto& ue : undo_entries_) {
        tables_[ue.parent_key].push_back(ue.entry);
        if (ue.entry.is_dir)
            tables_[key(ue.entry.path)] = {};
        if (ue.has_text)
            text_files_[key(ue.entry.path)] = ue.text;
        result.path = core::parent_path(ue.entry.path);
    }
    undo_entries_.clear();
    undo_available = false;
    result.ok = true;
    return result;
}

core::OpResult FakePlatform::restore_recycle_items(const std::vector<std::wstring>& item_paths)
{
    core::OpResult result;
    ++recycle_restore_calls;
    if (cancel_next_recycle_confirm) {
        cancel_next_recycle_confirm = false;
        ops_log.push_back(L"recycle_restore_cancel");
        result.cancelled = true;
        result.error = L"The operation was canceled.";
        return result;
    }
    if (fail_recycle) {
        ops_log.push_back(L"recycle_restore_fail");
        result.error = L"Access is denied";
        return result;
    }
    for (const auto& path : item_paths) {
        const auto before = recycle_items.size();
        recycle_items.erase(std::remove_if(recycle_items.begin(), recycle_items.end(),
                                           [&](const core::FileEntry& e) {
                                               return core::iequals(e.path, path);
                                           }),
                            recycle_items.end());
        if (recycle_items.size() != before)
            ops_log.push_back(L"recycle_restore:" + path);
    }
    result.ok = true;
    result.info = std::to_wstring(item_paths.size());
    return result;
}

core::OpResult FakePlatform::delete_recycle_items(const std::vector<std::wstring>& item_paths)
{
    core::OpResult result;
    ++recycle_delete_calls;
    if (cancel_next_recycle_confirm) {
        cancel_next_recycle_confirm = false;
        ops_log.push_back(L"recycle_delete_cancel");
        result.cancelled = true;
        result.error = L"The operation was canceled.";
        return result;
    }
    if (fail_recycle) {
        ops_log.push_back(L"recycle_delete_fail");
        result.error = L"Access is denied";
        return result;
    }
    for (const auto& path : item_paths) {
        const auto before = recycle_items.size();
        recycle_items.erase(std::remove_if(recycle_items.begin(), recycle_items.end(),
                                           [&](const core::FileEntry& e) {
                                               return core::iequals(e.path, path);
                                           }),
                            recycle_items.end());
        if (recycle_items.size() != before)
            ops_log.push_back(L"recycle_delete:" + path);
    }
    result.ok = true;
    return result;
}

core::OpResult FakePlatform::empty_recycle_bin()
{
    core::OpResult result;
    ++recycle_empty_calls;
    if (cancel_next_recycle_confirm) {
        cancel_next_recycle_confirm = false;
        ops_log.push_back(L"recycle_empty_cancel");
        result.cancelled = true;
        result.error = L"The operation was canceled.";
        return result;
    }
    if (fail_recycle) {
        ops_log.push_back(L"recycle_empty_fail");
        result.error = L"Access is denied";
        return result;
    }
    ops_log.push_back(L"recycle_empty");
    recycle_items.clear();
    result.ok = true;
    return result;
}

core::OpResult FakePlatform::copy_items(const std::vector<std::wstring>& paths,
                                        const std::wstring& dest_dir, bool move)
{
    ops_log.push_back(std::wstring(move ? L"move_items:" : L"copy_items:") + dest_dir);
    core::OpResult result;
    if (fail_copy) {
        result.error = L"Access is denied";
        return result;
    }
    if (tables_.find(key(dest_dir)) == tables_.end()) {
        result.error = L"Destination folder does not exist";
        return result;
    }
    auto existing = names_in(dest_dir);
    result.ok = true;
    result.path = dest_dir;
    const std::wstring dest_norm = core::normalize_path_lexical(dest_dir);
    for (const auto& path : paths) {
        std::wstring parent_key;
        core::FileEntry* entry = find_entry(path, &parent_key);
        if (!entry)
            continue;
        const bool same_folder = core::iequals(core::parent_path(path), dest_norm);
        if (same_folder && move)
            continue;  // Cutting and pasting inside the same folder is a no-op.
        const bool source_is_dir = entry->is_dir;
        core::FileEntry copy = *entry;
        // Explorer collision naming: a same-folder copy always gets " - Copy", and a paste
        // into a folder that already has the name is renamed instead of overwritten.
        const std::wstring name = core::unique_copy_name(existing, entry->name, source_is_dir);
        existing.push_back(name);
        copy.name = name;
        copy.path = core::join_path(dest_dir, name);
        tables_[key(dest_dir)].push_back(copy);
        if (copy.is_dir)
            tables_[key(copy.path)] = {};
        if (move) {
            auto& list = tables_[parent_key];
            list.erase(std::remove_if(list.begin(), list.end(), [&](const core::FileEntry& e) {
                return core::iequals(e.path, core::normalize_path_lexical(path));
            }), list.end());
            if (source_is_dir)
                tables_.erase(key(path));
        }
    }
    return result;
}

uint32_t FakePlatform::drag_files_out(const std::vector<std::wstring>& paths, bool allow_move)
{
    ++drag_out_calls;
    drag_out_paths = paths;
    drag_out_allow_move = allow_move;
    ops_log.push_back(L"drag_out:" + std::to_wstring(paths.size()));
    return drag_out_result;
}

uint32_t FakePlatform::drag_files_out_ext(const std::vector<std::wstring>& paths,
                                         uint32_t allowed_effects, bool right_button)
{
    drag_out_allowed_effects = allowed_effects;
    drag_out_right_button = right_button;
    return drag_files_out(paths, (allowed_effects & 2u) != 0);
}

bool FakePlatform::set_clipboard_files(const std::vector<std::wstring>& paths, bool cut)
{
    clipboard = paths;
    clipboard_cut = cut;
    clipboard_text.clear();  // mirror Windows: EmptyClipboard() removes text when files are set
    ++clipboard_seq;
    ops_log.push_back(std::wstring(cut ? L"clipboard_cut:" : L"clipboard_copy:") + std::to_wstring(paths.size()));
    return true;
}

bool FakePlatform::get_clipboard_files(std::vector<std::wstring>& paths, bool& cut)
{
    if (clipboard.empty())
        return false;
    paths = clipboard;
    cut = clipboard_cut;
    return true;
}

bool FakePlatform::set_clipboard_text(const std::wstring& text)
{
    clipboard_text = text;
    clipboard.clear();
    clipboard_cut = false;
    ++clipboard_seq;
    ops_log.push_back(L"clipboard_text:" + text);
    return true;
}

bool FakePlatform::get_clipboard_text(std::wstring& text)
{
    if (clipboard_text.empty())
        return false;
    text = clipboard_text;
    return true;
}

core::OpResult FakePlatform::open_path(const std::wstring& path)
{
    ops_log.push_back(L"open:" + path);
    core::OpResult result;
    if (fail_open) {
        result.error = fail_open_error;
        return result;
    }
    result.ok = true;
    result.path = path;
    return result;
}
void FakePlatform::open_with(const std::wstring& path) { ops_log.push_back(L"open_with:" + path); }
void FakePlatform::show_properties(const std::wstring& path) { ops_log.push_back(L"properties:" + path); }
void FakePlatform::show_in_explorer(const std::wstring& path) { ops_log.push_back(L"explorer:" + path); }
void FakePlatform::open_shell_folder(const std::wstring& shell_uri) { ops_log.push_back(L"shell:" + shell_uri); }
void FakePlatform::open_new_window(const std::wstring& path) { ops_log.push_back(L"new_window:" + path); }
void FakePlatform::open_folder_options() { ops_log.push_back(L"folder_options"); }
void FakePlatform::add_network_location() { ops_log.push_back(L"add_network_location"); }

bool FakePlatform::enumerate_shell_context_menu(const std::vector<std::wstring>& paths,
                                                const std::wstring& folder_path,
                                                std::vector<core::ShellMenuEntry>& out,
                                                bool include_icons)
{
    (void)include_icons;
    std::wstring line = L"shell_menu:" + folder_path + L"|";
    for (size_t i = 0; i < paths.size(); ++i) {
        if (i)
            line += L";";
        line += paths[i];
    }
    ops_log.push_back(line);
    shell_menu_live = false;
    if (!shell_context_menu_enabled || dev_flag || shell_context_menu_entries.empty()) {
        shell_prefetch_cache_valid = false;
        out.clear();
        return false;
    }
    if (shell_prefetch_cache_valid && shell_prefetch_cache_paths == paths &&
        shell_prefetch_cache_folder == folder_path) {
        ++shell_prefetch_hits;
        shell_prefetch_cache_valid = false;
        out = shell_prefetch_cache_entries;
        shell_menu_live = true;
        return true;
    }
    shell_prefetch_cache_valid = false;
    out = shell_context_menu_entries;
    shell_menu_live = true;
    return true;
}

void FakePlatform::prefetch_shell_context_menu(const std::vector<std::wstring>& paths,
                                               const std::wstring& folder_path, int delay_ms,
                                               bool include_icons)
{
    (void)include_icons;
    if (dev_flag)
        return;
    ++shell_prefetch_requests;
    last_shell_prefetch_delay_ms = delay_ms;
    last_shell_prefetch_paths = paths;
    last_shell_prefetch_folder = folder_path;
    if (enable_shell_prefetch_cache && shell_context_menu_enabled &&
        !shell_context_menu_entries.empty()) {
        shell_prefetch_cache_valid = true;
        shell_prefetch_cache_paths = paths;
        shell_prefetch_cache_folder = folder_path;
        shell_prefetch_cache_entries = shell_context_menu_entries;
    } else {
        shell_prefetch_cache_valid = false;
    }
}

void FakePlatform::cancel_pending_shell_context_prefetch()
{
    shell_prefetch_cache_valid = false;
}

void FakePlatform::cancel_shell_context_prefetch()
{
    shell_prefetch_cache_valid = false;
}

bool FakePlatform::enumerate_shell_context_submenu(const std::vector<uint32_t>& path,
                                                    std::vector<core::ShellMenuEntry>& out)
{
    out.clear();
    if (path.empty())
        return false;
    const std::vector<core::ShellMenuEntry>* level = &shell_context_menu_entries;
    for (uint32_t idx : path) {
        if (idx >= level->size())
            return false;
        level = &(*level)[idx].submenu;
    }
    out = *level;
    return !out.empty();
}

bool FakePlatform::invoke_shell_context_menu_command(uint32_t command_id)
{
    shell_context_menu_invoked.push_back(command_id);
    ops_log.push_back(L"shell_menu_cmd:" + std::to_wstring(command_id));
    return true;
}

void FakePlatform::release_shell_context_menu()
{
    if (!shell_menu_live)
        return;
    shell_menu_live = false;
    ++shell_menu_releases;
}

void FakePlatform::open_in_notepad(const std::wstring& path) { ops_log.push_back(L"notepad:" + path); }

void FakePlatform::open_url(const std::wstring& url)
{
    if (dev_flag)
        return;
    ops_log.push_back(L"url:" + url);
}

bool FakePlatform::app_shortcut_present(bool desktop) const
{
    if (dev_flag)
        return false;
    return desktop ? desktop_shortcut : start_menu_shortcut;
}

core::OpResult FakePlatform::set_app_shortcut(bool desktop, bool enable)
{
    ops_log.push_back(std::wstring(L"shortcut:") + (desktop ? L"desktop" : L"startmenu") + L":" +
                      (enable ? L"1" : L"0"));
    core::OpResult result;
    if (dev_flag) {
        result.error = L"Shortcut changes are blocked in the DEV sandbox.";
        return result;
    }
    if (fail_shortcut) {
        result.error = L"Simulated shortcut failure";
        return result;
    }
    if (desktop)
        desktop_shortcut = enable;
    else
        start_menu_shortcut = enable;
    result.ok = true;
    result.path = desktop ? L"C:\\Users\\Alex\\Desktop\\LightExplorer.lnk"
                          : L"C:\\Users\\Alex\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs\\LightExplorer.lnk";
    return result;
}

void FakePlatform::show_error_dialog(const std::wstring& title, const std::wstring& message)
{
    error_dialogs.push_back(title + L"|" + message);
    ops_log.push_back(L"error_dialog:" + title + L"|" + message);
}

void FakePlatform::check_for_updates(std::function<void(core::UpdateCheckResult)> done)
{
    ++update_check_requests;
    pending_update_check = std::move(done);
}

void FakePlatform::download_update(std::function<void(int)> progress,
                                   std::function<void(core::UpdateDownloadResult)> done)
{
    ++update_download_requests;
    update_download_cancelled = false;
    update_progress_cb = std::move(progress);
    pending_update_download = std::move(done);
}

void FakePlatform::cancel_update_download()
{
    ++update_cancel_requests;
    update_download_cancelled = true;
}

void FakePlatform::install_update(std::function<void(core::UpdateInstallResult)> done)
{
    ++update_install_requests;
    pending_update_install = std::move(done);
}

bool FakePlatform::lightlink_publish_state(const std::vector<std::pair<std::string, std::string>>& fields)
{
    if (dev_flag)
        return false;
    lightlink_publishes.push_back(LinkPublish{ fields });
    return true;
}

std::vector<std::string> FakePlatform::lightlink_poll_commands()
{
    ++lightlink_poll_count;
    if (dev_flag)
        return {};
    std::vector<std::string> out;
    out.swap(lightlink_commands);
    return out;
}

void FakePlatform::lightlink_clear_state()
{
    if (!dev_flag)
        lightlink_cleared = true;
}

core::OpResult FakePlatform::run_as_admin(const std::wstring& path)
{
    ops_log.push_back(L"run_as_admin:" + path);
    core::OpResult result;
    if (dev_flag) {
        result.error = L"Blocked in DEV sandbox";
        return result;
    }
    result.ok = true;
    result.path = path;
    return result;
}

core::OpResult FakePlatform::set_as_background(const std::wstring& image_path)
{
    ops_log.push_back(L"background:" + image_path);
    core::OpResult result;
    if (dev_flag) {
        result.error = L"Blocked in DEV sandbox";
        return result;
    }
    result.ok = true;
    result.path = image_path;
    return result;
}

core::OpResult FakePlatform::rotate_image(const std::wstring& image_path, bool left)
{
    ops_log.push_back(std::wstring(left ? L"rotate_left:" : L"rotate_right:") + image_path);
    core::OpResult result;
    result.ok = true;
    result.path = image_path;
    return result;
}

core::OpResult FakePlatform::set_shell_integration(bool folder_verb, bool default_manager)
{
    ops_log.push_back(L"shell_integration:" + std::to_wstring(folder_verb ? 1 : 0) + L":" +
                      std::to_wstring(default_manager ? 1 : 0));
    core::OpResult result;
    if (dev_flag) {
        result.error = L"Blocked in DEV sandbox";
        return result;
    }
    if (fail_integration) {
        result.error = L"Simulated registry failure";
        return result;
    }
    this->folder_verb = folder_verb;
    this->default_manager = default_manager;
    this->integration_active = folder_verb || default_manager;
    result.ok = true;
    return result;
}

core::OpResult FakePlatform::set_taskbar_integration(bool enable)
{
    ops_log.push_back(std::wstring(L"taskbar_integration:") + (enable ? L"1" : L"0"));
    core::OpResult result;
    if (dev_flag) {
        result.error = L"Blocked in DEV sandbox";
        return result;
    }
    if (fail_integration || (enable && fail_taskbar)) {
        result.ok = false;
        result.error = taskbar_manual_message;
        return result;
    }
    this->taskbar_integration = enable;
    if (enable) {
        this->taskbar_manual_needed = false;
        result.ok = true;
    } else {
        result.ok = true;
    }
    return result;
}

void FakePlatform::save_settings(const core::Settings& value)
{
    settings = value;
    have_settings = true;
    ++save_count;
    ops_log.push_back(L"save_settings");
}

}  // namespace tests
