#include "core/model.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <cwchar>
#include <unordered_map>
#include <unordered_set>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace core {

namespace {

uint64_t filetime_now()
{
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER value{};
    value.LowPart = ft.dwLowDateTime;
    value.HighPart = ft.dwHighDateTime;
    return value.QuadPart;
}

namespace {

int natural_compare_range(const wchar_t* a, size_t na, const wchar_t* b, size_t nb)
{
    size_t i = 0;
    size_t j = 0;
    while (i < na && j < nb) {
        const wint_t ca = std::towlower(a[i]);
        const wint_t cb = std::towlower(b[j]);
        if (std::iswdigit(ca) && std::iswdigit(cb)) {
            while (i < na && a[i] == L'0')
                ++i;
            while (j < nb && b[j] == L'0')
                ++j;
            const size_t si = i;
            const size_t sj = j;
            while (i < na && std::iswdigit(a[i]))
                ++i;
            while (j < nb && std::iswdigit(b[j]))
                ++j;
            const size_t la = i - si;
            const size_t lb = j - sj;
            if (la != lb)
                return la < lb ? -1 : 1;
            for (size_t k = 0; k < la; ++k) {
                if (a[si + k] != b[sj + k])
                    return a[si + k] < b[sj + k] ? -1 : 1;
            }
            continue;
        }
        if (ca != cb)
            return ca < cb ? -1 : 1;
        ++i;
        ++j;
    }
    const size_t ra = na - i, rb = nb - j;
    return ra == rb ? 0 : (ra < rb ? -1 : 1);
}

size_t display_len(const std::wstring& name, bool is_dir, bool show_extensions)
{
    if (is_dir || show_extensions)
        return name.size();
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0 || dot + 1 == name.size())
        return name.size();
    return dot;
}

int compare_field(const FileEntry& a, const FileEntry& b, SortField field, bool show_extensions)
{
    switch (field) {
    case SortField::DateModified:
        if (a.mtime != b.mtime)
            return a.mtime < b.mtime ? -1 : 1;
        break;
    case SortField::DateCreated:
        if (a.ctime != b.ctime)
            return a.ctime < b.ctime ? -1 : 1;
        break;
    case SortField::Type: {
        const wchar_t* ta = a.is_dir ? L"File folder" : a.type_name.c_str();
        const size_t la = a.is_dir ? 11 : a.type_name.size();
        const wchar_t* tb = b.is_dir ? L"File folder" : b.type_name.c_str();
        const size_t lb = b.is_dir ? 11 : b.type_name.size();
        const int cmp = natural_compare_range(ta, la, tb, lb);
        if (cmp != 0)
            return cmp;
        break;
    }
    case SortField::Size:
        if (a.size != b.size)
            return a.size < b.size ? -1 : 1;
        break;
    case SortField::DateDeleted:
        if (a.deleted_time != b.deleted_time)
            return a.deleted_time < b.deleted_time ? -1 : 1;
        break;
    case SortField::OriginalLocation: {
        const std::wstring la = to_lower(a.original_location);
        const std::wstring lb = to_lower(b.original_location);
        const int cmp = natural_compare_range(la.data(), la.size(), lb.data(), lb.size());
        if (cmp != 0)
            return cmp;
        break;
    }
    case SortField::FolderSize:
        break;  // resolved by arrange_entries (needs the external folder-size cache)
    case SortField::Name:
    default:
        break;
    }
    const size_t na = display_len(a.name, a.is_dir, show_extensions);
    const size_t nb = display_len(b.name, b.is_dir, show_extensions);
    return natural_compare_range(a.name.data(), na, b.name.data(), nb);
}

}  // namespace

int group_rank(const std::wstring& label, GroupField group)
{
    if (group == GroupField::DateModified || group == GroupField::DateCreated) {
        static const wchar_t* const kOrder[] = { L"Today", L"Yesterday", L"Earlier this week",
                                                 L"Earlier this month", L"Earlier this year",
                                                 L"A long time ago" };
        for (int i = 0; i < 6; ++i)
            if (label == kOrder[i])
                return i;
        return 99;
    }
    if (group == GroupField::Size) {
        static const wchar_t* const kOrder[] = {
            L"Tiny (0 - 10 KB)", L"Small (10 - 100 KB)", L"Medium (100 KB - 1 MB)",
            L"Large (1 - 16 MB)", L"Huge (16 - 128 MB)", L"Gigantic (> 128 MB)", L"Unspecified"
        };
        for (int i = 0; i < 7; ++i)
            if (label == kOrder[i])
                return i;
        return 99;
    }
    return 0;
}

}  // namespace

// ---- identity / DEV ----

AppIdentity app_identity(bool dev)
{
    AppIdentity id;
    id.dev = dev;
    if (dev) {
        id.app_name = L"LightExplorer DEV";
        id.window_title = L"LightExplorer DEV";
        id.window_class = L"LightExplorerDevWindow";
        id.aumid = L"Light.LightExplorer.DEV";
        id.mutex_name = L"Local\\LightExplorer.DEV";
        id.data_leaf = L"LightExplorer-DEV";
    } else {
        id.app_name = L"LightExplorer";
        id.window_title = L"LightExplorer";
        id.window_class = L"LightExplorerWindow";
        id.aumid = L"Light.LightExplorer";
        id.mutex_name = L"Local\\LightExplorer";
        id.data_leaf = L"LightExplorer";
    }
    return id;
}

bool exe_name_is_dev(const std::wstring& exe_path)
{
    std::wstring name = to_lower(file_name(exe_path));
    const size_t dot = name.rfind(L'.');
    if (dot != std::wstring::npos)
        name = name.substr(0, dot);
    return name.size() > 4 && name.compare(name.size() - 4, 4, L"-dev") == 0;
}

std::wstring normalize_path_lexical(const std::wstring& path)
{
    std::wstring out;
    out.reserve(path.size());
    bool unc = path.size() >= 2 && (path[0] == L'\\' || path[0] == L'/') &&
               (path[1] == L'\\' || path[1] == L'/');
    for (wchar_t ch : path) {
        if (ch == L'/')
            ch = L'\\';
        if (ch == L'\\' && !out.empty() && out.back() == L'\\') {
            if (unc && out.size() == 1) {
                out.push_back(ch);  // preserve the leading double backslash of UNC paths
                continue;
            }
            continue;
        }
        out.push_back(ch);
    }
    while (out.size() > 3 && out.back() == L'\\')
        out.pop_back();
    if (out.size() == 2 && out[1] == L':')
        out.push_back(L'\\');
    return out;
}

bool dev_data_dir_is_isolated(const std::wstring& data_dir, const std::wstring& local_app_data)
{
    if (data_dir.empty())
        return false;
    const std::wstring norm = normalize_path_lexical(data_dir);
    if (norm.size() < 4 || !iswalpha(norm[0]) || norm[1] != L':' || norm[2] != L'\\')
        return false;
    if (norm.find_first_of(L"\r\n\t") != std::wstring::npos)
        return false;
    // Reject dot segments rather than resolving them.
    size_t start = 3;
    std::wstring leaf;
    while (start <= norm.size()) {
        const size_t slash = norm.find(L'\\', start);
        const std::wstring part = norm.substr(start, slash == std::wstring::npos ? std::wstring::npos : slash - start);
        if (part == L"." || part == L"..")
            return false;
        if (!part.empty())
            leaf = part;
        if (slash == std::wstring::npos)
            break;
        start = slash + 1;
    }
    if (!iequals(leaf, L"LightExplorer-DEV"))
        return false;
    if (!local_app_data.empty()) {
        const std::wstring base = normalize_path_lexical(local_app_data);
        const std::wstring parent = parent_path(norm);
        if (!iequals(parent, base))
            return false;
    }
    return true;
}

// ---- string / path helpers ----

std::wstring to_lower(std::wstring value)
{
    for (wchar_t& ch : value)
        ch = static_cast<wchar_t>(std::towlower(ch));
    return value;
}

bool iequals(const std::wstring& a, const std::wstring& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i]))
            return false;
    }
    return true;
}

std::wstring trim(const std::wstring& value)
{
    size_t a = 0;
    size_t b = value.size();
    while (a < b && (value[a] == L' ' || value[a] == L'\t' || value[a] == L'\r' || value[a] == L'\n'))
        ++a;
    while (b > a && (value[b - 1] == L' ' || value[b - 1] == L'\t' || value[b - 1] == L'\r' || value[b - 1] == L'\n'))
        --b;
    return value.substr(a, b - a);
}

bool is_drive_root(const std::wstring& path)
{
    return path.size() == 3 && iswalpha(path[0]) && path[1] == L':' && path[2] == L'\\';
}

bool is_this_pc(const std::wstring& path)
{
    return path.empty() || path == kThisPcPath;
}

bool is_recycle_bin_path(const std::wstring& path)
{
    std::wstring p = trim(path);
    if (p.size() >= 2 && p.front() == L'"' && p.back() == L'"')
        p = trim(p.substr(1, p.size() - 2));
    std::wstring low = to_lower(p);
    while (low.size() > 1 && (low.back() == L'\\' || low.back() == L'/'))
        low.pop_back();
    return low == L"::recycle" || low == L"::recyclebin" ||
           low == L"shell:recyclebinfolder" || low == L"shell:recyclebin" ||
           low == L"::{645ff040-5081-101b-9f08-00aa002f954e}" ||
           low == L"shell:::{645ff040-5081-101b-9f08-00aa002f954e}" ||
           low == L"recycle bin";
}

std::wstring canonical_nav_path(const std::wstring& path)
{
    if (is_recycle_bin_path(path))
        return kRecycleBinPath;
    return path;
}

std::wstring join_path(const std::wstring& dir, const std::wstring& name)
{
    if (dir.empty())
        return name;
    if (name.empty())
        return dir;
    if (dir.back() == L'\\' || dir.back() == L'/')
        return dir + name;
    return dir + L"\\" + name;
}

std::wstring resolve_onedrive_folder(const std::wstring& env_onedrive,
                                     const std::wstring& env_consumer,
                                     const std::wstring& env_commercial,
                                     const std::vector<std::wstring>& registry_user_folders,
                                     const std::wstring& home_dir,
                                     const std::function<bool(const std::wstring&)>& dir_exists)
{
    std::vector<std::wstring> candidates;
    auto push = [&](const std::wstring& raw) {
        const std::wstring value = trim(raw);
        if (value.empty())
            return;
        const bool drive_abs = value.size() >= 3 &&
                               ((value[0] >= L'A' && value[0] <= L'Z') ||
                                (value[0] >= L'a' && value[0] <= L'z')) &&
                               value[1] == L':' && (value[2] == L'\\' || value[2] == L'/');
        const bool unc = value.size() >= 3 &&
                         ((value[0] == L'\\' && value[1] == L'\\') ||
                          (value[0] == L'/' && value[1] == L'/'));
        if (!drive_abs && !unc)
            return;
        const std::wstring norm = normalize_path_lexical(value);
        if (norm.empty())
            return;
        for (const auto& existing : candidates)
            if (iequals(existing, norm))
                return;
        candidates.push_back(norm);
    };
    push(env_onedrive);
    push(env_consumer);
    push(env_commercial);
    for (const auto& folder : registry_user_folders)
        push(folder);
    if (!home_dir.empty())
        push(join_path(home_dir, L"OneDrive"));
    if (!dir_exists)
        return {};
    for (const auto& candidate : candidates)
        if (dir_exists(candidate))
            return candidate;
    return {};
}

std::wstring parent_path(const std::wstring& path)
{
    if (path.empty() || is_this_pc(path))
        return std::wstring();
    const std::wstring norm = normalize_path_lexical(path);
    if (is_drive_root(norm))
        return kThisPcPath;
    const size_t slash = norm.rfind(L'\\');
    if (slash == std::wstring::npos)
        return std::wstring();
    if (slash == 2 && norm[1] == L':')
        return norm.substr(0, 3);
    return norm.substr(0, slash);
}

std::wstring file_name(const std::wstring& path)
{
    if (path.empty())
        return path;
    std::wstring norm = normalize_path_lexical(path);
    if (is_drive_root(norm) || norm == kThisPcPath)
        return norm;
    const size_t slash = norm.rfind(L'\\');
    if (slash == std::wstring::npos)
        return norm;
    return norm.substr(slash + 1);
}

bool path_is_within(const std::wstring& child, const std::wstring& parent)
{
    if (child.empty() || parent.empty())
        return false;
    const std::wstring c = to_lower(normalize_path_lexical(child));
    std::wstring p = to_lower(normalize_path_lexical(parent));
    if (c == p)
        return true;
    if (p.back() != L'\\')
        p.push_back(L'\\');
    return c.size() > p.size() && c.compare(0, p.size(), p) == 0;
}

std::vector<std::wstring> path_components(const std::wstring& path)
{
    std::vector<std::wstring> parts;
    if (path.empty() || is_this_pc(path))
        return parts;
    const std::wstring norm = normalize_path_lexical(path);
    size_t start = 0;
    if (norm.size() >= 3 && norm[1] == L':' && norm[2] == L'\\')
        start = 3;
    else if (norm.size() >= 2 && norm[0] == L'\\' && norm[1] == L'\\')
        start = 2;
    while (start < norm.size()) {
        const size_t slash = norm.find(L'\\', start);
        const std::wstring part = norm.substr(start, slash == std::wstring::npos ? std::wstring::npos : slash - start);
        if (!part.empty())
            parts.push_back(part);
        if (slash == std::wstring::npos)
            break;
        start = slash + 1;
    }
    return parts;
}

std::wstring strip_extension(const std::wstring& name)
{
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0 || dot + 1 == name.size())
        return name;
    return name.substr(0, dot);
}

std::wstring extension_lower(const std::wstring& name)
{
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0 || dot + 1 == name.size())
        return std::wstring();
    return to_lower(name.substr(dot));
}

std::wstring display_name(const std::wstring& name, bool is_dir, bool show_extensions)
{
    if (is_dir || show_extensions)
        return name;
    return strip_extension(name);
}

bool is_image_file(const std::wstring& name)
{
    static const std::unordered_set<std::wstring> kExt = {
        L".jpg", L".jpeg", L".jpe", L".jfif", L".png", L".bmp", L".dib", L".gif", L".tif",
        L".tiff", L".webp", L".ico", L".cur", L".tga", L".heic", L".heif", L".avif", L".jxl",
        L".psd", L".svg", L".raw", L".cr2", L".cr3", L".nef", L".nrw", L".arw", L".srf",
        L".sr2", L".dng", L".orf", L".rw2", L".raf", L".pef", L".srw"
    };
    return kExt.count(extension_lower(name)) != 0;
}

bool is_video_file(const std::wstring& name)
{
    static const std::unordered_set<std::wstring> kExt = {
        L".mp4", L".m4v", L".mov", L".avi", L".wmv", L".mkv", L".webm", L".flv", L".mpg", L".mpeg",
        L".3gp", L".ts"
    };
    return kExt.count(extension_lower(name)) != 0;
}

bool icon_path_based(const FileEntry& entry)
{
    if (entry.is_dir || entry.is_drive)
        return true;
    const std::wstring ext = extension_lower(entry.name);
    static const std::unordered_set<std::wstring> kExt = {
        L".lnk", L".exe", L".url", L".ico", L".cur", L".cpl", L".msi", L".scr", L".com",
        L".bat", L".cmd", L".ps1", L".zip"
    };
    return kExt.count(ext) != 0;
}

std::wstring path_icon_cache_key(const std::wstring& path, uint64_t mtime, int px)
{
    return L"icon|" + to_lower(normalize_path_lexical(path)) + L"|" + std::to_wstring(mtime) + L"|" +
           std::to_wstring(px);
}

std::wstring ext_icon_cache_key(const std::wstring& name, int px)
{
    return L"ext|" + extension_lower(name) + L"|" + std::to_wstring(px);
}

std::wstring thumb_cache_key(const std::wstring& path, uint64_t mtime, int px)
{
    return L"thumb|" + to_lower(normalize_path_lexical(path)) + L"|" + std::to_wstring(mtime) + L"|" +
           std::to_wstring(px);
}

std::wstring preview_cache_key(const std::wstring& path, uint64_t mtime, uint64_t size)
{
    return L"prev|" + to_lower(normalize_path_lexical(path)) + L"|" + std::to_wstring(mtime) + L"|" +
           std::to_wstring(size);
}

bool is_archive_file(const std::wstring& name)
{
    static const std::unordered_set<std::wstring> kExt = {
        L".zip", L".7z", L".rar", L".tar", L".tgz", L".gz", L".bz2", L".xz"
    };
    return kExt.count(extension_lower(name)) != 0;
}

bool is_audio_file(const std::wstring& name)
{
    static const std::unordered_set<std::wstring> kExt = {
        L".mp3", L".m4a", L".flac", L".ogg", L".wav", L".wma", L".aac", L".opus", L".aiff"
    };
    return kExt.count(extension_lower(name)) != 0;
}

bool is_text_file(const std::wstring& name)
{
    static const std::unordered_set<std::wstring> kExt = {
        L".txt", L".md", L".markdown", L".log", L".ini", L".cfg", L".conf", L".json", L".xml", L".csv",
        L".yml", L".yaml", L".toml", L".c", L".h", L".hpp", L".cpp", L".cc", L".cxx", L".py", L".js",
        L".jsx", L".ts", L".tsx", L".html", L".htm", L".css", L".scss", L".less", L".bat", L".cmd",
        L".ps1", L".sh", L".rc", L".sql", L".java", L".cs", L".go", L".rs", L".rb", L".php", L".lua",
        L".r", L".swift", L".kt", L".vue", L".svelte", L".rst", L".tex", L".gradle", L".cmake"
    };
    return kExt.count(extension_lower(name)) != 0;
}

std::wstring type_name_for(const std::wstring& name, bool is_dir)
{
    if (is_dir)
        return L"File folder";
    const std::wstring ext = extension_lower(name);
    if (ext.empty())
        return L"File";
    static const std::unordered_map<std::wstring, std::wstring> kTypes = {
        { L".txt", L"Text Document" }, { L".log", L"Text Document" }, { L".ini", L"Configuration settings" },
        { L".md", L"Markdown Document" }, { L".json", L"JSON File" }, { L".xml", L"XML Document" },
        { L".csv", L"CSV File" }, { L".jpg", L"JPG File" }, { L".jpeg", L"JPG File" },
        { L".png", L"PNG File" }, { L".bmp", L"BMP File" }, { L".gif", L"GIF File" },
        { L".webp", L"WEBP File" }, { L".tif", L"TIF File" }, { L".tiff", L"TIF File" },
        { L".ico", L"ICO File" }, { L".exe", L"Application" }, { L".dll", L"Application extension" },
        { L".lnk", L"Shortcut" }, { L".zip", L"Compressed (zipped) Folder" },
        { L".7z", L"7Z File" }, { L".rar", L"RAR File" }, { L".pdf", L"PDF File" },
        { L".doc", L"Microsoft Word Document" }, { L".docx", L"Microsoft Word Document" },
        { L".xls", L"Microsoft Excel Worksheet" }, { L".xlsx", L"Microsoft Excel Worksheet" },
        { L".ppt", L"Microsoft PowerPoint Presentation" }, { L".pptx", L"Microsoft PowerPoint Presentation" },
        { L".mp3", L"MP3 File" }, { L".wav", L"WAV File" }, { L".flac", L"FLAC File" },
        { L".mp4", L"MP4 File" }, { L".mkv", L"MKV File" }, { L".iso", L"Disc Image File" },
        { L".html", L"HTML Document" }, { L".htm", L"HTML Document" }, { L".css", L"CSS File" },
        { L".js", L"JavaScript File" }, { L".ts", L"TypeScript File" }, { L".py", L"Python File" },
        { L".c", L"C Source File" }, { L".h", L"C++ Source File" }, { L".cpp", L"C++ Source File" },
        { L".hpp", L"C++ Source File" }, { L".bat", L"Windows Command Script" },
        { L".cmd", L"Windows Command Script" }, { L".ps1", L"PowerShell Script" },
        { L".yml", L"YAML File" }, { L".yaml", L"YAML File" }, { L".toml", L"TOML File" },
        { L".ttf", L"TrueType Font file" }, { L".otf", L"OpenType Font file" }
    };
    const auto it = kTypes.find(ext);
    if (it != kTypes.end())
        return it->second;
    std::wstring upper = ext.substr(1);
    for (wchar_t& ch : upper)
        ch = static_cast<wchar_t>(std::towupper(ch));
    return upper + L" File";
}

std::wstring format_drive_name(const std::wstring& label, const std::wstring& type_name, wchar_t letter)
{
    std::wstring base = trim(label);
    if (base.empty())
        base = type_name.empty() ? L"Local Disk" : type_name;
    std::wstring out = base + L" (" + letter + L":)";
    return out;
}

// ---- formatting ----

std::wstring format_size(uint64_t bytes)
{
    wchar_t buf[64]{};
    if (bytes < 1024ull * 1024ull) {
        if (bytes == 0) {
            swprintf(buf, 64, L"0 KB");
            return buf;
        }
        const uint64_t kb = (bytes + 1023ull) / 1024ull;
        swprintf(buf, 64, L"%llu KB", static_cast<unsigned long long>(kb));
        return buf;
    }
    if (bytes < 1024ull * 1024ull * 1024ull) {
        const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
        if (mb >= 100.0)
            swprintf(buf, 64, L"%.0f MB", mb);
        else
            swprintf(buf, 64, L"%.1f MB", mb);
        return buf;
    }
    if (bytes < 1024ull * 1024ull * 1024ull * 1024ull) {
        const double gb = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
        if (gb >= 10.0)
            swprintf(buf, 64, L"%.0f GB", gb);
        else
            swprintf(buf, 64, L"%.1f GB", gb);
        return buf;
    }
    const double tb = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0 * 1024.0);
    swprintf(buf, 64, L"%.1f TB", tb);
    return buf;
}

std::wstring format_capacity_line(uint64_t free_bytes, uint64_t total_bytes)
{
    return format_size(free_bytes) + L" free of " + format_size(total_bytes);
}

std::wstring format_filetime(uint64_t filetime, bool with_time)
{
    if (filetime == 0)
        return L"";
    ULARGE_INTEGER value{};
    value.QuadPart = filetime;
    FILETIME utc{};
    utc.dwLowDateTime = value.LowPart;
    utc.dwHighDateTime = value.HighPart;
    FILETIME local{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&utc, &local) || !FileTimeToSystemTime(&local, &st))
        return L"";
    wchar_t date[96]{};
    if (!GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, date, 96))
        return L"";
    if (!with_time)
        return date;
    wchar_t time[96]{};
    if (!GetTimeFormatW(LOCALE_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, time, 96))
        return date;
    return std::wstring(date) + L" " + time;
}

std::wstring format_count_label(size_t items, size_t selected, uint64_t selected_bytes,
                                bool include_selection)
{
    std::wstring out = std::to_wstring(items) + (items == 1 ? L" item" : L" items");
    if (include_selection && selected > 0) {
        out += L" | " + std::to_wstring(selected) +
               (selected == 1 ? L" item selected" : L" items selected");
        if (selected_bytes > 0)
            out += L" " + format_size(selected_bytes);
    }
    return out;
}

std::wstring format_selection_summary(size_t selected, uint64_t selected_bytes)
{
    if (selected == 0)
        return std::wstring();
    std::wstring out = std::to_wstring(selected) + (selected == 1 ? L" item selected" : L" items selected");
    if (selected_bytes > 0)
        out += L" " + format_size(selected_bytes);
    return out;
}

std::wstring format_drive_type(uint32_t drive_type)
{
    switch (drive_type) {
    case DRIVE_FIXED: return L"Local Disk";
    case DRIVE_REMOVABLE: return L"USB Drive";
    case DRIVE_REMOTE: return L"Network Drive";
    case DRIVE_CDROM: return L"CD Drive";
    case DRIVE_RAMDISK: return L"RAM Disk";
    default: return L"Drive";
    }
}

// ---- filtering / sorting / grouping ----

bool matches_filter(const FileEntry& entry, const std::wstring& query, bool show_extensions)
{
    (void)show_extensions;
    const std::wstring q = to_lower(trim(query));
    if (q.empty())
        return true;
    // Search matches the on-disk name (including the extension), like Explorer.
    return to_lower(entry.name).find(q) != std::wstring::npos;
}

bool natural_less(const std::wstring& a, const std::wstring& b)
{
    size_t i = 0;
    size_t j = 0;
    while (i < a.size() && j < b.size()) {
        const wint_t ca = std::towlower(a[i]);
        const wint_t cb = std::towlower(b[j]);
        if (std::iswdigit(ca) && std::iswdigit(cb)) {
            while (i < a.size() && a[i] == L'0')
                ++i;
            while (j < b.size() && b[j] == L'0')
                ++j;
            const size_t si = i;
            const size_t sj = j;
            while (i < a.size() && std::iswdigit(a[i]))
                ++i;
            while (j < b.size() && std::iswdigit(b[j]))
                ++j;
            const size_t la = i - si;
            const size_t lb = j - sj;
            if (la != lb)
                return la < lb;
            const int cmp = a.compare(si, la, b, sj, lb);
            if (cmp != 0)
                return cmp < 0;
            continue;
        }
        if (ca != cb)
            return ca < cb;
        ++i;
        ++j;
    }
    return (a.size() - i) < (b.size() - j);
}

void sort_entries(std::vector<FileEntry>& entries, SortField field, SortDirection dir,
                  bool show_extensions)
{
    std::stable_sort(entries.begin(), entries.end(), [&](const FileEntry& a, const FileEntry& b) {
        if (a.is_dir != b.is_dir)
            return a.is_dir;
        int cmp = compare_field(a, b, field, show_extensions);
        if (cmp == 0)
            cmp = compare_field(a, b, SortField::Name, show_extensions);
        else if (dir == SortDirection::Descending)
            cmp = -cmp;
        return cmp < 0;
    });
}

std::wstring group_label_for(const FileEntry& entry, GroupField group, uint64_t now_filetime,
                             bool show_extensions)
{
    switch (group) {
    case GroupField::Name: {
        const std::wstring name = display_name(entry.name, entry.is_dir, show_extensions);
        if (name.empty())
            return L"#";
        const wchar_t ch = static_cast<wchar_t>(std::towupper(name[0]));
        if (std::iswalpha(ch)) {
            wchar_t buf[2] = { ch, 0 };
            return buf;
        }
        return L"#";
    }
    case GroupField::DateModified:
    case GroupField::DateCreated: {
        const uint64_t stamp = group == GroupField::DateCreated ? entry.ctime : entry.mtime;
        const uint64_t now = now_filetime ? now_filetime : filetime_now();
        if (stamp == 0 || stamp >= now)
            return L"Today";
        const uint64_t day = 864000000000ull;  // 100ns ticks per day
        const uint64_t age = now - stamp;
        if (age < day)
            return L"Today";
        if (age < 2 * day)
            return L"Yesterday";
        if (age < 7 * day)
            return L"Earlier this week";
        if (age < 30 * day)
            return L"Earlier this month";
        if (age < 365 * day)
            return L"Earlier this year";
        return L"A long time ago";
    }
    case GroupField::Type:
        return entry.is_dir ? L"File folder" : entry.type_name;
    case GroupField::Size: {
        if (entry.is_dir)
            return L"Unspecified";
        const uint64_t kb = 1024ull;
        const uint64_t mb = 1024ull * 1024ull;
        if (entry.size < 10 * kb)
            return L"Tiny (0 - 10 KB)";
        if (entry.size < 100 * kb)
            return L"Small (10 - 100 KB)";
        if (entry.size < mb)
            return L"Medium (100 KB - 1 MB)";
        if (entry.size < 16 * mb)
            return L"Large (1 - 16 MB)";
        if (entry.size < 128 * mb)
            return L"Huge (16 - 128 MB)";
        return L"Gigantic (> 128 MB)";
    }
    case GroupField::None:
    default:
        return std::wstring();
    }
}

Arrangement arrange_entries(const std::vector<FileEntry>& entries, SortField sort,
                            SortDirection dir, GroupField group, bool show_extensions,
                            uint64_t now_filetime,
                            const std::function<bool(const FileEntry&, uint64_t&)>& folder_size)
{
    Arrangement out;
    if (entries.empty())
        return out;

    std::vector<int> order(entries.size());
    for (size_t i = 0; i < entries.size(); ++i)
        order[i] = static_cast<int>(i);
    std::stable_sort(order.begin(), order.end(), [&](int ia, int ib) {
        const FileEntry& a = entries[static_cast<size_t>(ia)];
        const FileEntry& b = entries[static_cast<size_t>(ib)];
        if (a.is_dir != b.is_dir)
            return a.is_dir;
        if (sort == SortField::FolderSize) {
            uint64_t sa = 0, sb = 0;
            const bool known_a = a.is_dir && folder_size && folder_size(a, sa);
            const bool known_b = b.is_dir && folder_size && folder_size(b, sb);
            if (known_a != known_b)
                return known_a;  // known sizes before unknown/pending entries
            if (known_a && known_b && sa != sb) {
                const bool less = sa < sb;
                return dir == SortDirection::Descending ? !less : less;
            }
            return compare_field(a, b, SortField::Name, show_extensions) < 0;
        }
        int cmp = compare_field(a, b, sort, show_extensions);
        if (cmp == 0)
            cmp = compare_field(a, b, SortField::Name, show_extensions);
        else if (dir == SortDirection::Descending)
            cmp = -cmp;
        return cmp < 0;
    });

    if (group == GroupField::None) {
        out.items.reserve(order.size());
        for (int idx : order)
            out.items.push_back(OrderedItem{ idx, -1 });
        return out;
    }

    // Bucket entries by group label while preserving the sorted order inside each bucket.
    struct Bucket {
        std::wstring label;
        int rank = 0;
        std::vector<int> indices;
    };
    std::vector<Bucket> buckets;
    std::unordered_map<std::wstring, size_t> bucket_index;
    for (int idx : order) {
        const std::wstring label = group_label_for(entries[static_cast<size_t>(idx)], group, now_filetime, show_extensions);
        auto it = bucket_index.find(label);
        size_t bi = 0;
        if (it == bucket_index.end()) {
            bi = buckets.size();
            bucket_index.emplace(label, bi);
            Bucket bucket;
            bucket.label = label;
            bucket.rank = group_rank(label, group);
            buckets.push_back(std::move(bucket));
        } else {
            bi = it->second;
        }
        buckets[bi].indices.push_back(idx);
    }
    std::stable_sort(buckets.begin(), buckets.end(), [&](const Bucket& a, const Bucket& b) {
        if (group == GroupField::Name) {
            if (a.label == L"#")
                return b.label != L"#";
            if (b.label == L"#")
                return false;
            return natural_less(a.label, b.label);
        }
        if (group == GroupField::Type)
            return natural_less(a.label, b.label);
        if (a.rank != b.rank)
            return a.rank < b.rank;
        return natural_less(a.label, b.label);
    });
    for (size_t bi = 0; bi < buckets.size(); ++bi) {
        out.groups.push_back(buckets[bi].label);
        for (int idx : buckets[bi].indices)
            out.items.push_back(OrderedItem{ idx, static_cast<int>(bi) });
    }
    return out;
}

// ---- selection ----

void apply_click_selection(std::vector<char>& selected, int count, int index, bool ctrl,
                           bool shift, int& anchor)
{
    if (count <= 0) {
        selected.clear();
        anchor = -1;
        return;
    }
    if (static_cast<int>(selected.size()) != count)
        selected.assign(static_cast<size_t>(count), 0);
    if (index < 0 || index >= count) {
        if (!ctrl) {
            std::fill(selected.begin(), selected.end(), 0);
            anchor = -1;
        }
        return;
    }
    if (shift && anchor >= 0 && anchor < count) {
        if (!ctrl)
            std::fill(selected.begin(), selected.end(), 0);
        const int a = std::min(anchor, index);
        const int b = std::max(anchor, index);
        for (int i = a; i <= b; ++i)
            selected[static_cast<size_t>(i)] = 1;
        return;
    }
    if (ctrl) {
        selected[static_cast<size_t>(index)] = selected[static_cast<size_t>(index)] ? 0 : 1;
        anchor = index;
        return;
    }
    std::fill(selected.begin(), selected.end(), 0);
    selected[static_cast<size_t>(index)] = 1;
    anchor = index;
}

void select_all_items(std::vector<char>& selected, int count)
{
    selected.assign(static_cast<size_t>(std::max(0, count)), 1);
}

size_t selected_count(const std::vector<char>& selected)
{
    size_t count = 0;
    for (char value : selected)
        count += value ? 1 : 0;
    return count;
}

int first_selected(const std::vector<char>& selected)
{
    for (size_t i = 0; i < selected.size(); ++i)
        if (selected[i])
            return static_cast<int>(i);
    return -1;
}

uint64_t selected_bytes(const std::vector<FileEntry>& entries,
                        const std::vector<OrderedItem>& ordered, const std::vector<char>& selected)
{
    uint64_t total = 0;
    const size_t n = std::min(ordered.size(), selected.size());
    for (size_t i = 0; i < n; ++i) {
        if (!selected[i])
            continue;
        const int index = ordered[i].index;
        if (index >= 0 && static_cast<size_t>(index) < entries.size()) {
            const FileEntry& e = entries[static_cast<size_t>(index)];
            if (!e.is_drive)  // drive.size is capacity, not an item payload size
                total += e.size;
        }
    }
    return total;
}

// ---- new item names ----

std::wstring unique_child_name(const std::vector<std::wstring>& existing, const std::wstring& base,
                               const std::wstring& extension)
{
    auto taken = [&](const std::wstring& candidate) {
        for (const std::wstring& name : existing)
            if (iequals(name, candidate))
                return true;
        return false;
    };
    std::wstring candidate = base + extension;
    if (!taken(candidate))
        return candidate;
    for (int n = 2; n < 100000; ++n) {
        candidate = base + L" (" + std::to_wstring(n) + L")" + extension;
        if (!taken(candidate))
            return candidate;
    }
    return candidate;
}

std::wstring unique_copy_name(const std::vector<std::wstring>& existing,
                              const std::wstring& source_name, bool is_dir)
{
    auto taken = [&](const std::wstring& candidate) {
        for (const std::wstring& name : existing)
            if (iequals(name, candidate))
                return true;
        return false;
    };
    if (source_name.empty() || !taken(source_name))
        return source_name;
    std::wstring base = source_name;
    std::wstring ext;
    if (!is_dir) {
        const size_t dot = source_name.rfind(L'.');
        // A leading dot is part of a hidden file name, not an extension separator.
        if (dot != std::wstring::npos && dot > 0) {
            base = source_name.substr(0, dot);
            ext = source_name.substr(dot);
        }
    }
    auto make_name = [&](const std::wstring& suffix) {
        constexpr size_t kMaxUnits = 255;
        const size_t fixed = suffix.size() + ext.size();
        std::wstring trimmed = base;
        if (fixed + trimmed.size() > kMaxUnits)
            trimmed.resize(fixed < kMaxUnits ? kMaxUnits - fixed : 0);
        return trimmed + suffix + ext;
    };
    std::wstring candidate = make_name(L" - Copy");
    if (!taken(candidate))
        return candidate;
    for (int n = 2; n < 100000; ++n) {
        candidate = make_name(L" - Copy (" + std::to_wstring(n) + L")");
        if (!taken(candidate))
            return candidate;
    }
    return candidate;
}

std::wstring default_new_folder_name(const std::vector<std::wstring>& existing)
{
    return unique_child_name(existing, L"New folder", L"");
}

std::wstring default_new_text_name(const std::vector<std::wstring>& existing)
{
    return unique_child_name(existing, L"New Text Document", L".txt");
}

std::wstring default_new_bitmap_name(const std::vector<std::wstring>& existing)
{
    return unique_child_name(existing, L"New Bitmap Image", L".bmp");
}

std::wstring default_new_shortcut_name(const std::vector<std::wstring>& existing,
                                       const std::wstring& target_path)
{
    std::wstring base;
    if (is_this_pc(target_path) || target_path.empty()) {
        base = L"This PC - Shortcut";
    } else if (is_drive_root(target_path)) {
        base = std::wstring(1, target_path[0]) + L" Drive - Shortcut";
    } else {
        base = strip_extension(file_name(target_path)) + L" - Shortcut";
    }
    return unique_child_name(existing, base, L".lnk");
}

// ---- menus / labels ----

const wchar_t* view_mode_label(ViewMode mode)
{
    switch (mode) {
    case ViewMode::ExtraLarge: return L"Extra large icons";
    case ViewMode::Large: return L"Large icons";
    case ViewMode::Medium: return L"Medium icons";
    case ViewMode::Small: return L"Small icons";
    case ViewMode::List: return L"List";
    case ViewMode::Details: return L"Details";
    case ViewMode::Tiles: return L"Tiles";
    case ViewMode::Content: return L"Content";
    default: return L"";
    }
}

const wchar_t* sort_field_label(SortField field)
{
    switch (field) {
    case SortField::Name: return L"Name";
    case SortField::DateModified: return L"Date modified";
    case SortField::Type: return L"Type";
    case SortField::Size: return L"Size";
    case SortField::DateCreated: return L"Date created";
    case SortField::FolderSize: return L"Folder size";
    case SortField::DateDeleted: return L"Date deleted";
    case SortField::OriginalLocation: return L"Original location";
    default: return L"";
    }
}

const wchar_t* group_field_label(GroupField field)
{
    switch (field) {
    case GroupField::None: return L"(None)";
    case GroupField::Name: return L"Name";
    case GroupField::DateModified: return L"Date modified";
    case GroupField::Type: return L"Type";
    case GroupField::Size: return L"Size";
    default: return L"";
    }
}

const wchar_t* column_label(ColumnId id)
{
    switch (id) {
    case ColumnId::Name: return L"Name";
    case ColumnId::DateModified: return L"Date modified";
    case ColumnId::Type: return L"Type";
    case ColumnId::Size: return L"Size";
    case ColumnId::DateCreated: return L"Date created";
    case ColumnId::Authors: return L"Authors";
    case ColumnId::Categories: return L"Categories";
    case ColumnId::Tags: return L"Tags";
    case ColumnId::Title: return L"Title";
    case ColumnId::FolderPath: return L"Folder path";
    case ColumnId::FileExtension: return L"File extension";
    case ColumnId::Attributes: return L"Attributes";
    case ColumnId::FolderSize: return L"Folder size";
    case ColumnId::OriginalLocation: return L"Original location";
    case ColumnId::DateDeleted: return L"Date deleted";
    default: return L"";
    }
}

int column_default_width(ColumnId id)
{
    switch (id) {
    case ColumnId::Name: return 280;
    case ColumnId::DateModified: return 160;
    case ColumnId::Type: return 160;
    case ColumnId::Size: return 90;
    case ColumnId::DateCreated: return 150;
    case ColumnId::Authors: return 150;
    case ColumnId::Categories: return 120;
    case ColumnId::Tags: return 110;
    case ColumnId::Title: return 150;
    case ColumnId::FolderPath: return 200;
    case ColumnId::FileExtension: return 110;
    case ColumnId::Attributes: return 140;
    case ColumnId::FolderSize: return 120;
    case ColumnId::OriginalLocation: return 220;
    case ColumnId::DateDeleted: return 160;
    default: return 120;
    }
}

int column_min_width(ColumnId id)
{
    return id == ColumnId::Name ? 80 : 40;
}

std::vector<ColumnId> canonical_column_order()
{
    return { ColumnId::Name,        ColumnId::DateModified, ColumnId::Type,
             ColumnId::Size,        ColumnId::FolderSize,   ColumnId::DateCreated,
             ColumnId::Authors,     ColumnId::Categories,   ColumnId::Tags,
             ColumnId::Title,       ColumnId::FolderPath,   ColumnId::FileExtension,
             ColumnId::Attributes,  ColumnId::OriginalLocation, ColumnId::DateDeleted };
}

std::vector<ColumnId> extra_column_order()
{
    // "More columns" dialog: Folder size leads (grouped with Size in the canonical order),
    // then the extended metadata columns.
    return { ColumnId::FolderSize, ColumnId::FolderPath, ColumnId::FileExtension,
             ColumnId::Attributes };
}

void migrate_column_order(std::vector<ColumnPref>& columns)
{
    const int fsz = static_cast<int>(ColumnId::FolderSize);
    const auto legacy = [](const std::vector<int>& ids) {
        static const int kLegacy[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
        size_t j = 0;
        for (int id : ids) {
            if (id == 12)
                continue;
            if (j >= 12 || id != kLegacy[j])
                return false;
            ++j;
        }
        return j == 12;
    };
    std::vector<int> ids;
    ids.reserve(columns.size());
    for (const ColumnPref& c : columns)
        if (c.id <= fsz)
            ids.push_back(c.id);
    if (ids.empty() || ids.back() != fsz || !legacy(ids))
        return;
    auto it = std::find_if(columns.begin(), columns.end(),
                           [&](const ColumnPref& c) { return c.id == fsz; });
    if (it == columns.end())
        return;
    ColumnPref moved = *it;
    columns.erase(it);
    auto size_it = std::find_if(columns.begin(), columns.end(),
                                [](const ColumnPref& c) {
                                    return c.id == static_cast<int>(ColumnId::Size);
                                });
    if (size_it == columns.end())
        columns.push_back(moved);
    else
        columns.insert(size_it + 1, moved);
}

std::vector<ColumnPref> default_column_prefs()
{
    std::vector<ColumnPref> out;
    const std::vector<ColumnId> order = canonical_column_order();
    for (ColumnId id : order) {
        ColumnPref p;
        p.id = static_cast<int>(id);
        p.width = column_default_width(id);
        p.visible = id == ColumnId::Name || id == ColumnId::DateModified || id == ColumnId::Type ||
                    id == ColumnId::Size;
        out.push_back(p);
    }
    return out;
}

bool column_is_sortable(ColumnId id)
{
    return id == ColumnId::Name || id == ColumnId::DateModified || id == ColumnId::Type ||
           id == ColumnId::Size || id == ColumnId::DateCreated || id == ColumnId::FolderSize ||
           id == ColumnId::DateDeleted || id == ColumnId::OriginalLocation;
}

SortField column_sort_field(ColumnId id)
{
    switch (id) {
    case ColumnId::DateModified: return SortField::DateModified;
    case ColumnId::Type: return SortField::Type;
    case ColumnId::Size: return SortField::Size;
    case ColumnId::DateCreated: return SortField::DateCreated;
    case ColumnId::FolderSize: return SortField::FolderSize;
    case ColumnId::DateDeleted: return SortField::DateDeleted;
    case ColumnId::OriginalLocation: return SortField::OriginalLocation;
    default: return SortField::Name;
    }
}

std::wstring tab_title_for(const std::wstring& path, const std::vector<DriveInfo>& drives)
{
    if (is_this_pc(path))
        return L"This PC";
    if (is_recycle_bin_path(path))
        return L"Recycle Bin";
    if (is_drive_root(path)) {
        for (const DriveInfo& drive : drives) {
            if (!drive.root.empty() && iequals(drive.root, path))
                return drive.display_name;
        }
        return std::wstring(1, path[0]) + L" (C:)";
    }
    const std::wstring name = file_name(path);
    return name.empty() ? path : name;
}

// ---- Folder Options + launch decisions ----

FolderOptions default_folder_options()
{
    return FolderOptions{};
}

FolderOptions folder_options_from_settings(const Settings& s)
{
    FolderOptions o;
    o.open_new_window = s.open_new_window;
    o.single_click = s.single_click;
    o.show_hidden = s.show_hidden;
    o.hide_extensions = !s.show_extensions;
    o.hide_os_files = s.hide_os_files;
    o.always_show_icons = s.always_show_icons;
    o.compact_view = s.compact_view;
    o.item_check_boxes = s.item_check_boxes;
    o.full_path_title = s.full_path_title;
    return o;
}

void apply_folder_options(Settings& s, const FolderOptions& o)
{
    s.open_new_window = o.open_new_window;
    s.single_click = o.single_click;
    s.show_hidden = o.show_hidden;
    s.show_extensions = !o.hide_extensions;
    s.hide_os_files = o.hide_os_files;
    s.always_show_icons = o.always_show_icons;
    s.compact_view = o.compact_view;
    s.item_check_boxes = o.item_check_boxes;
    s.full_path_title = o.full_path_title;
}

bool folder_options_equal(const FolderOptions& a, const FolderOptions& b)
{
    return a.open_new_window == b.open_new_window && a.single_click == b.single_click &&
           a.show_hidden == b.show_hidden && a.hide_extensions == b.hide_extensions &&
           a.hide_os_files == b.hide_os_files && a.always_show_icons == b.always_show_icons &&
           a.compact_view == b.compact_view && a.item_check_boxes == b.item_check_boxes &&
           a.full_path_title == b.full_path_title;
}

std::vector<std::wstring> merge_pinned_folders(const std::vector<std::wstring>& existing,
                                               const std::vector<std::wstring>& incoming,
                                               size_t limit)
{
    std::vector<std::wstring> out;
    auto add = [&](std::wstring path) {
        path = trim(path);
        if (path.empty() || is_this_pc(path))
            return;
        if (std::any_of(out.begin(), out.end(), [&](const std::wstring& p) { return iequals(p, path); }))
            return;
        if (out.size() < limit)
            out.push_back(std::move(path));
    };
    for (const auto& p : existing)
        add(p);
    for (const auto& p : incoming)
        add(p);
    return out;
}

bool path_under_folder(const std::wstring& path, const std::wstring& root)
{
    const std::wstring p = normalize_path_lexical(trim(path));
    const std::wstring r = normalize_path_lexical(trim(root));
    if (p.empty() || r.empty())
        return false;
    if (iequals(p, r))
        return true;
    if (p.size() <= r.size() || !iequals(p.substr(0, r.size()), r))
        return false;
    return p[r.size()] == L'\\' || r.back() == L'\\';
}

bool keep_pinned_folder_path(const std::wstring& path, uint32_t file_attributes,
                             const std::vector<std::wstring>& cloud_roots)
{
    const std::wstring p = normalize_path_lexical(trim(path));
    if (p.empty() || is_this_pc(p))
        return false;
    // OneDrive/cloud roots are authoritative even when the placeholder folder is not currently
    // hydrated (or the sync root is offline/missing), so OneDrive pins are always imported.
    for (const auto& root : cloud_roots) {
        if (path_under_folder(p, root))
            return true;
    }
    constexpr uint32_t kInvalidAttrs = 0xFFFFFFFFu;
    constexpr uint32_t kDirectory = 0x10u;
    constexpr uint32_t kOffline = 0x1000u;
    constexpr uint32_t kSparse = 0x200u;
    constexpr uint32_t kRecallOnOpen = 0x40000u;
    constexpr uint32_t kRecallOnDataAccess = 0x400000u;
    if (file_attributes == kInvalidAttrs)
        return false;
    if ((file_attributes & kDirectory) != 0)
        return true;
    // Cloud-placeholder/online-only folders may report as files until hydration; keep them.
    return (file_attributes & (kOffline | kSparse | kRecallOnOpen | kRecallOnDataAccess)) != 0;
}

LaunchDecision decide_launch(bool existing_instance, bool new_window, bool has_start_path, bool picker)
{
    LaunchDecision d;
    if (!existing_instance || new_window || picker) {
        d.create_window = true;
        return d;
    }
    if (has_start_path) {
        d.forward_path = true;
        return d;
    }
    d.toggle_existing = true;
    return d;
}

namespace {

void copy_session_settings(Settings& dst, const Settings& src)
{
    dst.window_x = src.window_x;
    dst.window_y = src.window_y;
    dst.window_w = src.window_w;
    dst.window_h = src.window_h;
    dst.maximized = src.maximized;
    dst.tabs = src.tabs;
    dst.active_tab = src.active_tab;
    dst.view_mode = src.view_mode;
    dst.sort_field = src.sort_field;
    dst.sort_dir = src.sort_dir;
    dst.group_field = src.group_field;
}

bool same_columns(const std::vector<ColumnPref>& a, const std::vector<ColumnPref>& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || a[i].width != b[i].width || a[i].visible != b[i].visible)
            return false;
    }
    return true;
}

}  // namespace

void merge_secondary_settings(Settings& incoming, const Settings& disk)
{
    copy_session_settings(incoming, disk);
}

void merge_shared_settings(Settings& incoming, const Settings& disk)
{
    incoming.show_hidden = disk.show_hidden;
    incoming.show_extensions = disk.show_extensions;
    incoming.hide_os_files = disk.hide_os_files;
    incoming.always_show_icons = disk.always_show_icons;
    incoming.single_click = disk.single_click;
    incoming.open_new_window = disk.open_new_window;
    incoming.full_path_title = disk.full_path_title;
    incoming.show_nav_pane = disk.show_nav_pane;
    incoming.compact_view = disk.compact_view;
    incoming.item_check_boxes = disk.item_check_boxes;
    incoming.context_menu_modern = disk.context_menu_modern;
    incoming.details_pane = disk.details_pane;
    incoming.preview_pane = disk.preview_pane;
    incoming.show_in_taskbar = disk.show_in_taskbar;
    incoming.restore_tabs_on_startup = disk.restore_tabs_on_startup;
    incoming.nav_pane_width = disk.nav_pane_width;
    incoming.nav_font_size = disk.nav_font_size;
    incoming.main_font_size = disk.main_font_size;
    incoming.menu_font_size = disk.menu_font_size;
    incoming.chrome_font_size = disk.chrome_font_size;
    incoming.thispc_usage_open = disk.thispc_usage_open;
    incoming.thispc_usage_height = disk.thispc_usage_height;
    incoming.pane_width = disk.pane_width;
    incoming.preview_pane_width = disk.preview_pane_width;
    incoming.theme_mode = disk.theme_mode;
    incoming.pinned = disk.pinned;
    incoming.quick_removed_defaults = disk.quick_removed_defaults;
    incoming.quick_model = disk.quick_model;
    incoming.columns = disk.columns;
}

Settings merge_settings_on_save(const Settings& incoming, const Settings& disk,
                                const Settings& baseline, bool secondary, bool have_baseline)
{
    Settings out = incoming;
    if (secondary)
        copy_session_settings(out, disk);
    if (!have_baseline) {
        // First save without a loaded baseline: treat the caller's shared values as dirty.
        return out;
    }
    auto pick_bool = [&](bool Settings::*field) {
        if (baseline.*field == incoming.*field)
            out.*field = disk.*field;
    };
    auto pick_int = [&](int Settings::*field) {
        if (baseline.*field == incoming.*field)
            out.*field = disk.*field;
    };
    pick_bool(&Settings::show_hidden);
    pick_bool(&Settings::show_extensions);
    pick_bool(&Settings::hide_os_files);
    pick_bool(&Settings::always_show_icons);
    pick_bool(&Settings::single_click);
    pick_bool(&Settings::open_new_window);
    pick_bool(&Settings::full_path_title);
    pick_bool(&Settings::show_nav_pane);
    pick_bool(&Settings::compact_view);
    pick_bool(&Settings::item_check_boxes);
    pick_bool(&Settings::context_menu_modern);
    pick_bool(&Settings::details_pane);
    pick_bool(&Settings::preview_pane);
    pick_bool(&Settings::show_in_taskbar);
    pick_bool(&Settings::restore_tabs_on_startup);
    pick_int(&Settings::nav_pane_width);
    pick_int(&Settings::nav_font_size);
    pick_int(&Settings::main_font_size);
    pick_int(&Settings::menu_font_size);
    pick_int(&Settings::chrome_font_size);
    pick_bool(&Settings::thispc_usage_open);
    pick_int(&Settings::thispc_usage_height);
    pick_int(&Settings::pane_width);
    pick_int(&Settings::preview_pane_width);
    pick_int(&Settings::theme_mode);
    if (same_columns(baseline.columns, incoming.columns))
        out.columns = disk.columns;
    if (baseline.pinned == incoming.pinned) {
        out.pinned = disk.pinned;
        out.quick_removed_defaults = disk.quick_removed_defaults;
        out.quick_model = disk.quick_model;
    }
    return out;
}

std::wstring unique_temp_file_path(const std::wstring& path, unsigned long pid, unsigned long tid,
                                   uint64_t seq)
{
    return path + L".tmp." + std::to_wstring(pid) + L"." + std::to_wstring(tid) + L"." +
           std::to_wstring(seq);
}

std::wstring quote_command_line_arg(const std::wstring& arg)
{
    const bool needs_quotes = arg.empty() || arg.find_first_of(L" \t\n\v\"") != std::wstring::npos;
    if (!needs_quotes)
        return arg;
    std::wstring out;
    out.reserve(arg.size() + 4);
    out.push_back(L'"');
    size_t backslashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++backslashes;
            continue;
        }
        if (ch == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
            continue;
        }
        out.append(backslashes, L'\\');
        backslashes = 0;
        out.push_back(ch);
    }
    // Backslashes before the closing quote must be doubled so they don't escape it
    // (e.g. drive roots "C:\" -> "C:\\").
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::wstring new_window_command_args(const std::wstring& path)
{
    return L"--new-window --path " + quote_command_line_arg(normalize_path_lexical(path));
}

bool is_nav_row_activation_key(int vk)
{
    return vk == VK_RETURN;
}

bool hover_select_allowed(bool single_click, bool loading, bool entries_dirty, bool search_loading,
                          bool marquee, bool button_down, bool overlay_or_edit, bool armed_fresh_move)
{
    return single_click && !loading && !entries_dirty && !search_loading && !marquee && !button_down &&
           !overlay_or_edit && armed_fresh_move;
}

// ---- settings ----

void settings_clamp(Settings& s)
{
    if (s.window_w < 640) s.window_w = 640;
    if (s.window_w > 10000) s.window_w = 10000;
    if (s.window_h < 480) s.window_h = 480;
    if (s.window_h > 10000) s.window_h = 10000;
    if (s.window_x < -32000 || s.window_x > 32000) s.window_x = -1;
    if (s.window_y < -32000 || s.window_y > 32000) s.window_y = -1;
    if (s.view_mode < 0 || s.view_mode >= static_cast<int>(ViewMode::Count)) s.view_mode = static_cast<int>(ViewMode::Tiles);
    if (s.sort_field < 0 || s.sort_field >= static_cast<int>(SortField::Count)) s.sort_field = 0;
    if (s.sort_dir < 0 || s.sort_dir > 1) s.sort_dir = 0;
    if (s.group_field < 0 || s.group_field >= static_cast<int>(GroupField::Count)) s.group_field = 0;
    if (s.nav_pane_width < 160) s.nav_pane_width = 160;
    if (s.nav_pane_width > 420) s.nav_pane_width = 420;
    if (s.nav_font_size < 12) s.nav_font_size = 12;
    if (s.nav_font_size > 14) s.nav_font_size = 14;
    if (s.main_font_size < 12) s.main_font_size = 12;
    if (s.main_font_size > 15) s.main_font_size = 15;
    if (s.menu_font_size < 13) s.menu_font_size = 13;
    if (s.menu_font_size > 15) s.menu_font_size = 15;
    if (s.chrome_font_size < 12) s.chrome_font_size = 12;
    if (s.chrome_font_size > 15) s.chrome_font_size = 15;
    if (s.thispc_usage_height < 140) s.thispc_usage_height = 140;
    if (s.thispc_usage_height > 520) s.thispc_usage_height = 520;
    if (s.pane_width < 220) s.pane_width = 220;
    if (s.pane_width > 640) s.pane_width = 640;
    if (s.preview_pane_width < 220) s.preview_pane_width = 220;
    if (s.preview_pane_width > 640) s.preview_pane_width = 640;
    if (s.theme_mode < 0 || s.theme_mode > 2) s.theme_mode = 0;
    if (s.tabs.size() > 24) s.tabs.resize(24);
    if (s.pinned.size() > 24) s.pinned.resize(24);
    if (s.active_tab < 0) s.active_tab = 0;
    if (!s.tabs.empty() && s.active_tab >= static_cast<int>(s.tabs.size()))
        s.active_tab = static_cast<int>(s.tabs.size()) - 1;
    if (s.tabs.empty())
        s.active_tab = 0;
    const int col_count = static_cast<int>(ColumnId::Count);
    auto valid_col = [&](int v) { return v >= 0 && v < col_count; };
    const std::vector<ColumnPref> defaults = default_column_prefs();
    std::vector<ColumnPref> columns;
    for (const ColumnPref& in : s.columns) {
        if (!valid_col(in.id))
            continue;
        if (std::find_if(columns.begin(), columns.end(),
                         [&](const ColumnPref& c) { return c.id == in.id; }) != columns.end())
            continue;
        ColumnPref p = in;
        const ColumnId cid = static_cast<ColumnId>(p.id);
        if (p.width <= 0)
            p.width = column_default_width(cid);
        p.width = std::clamp(p.width, column_min_width(cid), 1200);
        if (p.id == static_cast<int>(ColumnId::Name))
            p.visible = true;
        columns.push_back(p);
    }
    for (const ColumnPref& def : defaults) {
        if (std::find_if(columns.begin(), columns.end(),
                         [&](const ColumnPref& c) { return c.id == def.id; }) == columns.end())
            columns.push_back(def);
    }
    for (ColumnPref& p : columns) {
        if (p.id == static_cast<int>(ColumnId::Name))
            p.visible = true;
    }
    migrate_column_order(columns);
    s.columns = std::move(columns);
}

std::wstring settings_serialize(const Settings& input)
{
    Settings s = input;
    settings_clamp(s);
    auto b = [](bool v) { return v ? 1 : 0; };
    std::wstring out;
    auto line = [&](const std::wstring& key, const std::wstring& value) {
        out += key + L"=" + value + L"\r\n";
    };
    line(L"window_x", std::to_wstring(s.window_x));
    line(L"window_y", std::to_wstring(s.window_y));
    line(L"window_w", std::to_wstring(s.window_w));
    line(L"window_h", std::to_wstring(s.window_h));
    line(L"maximized", std::to_wstring(b(s.maximized)));
    line(L"view_mode", std::to_wstring(s.view_mode));
    line(L"sort_field", std::to_wstring(s.sort_field));
    line(L"sort_dir", std::to_wstring(s.sort_dir));
    line(L"group_field", std::to_wstring(s.group_field));
    line(L"show_hidden", std::to_wstring(b(s.show_hidden)));
    line(L"show_extensions", std::to_wstring(b(s.show_extensions)));
    line(L"hide_os_files", std::to_wstring(b(s.hide_os_files)));
    line(L"always_show_icons", std::to_wstring(b(s.always_show_icons)));
    line(L"single_click", std::to_wstring(b(s.single_click)));
    line(L"open_new_window", std::to_wstring(b(s.open_new_window)));
    line(L"full_path_title", std::to_wstring(b(s.full_path_title)));
    line(L"show_nav_pane", std::to_wstring(b(s.show_nav_pane)));
    line(L"compact_view", std::to_wstring(b(s.compact_view)));
    line(L"item_check_boxes", std::to_wstring(b(s.item_check_boxes)));
    line(L"context_menu_modern", std::to_wstring(b(s.context_menu_modern)));
    line(L"show_in_explorer_entry", std::to_wstring(b(s.show_in_explorer_entry)));
    line(L"details_pane", std::to_wstring(b(s.details_pane)));
    line(L"preview_pane", std::to_wstring(b(s.preview_pane)));
    line(L"show_in_taskbar", std::to_wstring(b(s.show_in_taskbar)));
    line(L"restore_tabs_on_startup", std::to_wstring(b(s.restore_tabs_on_startup)));
    line(L"nav_pane_width", std::to_wstring(s.nav_pane_width));
    line(L"nav_font_size", std::to_wstring(s.nav_font_size));
    line(L"main_font_size", std::to_wstring(s.main_font_size));
    line(L"menu_font_size", std::to_wstring(s.menu_font_size));
    line(L"chrome_font_size", std::to_wstring(s.chrome_font_size));
    line(L"thispc_usage_open", std::to_wstring(b(s.thispc_usage_open)));
    line(L"thispc_usage_height", std::to_wstring(s.thispc_usage_height));
    line(L"pane_width", std::to_wstring(s.pane_width));
    line(L"preview_pane_width", std::to_wstring(s.preview_pane_width));
    line(L"theme_mode", std::to_wstring(s.theme_mode));
    line(L"active_tab", std::to_wstring(s.active_tab));
    for (size_t i = 0; i < s.columns.size(); ++i) {
        const ColumnPref& c = s.columns[i];
        line(L"column" + std::to_wstring(i), std::to_wstring(c.id) + L"," + std::to_wstring(c.width) +
                                                   L"," + (c.visible ? L"1" : L"0"));
    }
    for (size_t i = 0; i < s.tabs.size(); ++i)
        line(L"tab" + std::to_wstring(i), s.tabs[i]);
    for (size_t i = 0; i < s.pinned.size(); ++i)
        line(L"pin" + std::to_wstring(i), s.pinned[i]);
    std::wstring removed;
    for (size_t i = 0; i < s.quick_removed_defaults.size(); ++i) {
        if (i)
            removed += L",";
        removed += std::to_wstring(s.quick_removed_defaults[i]);
    }
    line(L"quick_removed", removed);
    return out;
}

Settings settings_parse(const std::wstring& text)
{
    Settings s;
    std::vector<std::pair<int, std::wstring>> tabs;
    std::vector<std::pair<int, std::wstring>> pins;
    std::vector<std::pair<int, std::wstring>> column_lines;
    auto parse_int_csv = [](const std::wstring& v) {
        std::vector<int> out;
        size_t p = 0;
        while (p <= v.size()) {
            const size_t comma = v.find(L',', p);
            const size_t end = comma == std::wstring::npos ? v.size() : comma;
            const std::wstring part = trim(v.substr(p, end - p));
            if (!part.empty()) {
                wchar_t* tail = nullptr;
                const long parsed = wcstol(part.c_str(), &tail, 10);
                if (tail != part.c_str() && *tail == 0)
                    out.push_back(static_cast<int>(parsed));
            }
            if (comma == std::wstring::npos)
                break;
            p = comma + 1;
        }
        return out;
    };
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find(L'\n', pos);
        if (eol == std::wstring::npos)
            eol = text.size();
        const std::wstring line = trim(text.substr(pos, eol - pos));
        pos = eol + 1;
        if (line.empty() || line[0] == L'#' || line[0] == L';')
            continue;
        const size_t eq = line.find(L'=');
        if (eq == std::wstring::npos)
            continue;
        const std::wstring key = to_lower(trim(line.substr(0, eq)));
        const std::wstring value = trim(line.substr(eq + 1));
        auto to_int = [](const std::wstring& v, int fallback) {
            if (v.empty())
                return fallback;
            wchar_t* end = nullptr;
            const long parsed = wcstol(v.c_str(), &end, 10);
            if (end == v.c_str() || *end != 0)
                return fallback;
            if (parsed < -1000000 || parsed > 1000000)
                return fallback;
            return static_cast<int>(parsed);
        };
        if (key.compare(0, 3, L"tab") == 0 && key.size() > 3) {
            const int idx = to_int(key.substr(3), -1);
            if (idx >= 0 && !value.empty())
                tabs.emplace_back(idx, value);
            continue;
        }
        if (key.compare(0, 3, L"pin") == 0 && key.size() > 3) {
            const int idx = to_int(key.substr(3), -1);
            if (idx >= 0 && !value.empty())
                pins.emplace_back(idx, value);
            continue;
        }
        if (key.compare(0, 6, L"column") == 0 && key.size() > 6) {
            const int idx = to_int(key.substr(6), -1);
            if (idx >= 0 && !value.empty())
                column_lines.emplace_back(idx, value);
            continue;
        }
        if (key == L"window_x") s.window_x = to_int(value, s.window_x);
        else if (key == L"window_y") s.window_y = to_int(value, s.window_y);
        else if (key == L"window_w") s.window_w = to_int(value, s.window_w);
        else if (key == L"window_h") s.window_h = to_int(value, s.window_h);
        else if (key == L"maximized") s.maximized = to_int(value, 0) != 0;
        else if (key == L"view_mode") s.view_mode = to_int(value, s.view_mode);
        else if (key == L"sort_field") s.sort_field = to_int(value, s.sort_field);
        else if (key == L"sort_dir") s.sort_dir = to_int(value, s.sort_dir);
        else if (key == L"group_field") s.group_field = to_int(value, s.group_field);
        else if (key == L"show_hidden") s.show_hidden = to_int(value, 0) != 0;
        else if (key == L"show_extensions") s.show_extensions = to_int(value, 0) != 0;
        else if (key == L"hide_os_files") s.hide_os_files = to_int(value, 1) != 0;
        else if (key == L"always_show_icons") s.always_show_icons = to_int(value, 0) != 0;
        else if (key == L"single_click") s.single_click = to_int(value, 0) != 0;
        else if (key == L"open_new_window") s.open_new_window = to_int(value, 0) != 0;
        else if (key == L"full_path_title") s.full_path_title = to_int(value, 0) != 0;
        else if (key == L"show_nav_pane") s.show_nav_pane = to_int(value, 1) != 0;
        else if (key == L"compact_view") s.compact_view = to_int(value, 0) != 0;
        else if (key == L"item_check_boxes") s.item_check_boxes = to_int(value, 0) != 0;
        else if (key == L"context_menu_modern") s.context_menu_modern = to_int(value, 1) != 0;
        else if (key == L"show_in_explorer_entry") s.show_in_explorer_entry = to_int(value, 1) != 0;
        else if (key == L"details_pane") s.details_pane = to_int(value, 0) != 0;
        else if (key == L"preview_pane") s.preview_pane = to_int(value, 0) != 0;
        else if (key == L"show_in_taskbar") s.show_in_taskbar = to_int(value, 1) != 0;
        else if (key == L"restore_tabs_on_startup") s.restore_tabs_on_startup = to_int(value, 1) != 0;
        else if (key == L"nav_pane_width") s.nav_pane_width = to_int(value, s.nav_pane_width);
        else if (key == L"nav_font_size") s.nav_font_size = to_int(value, s.nav_font_size);
        else if (key == L"main_font_size") s.main_font_size = to_int(value, s.main_font_size);
        else if (key == L"menu_font_size") s.menu_font_size = to_int(value, s.menu_font_size);
        else if (key == L"chrome_font_size") s.chrome_font_size = to_int(value, s.chrome_font_size);
        else if (key == L"thispc_usage_open") s.thispc_usage_open = to_int(value, 0) != 0;
        else if (key == L"thispc_usage_height") s.thispc_usage_height = to_int(value, s.thispc_usage_height);
        else if (key == L"nav_width") s.nav_pane_width = to_int(value, s.nav_pane_width);  // legacy key
        else if (key == L"pane_width") s.pane_width = to_int(value, s.pane_width);
        else if (key == L"preview_pane_width") s.preview_pane_width = to_int(value, s.preview_pane_width);
        else if (key == L"theme_mode") s.theme_mode = to_int(value, s.theme_mode);
        else if (key == L"active_tab") s.active_tab = to_int(value, s.active_tab);
        else if (key == L"quick_removed") {
            s.quick_model = true;
            for (int v : parse_int_csv(value)) {
                if (v >= 0 && v < 8)
                    s.quick_removed_defaults.push_back(v);
            }
        }
    }
    std::sort(column_lines.begin(), column_lines.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    if (!column_lines.empty()) {
        s.columns.clear();
        for (const auto& item : column_lines) {
            const std::vector<int> parts = parse_int_csv(item.second);
            if (parts.size() < 3)
                continue;
            ColumnPref p;
            p.id = parts[0];
            p.width = parts[1];
            p.visible = parts[2] != 0;
            s.columns.push_back(p);
        }
    }
    std::sort(tabs.begin(), tabs.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& item : tabs)
        s.tabs.push_back(item.second);
    std::sort(pins.begin(), pins.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& item : pins)
        s.pinned.push_back(item.second);
    settings_clamp(s);
    return s;
}

}  // namespace core
