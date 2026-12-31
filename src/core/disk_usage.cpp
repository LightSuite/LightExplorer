#include "core/disk_usage.h"

#include <algorithm>
#include <cmath>
#include <functional>

namespace core {

const wchar_t* file_category_name(FileCategory category)
{
    switch (category) {
    case FileCategory::System: return L"System files";
    case FileCategory::Games: return L"Games & game data";
    case FileCategory::Images: return L"Images";
    case FileCategory::Music: return L"Music";
    case FileCategory::Videos: return L"Videos";
    case FileCategory::Documents: return L"Documents";
    case FileCategory::Archives: return L"Archives (zip/rar/7z)";
    case FileCategory::DiskImages: return L"Disk images (iso/vhd)";
    case FileCategory::Development: return L"Development";
    case FileCategory::Design: return L"Design & Adobe";
    case FileCategory::Other: return L"Other";
    default: return L"Other";
    }
}

FileCategory classify_file_category(const std::wstring& file_name)
{
    const size_t dot = file_name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot + 1 >= file_name.size())
        return FileCategory::Other;
    std::wstring ext = file_name.substr(dot);
    for (wchar_t& c : ext)
        if (c >= L'A' && c <= L'Z')
            c = static_cast<wchar_t>(c - L'A' + L'a');
    auto is = [&](std::initializer_list<const wchar_t*> list) {
        for (const wchar_t* e : list)
            if (ext == e)
                return true;
        return false;
    };
    if (is({ L".jpg", L".jpeg", L".png", L".gif", L".bmp", L".webp", L".tif", L".tiff",
             L".heic", L".heif", L".avif", L".ico", L".raw", L".cr2", L".nef", L".dds" }))
        return FileCategory::Images;
    if (is({ L".mp3", L".flac", L".wav", L".m4a", L".aac", L".ogg", L".opus", L".wma", L".mid",
             L".midi", L".aiff", L".ape" }))
        return FileCategory::Music;
    if (is({ L".mp4", L".mkv", L".avi", L".mov", L".wmv", L".webm", L".m4v", L".mpg", L".mpeg",
             L".ts", L".m2ts", L".flv", L".3gp" }))
        return FileCategory::Videos;
    if (is({ L".psd", L".psb", L".ai", L".eps", L".indd", L".idml", L".xd", L".fig", L".sketch",
             L".afdesign", L".afphoto", L".afpub", L".blend", L".c4d", L".max", L".ma", L".mb",
             L".fbx", L".stl", L".3mf", L".glb", L".gltf", L".svg", L".cdr", L".ase",
             L".kra", L".ora", L".aep", L".prproj", L".drp", L".veg", L".flp", L".als",
             L".band", L".aup3", L".dwg", L".dxf", L".step", L".stp", L".iges", L".igs" }))
        return FileCategory::Design;
    if (is({ L".c", L".h", L".cc", L".cpp", L".cxx", L".hpp", L".hh", L".cs", L".vb", L".fs",
             L".java", L".class", L".jar", L".war", L".kt", L".kts", L".scala", L".groovy",
             L".gradle", L".py", L".pyc", L".pyo", L".whl", L".rb", L".php", L".go", L".rs",
             L".swift", L".m", L".mm", L".lua", L".pl", L".r", L".dart", L".js", L".jsx",
             L".ts", L".tsx", L".vue", L".svelte", L".html", L".htm", L".css", L".scss",
             L".sass", L".less", L".sql", L".json", L".xml", L".yaml", L".yml", L".toml",
             L".sh", L".bash", L".zsh", L".bat", L".cmd", L".ps1", L".sln", L".vcxproj",
             L".csproj", L".fsproj", L".vbproj", L".xcodeproj", L".pbxproj", L".cmake",
             L".mk", L".make", L".dockerfile", L".obj", L".o", L".a", L".lib", L".pdb", L".so",
             L".dylib", L".rel", L".pyi", L".ipynb", L".lock" }))
        return FileCategory::Development;
    if (is({ L".pdf", L".doc", L".docx", L".xls", L".xlsx", L".ppt", L".pptx", L".txt", L".md",
             L".csv", L".rtf", L".odt", L".ods", L".odp", L".epub", L".log", L".ini",
             L".cfg" }))
        return FileCategory::Documents;
    if (is({ L".zip", L".rar", L".7z", L".tar", L".gz", L".bz2", L".xz", L".cab", L".lzma",
             L".zst", L".tgz", L".pak", L".arc", L".bundle", L".apk", L".xapk" }))
        return FileCategory::Archives;
    if (is({ L".ucas", L".utoc", L".rpf", L".ytd", L".awc", L".gxt2", L".assets", L".ress",
             L".resource", L".unity3d", L".uasset", L".umap", L".vpk", L".vtf", L".vmt",
             L".bsp", L".bsa", L".ba2", L".esp", L".esm", L".esl", L".cpk", L".psarc",
             L".pck", L".big", L".sga", L".forge", L".wad", L".gcf", L".ncf", L".acf",
             L".obb", L".nsp", L".xci", L".cia", L".nds", L".3ds", L".astc", L".ktx",
             L".ktx2" }))
        return FileCategory::Games;
    if (is({ L".iso", L".img", L".vhd", L".vhdx", L".vmdk", L".wim", L".esd", L".dmg",
             L".nrg", L".mds", L".mdf" }))
        return FileCategory::DiskImages;
    if (is({ L".exe", L".dll", L".sys", L".msi", L".mui", L".cpl", L".ocx", L".drv", L".cat",
             L".inf", L".scr", L".com", L".appx", L".msix" }))
        return FileCategory::System;
    return FileCategory::Other;
}

namespace {

struct Rect {
    double x = 0, y = 0, w = 0, h = 0;
};

double worst_ratio(const std::vector<double>& sizes, size_t begin, size_t end, double side)
{
    double sum = 0, mx = 0, mn = 1e300;
    for (size_t i = begin; i < end; ++i) {
        sum += sizes[i];
        mx = std::max(mx, sizes[i]);
        mn = std::min(mn, sizes[i]);
    }
    if (sum <= 0 || side <= 0)
        return 1e300;
    const double side2 = side * side;
    const double sum2 = sum * sum;
    return std::max((side2 * mx) / sum2, sum2 / (side2 * mn));
}

constexpr size_t kMaxChildrenPerNode = 12;

// Collects the visible children of n sorted by size. When a folder has too many direct
// children, everything past the top 11 is folded into one synthetic "Other (N items)" tile
// so the treemap stays readable and bounded without allocating more than one extra node.
void collect_children(const DiskUsageNode& n, std::vector<DiskUsageNode>& storage,
                      std::vector<const DiskUsageNode*>& out)
{
    out.clear();
    std::vector<const DiskUsageNode*> raw;
    raw.reserve(n.children.size());
    for (const DiskUsageNode& c : n.children)
        if (c.size > 0)
            raw.push_back(&c);
    std::sort(raw.begin(), raw.end(), [](const DiskUsageNode* a, const DiskUsageNode* b) {
        if (a->size != b->size)
            return a->size > b->size;
        return a->name < b->name;
    });
    if (raw.size() <= kMaxChildrenPerNode) {
        out = std::move(raw);
        return;
    }
    const size_t keep = kMaxChildrenPerNode - 1;
    uint64_t other_size = 0;
    uint64_t other_files = 0;
    for (size_t i = keep; i < raw.size(); ++i) {
        other_size += raw[i]->size;
        other_files += raw[i]->file_count;
    }
    storage.reserve(1);
    DiskUsageNode other;
    other.name = L"Other (" + std::to_wstring(raw.size() - keep) + L" items)";
    other.path = n.path;
    other.size = other_size;
    other.file_count = other_files;
    other.is_dir = true;
    other.category = FileCategory::Other;
    storage.push_back(std::move(other));
    out.reserve(kMaxChildrenPerNode);
    for (size_t i = 0; i < keep; ++i)
        out.push_back(raw[i]);
    out.push_back(&storage.back());
}

void layout_items(const std::vector<const DiskUsageNode*>& items,
                  const std::vector<double>& sizes, Rect r, int depth, size_t max_cells,
                  std::vector<TreemapCell>& out);

void layout_one(const DiskUsageNode& n, Rect r, int depth, size_t max_cells,
                std::vector<TreemapCell>& out)
{
    if (out.size() >= max_cells)
        return;
    // Subdivide directory tiles only while the cell is still comfortably readable.
    if (n.is_dir && !n.children.empty() && r.w >= 48 && r.h >= 36 && depth < 5 &&
        out.size() < max_cells) {
        std::vector<DiskUsageNode> grouped;
        std::vector<const DiskUsageNode*> kids;
        collect_children(n, grouped, kids);
        if (!kids.empty()) {
            std::vector<double> ks;
            ks.reserve(kids.size());
            for (const DiskUsageNode* k : kids)
                ks.push_back(static_cast<double>(k->size));
            layout_items(kids, ks, r, depth + 1, max_cells, out);
            return;
        }
    }
    if (out.size() >= max_cells)
        return;
    TreemapCell cell;
    cell.left = static_cast<int>(std::lround(r.x));
    cell.top = static_cast<int>(std::lround(r.y));
    cell.right = std::max(cell.left + 1, static_cast<int>(std::lround(r.x + r.w)));
    cell.bottom = std::max(cell.top + 1, static_cast<int>(std::lround(r.y + r.h)));
    // Drop sub-2px slivers: they cannot show paint or labels and only add noise.
    if (cell.right - cell.left < 2 || cell.bottom - cell.top < 2)
        return;
    cell.name = n.name;
    cell.path = n.path;
    cell.size = n.size;
    cell.file_count = n.file_count;
    cell.depth = depth;
    cell.is_dir = n.is_dir;
    cell.is_files = n.is_files;
    cell.category = n.category;
    out.push_back(std::move(cell));
}

void layout_items(const std::vector<const DiskUsageNode*>& items,
                  const std::vector<double>& sizes, Rect r, int depth, size_t max_cells,
                  std::vector<TreemapCell>& out)
{
    if (items.empty() || r.w <= 0.5 || r.h <= 0.5 || out.size() >= max_cells)
        return;
    if (items.size() == 1) {
        layout_one(*items[0], r, depth, max_cells, out);
        return;
    }

    const double total = [&] {
        double s = 0;
        for (double v : sizes) s += v;
        return s;
    }();
    if (total <= 0)
        return;

    size_t pos = 0;
    double remaining = total;
    while (pos < items.size() && out.size() < max_cells) {
        const double side = std::min(r.w, r.h);
        size_t row_end = pos + 1;
        double best = worst_ratio(sizes, pos, row_end, side);
        while (row_end < items.size()) {
            const double next = worst_ratio(sizes, pos, row_end + 1, side);
            if (next > best)
                break;
            best = next;
            ++row_end;
        }
        double row_sum = 0;
        for (size_t i = pos; i < row_end; ++i)
            row_sum += sizes[i];
        if (row_sum <= 0)
            break;
        const double thickness = (row_sum / std::max(1e-9, remaining)) * (r.w * r.h) / side;
        bool vertical_column = r.w >= r.h;
        double offset = 0;
        for (size_t i = pos; i < row_end && out.size() < max_cells; ++i) {
            const double share = sizes[i] / row_sum;
            Rect cell = r;
            if (vertical_column) {
                cell.x = r.x;
                cell.w = thickness;
                cell.y = r.y + r.h * (offset / row_sum);
                cell.h = r.h * share;
            } else {
                cell.y = r.y;
                cell.h = thickness;
                cell.x = r.x + r.w * (offset / row_sum);
                cell.w = r.w * share;
            }
            offset += sizes[i];
            layout_one(*items[i], cell, depth + 1, max_cells, out);
        }
        if (vertical_column) {
            r.x += thickness;
            r.w -= thickness;
        } else {
            r.y += thickness;
            r.h -= thickness;
        }
        remaining -= row_sum;
        pos = row_end;
    }
}

} // namespace

std::vector<TreemapCell> treemap_layout(const DiskUsageTree& tree, int width, int height,
                                        size_t max_cells)
{
    std::vector<TreemapCell> out;
    if (width <= 2 || height <= 2 || max_cells == 0)
        return out;
    const DiskUsageNode* root = &tree.root_node;
    if (!tree.ok && root->children.empty() && root->size == 0)
        return out;

    std::vector<DiskUsageNode> grouped;
    std::vector<const DiskUsageNode*> items;
    if (!root->children.empty())
        collect_children(*root, grouped, items);
    if (items.empty()) {
        // Root only (or empty tree): a single cell keeps the panel informative.
        TreemapCell cell;
        cell.left = 0;
        cell.top = 0;
        cell.right = width;
        cell.bottom = height;
        cell.name = root->name.empty() ? tree.root : root->name;
        cell.path = root->path.empty() ? tree.root : root->path;
        cell.size = root->size;
        cell.file_count = root->file_count;
        cell.depth = 0;
        cell.is_dir = true;
        cell.category = root->category;
        out.push_back(std::move(cell));
        return out;
    }
    std::vector<double> sizes;
    sizes.reserve(items.size());
    for (const DiskUsageNode* n : items)
        sizes.push_back(static_cast<double>(n->size));
    layout_items(items, sizes, Rect{ 0, 0, static_cast<double>(width), static_cast<double>(height) },
                 0, max_cells, out);
    return out;
}

} // namespace core
