#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace core {

// File categories used by the disk-usage treemap coloring and the formats legend.
enum class FileCategory {
    System = 0,
    Games,
    Images,
    Music,
    Videos,
    Documents,
    Archives,
    DiskImages,
    Development,
    Design,
    Other,
    Count
};

struct ExtensionStat {
    std::wstring ext;
    uint64_t bytes = 0;
    uint64_t files = 0;
    FileCategory category = FileCategory::Other;
};

struct LargestFile {
    std::wstring path;
    uint64_t size = 0;
    FileCategory category = FileCategory::Other;
};

constexpr int kFileCategoryCount = static_cast<int>(FileCategory::Count);
const wchar_t* file_category_name(FileCategory category);
FileCategory classify_file_category(const std::wstring& file_name);

// Compact disk-usage tree: directory nodes plus one aggregated "Files (N)" leaf per folder
// (individual files are never kept, so memory scales with folders, not file count).
struct DiskUsageNode {
    std::wstring name;
    std::wstring path;
    uint64_t size = 0;
    uint64_t file_count = 0; // direct files for an is_files leaf, recursive total for folders
    bool is_dir = true;
    bool is_files = false; // synthetic direct-files aggregate of the parent folder
    FileCategory category = FileCategory::Other;
    std::vector<DiskUsageNode> children;
};

struct DiskUsageTree {
    std::wstring root;
    DiskUsageNode root_node;
    uint64_t total_bytes = 0;
    uint64_t entries = 0;
    bool ok = false;
    bool cancelled = false;
    bool truncated = false;
    std::wstring error;
    std::array<uint64_t, kFileCategoryCount> category_bytes{};
    std::array<uint64_t, kFileCategoryCount> category_files{};
    std::vector<ExtensionStat> top_extensions; // largest file extensions across the scan
    std::vector<LargestFile> top_files;        // top 20 largest files (path + size only)
};

struct TreemapCell {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
    std::wstring name;
    std::wstring path;
    uint64_t size = 0;
    uint64_t file_count = 0;
    int depth = 0;
    bool is_dir = false;
    bool is_files = false;
    FileCategory category = FileCategory::Other;
};

// Squarified treemap for the area [0,width] x [0,height] (physical px). Cells are sorted by
// size and recursively subdivided while they stay readable; total cells are capped.
std::vector<TreemapCell> treemap_layout(const DiskUsageTree& tree, int width, int height,
                                        size_t max_cells = 400);

} // namespace core
