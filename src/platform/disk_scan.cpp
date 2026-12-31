#include "platform/disk_scan.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace platform {

namespace {

constexpr int kMaxStoredDepth = 3;          // root depth 0 -> store down to depth 3
constexpr size_t kMaxStoredDirs = 30000;    // bounded folder nodes (tiny compared to full tree)
constexpr uint64_t kMaxFiles = 2000000;
constexpr uint64_t kMaxDirsScanned = 400000;
constexpr size_t kCatCount = static_cast<size_t>(core::kFileCategoryCount);

struct StoredDir {
    std::wstring name;
    std::wstring path;
    int parent = -1;
    uint64_t files_bytes = 0;
    uint64_t files_count = 0;
    uint64_t subtree_files = 0;
    uint64_t size = 0;
    std::array<uint64_t, kCatCount> cat{};
    std::array<uint64_t, kCatCount> sub_cat{};
    core::FileCategory category = core::FileCategory::Other;
    uint64_t best_child_size = 0;
    core::FileCategory best_child_cat = core::FileCategory::Other;
};

struct Task {
    std::wstring path;
    int owner = 0;
    int depth = 0;
    bool game = false;
};

// Structural/launcher game context (generic store conventions, never per-title names).
bool path_looks_game_context(const std::wstring& path)
{
    std::wstring low = path;
    for (wchar_t& ch : low)
        if (ch >= L'A' && ch <= L'Z')
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
    if (low.find(L'\\') == std::wstring::npos)
        for (wchar_t& ch : low)
            if (ch == L'/')
                ch = L'\\';
    static const wchar_t* const kMarkers[] = {
        L"\\steamapps\\", L"\\workshop\\", L"\\epic games\\", L"\\gog games\\",
        L"\\gog galaxy\\", L"\\xboxgames\\", L"\\riot games\\", L"\\battle.net\\",
        L"\\ubisoft game launcher\\", L"\\ea games\\", L"\\origin games\\",
        L"\\content\\paks\\", L"\\binaries\\win64\\", L"\\engine\\binaries\\", L"\\mods\\",
        L"_data\\", L"\\game\\", L"\\games\\"
    };
    for (const wchar_t* m : kMarkers)
        if (low.find(m) != std::wstring::npos)
            return true;
    return false;
}

std::wstring lower_ext(const wchar_t* file_name)
{
    const wchar_t* name = file_name;
    const wchar_t* dot = nullptr;
    for (const wchar_t* p = name; *p; ++p)
        if (*p == L'.')
            dot = p;
    if (!dot || dot == name)
        return L"(no ext)";
    std::wstring ext(dot);
    if (ext.size() > 12)
        ext.resize(12);
    for (wchar_t& c : ext)
        if (c >= L'A' && c <= L'Z')
            c = static_cast<wchar_t>(c - L'A' + L'a');
    return ext;
}

struct SubDir {
    std::wstring name;
    std::wstring path;
    bool game = false;
};

core::FileCategory best_category(const std::array<uint64_t, kCatCount>& cats)
{
    core::FileCategory best = core::FileCategory::Other;
    uint64_t best_bytes = 0;
    for (size_t c = 0; c < kCatCount; ++c) {
        if (cats[c] > best_bytes) {
            best_bytes = cats[c];
            best = static_cast<core::FileCategory>(c);
        }
    }
    return best;
}

} // namespace

core::DiskUsageTree scan_disk_usage_tree(
    const std::wstring& root, const std::shared_ptr<core::CancelToken>& token,
    const std::function<void(std::function<void()>)>& dispatch,
    const std::function<void(uint64_t, uint64_t)>& progress)
{
    core::DiskUsageTree tree;
    tree.root = root;
    tree.root_node.name = root.size() >= 2 && root[1] == L':' ? root.substr(0, 2) : root;
    tree.root_node.path = root;
    if (root.empty() || root.size() < 3) {
        tree.error = L"No drive selected.";
        return tree;
    }

    std::vector<StoredDir> nodes;
    nodes.reserve(1024);
    {
        StoredDir r;
        r.name = tree.root_node.name;
        r.path = root;
        nodes.push_back(std::move(r));
    }
    std::deque<Task> pending;
    pending.push_back(Task{ root, 0, 0, path_looks_game_context(root) });
    std::mutex qmu;
    std::condition_variable qcv;
    int active = 0;
    std::atomic<bool> truncated{ false };
    std::atomic<uint64_t> entries{ 0 };
    std::atomic<uint64_t> dirs_scanned{ 0 };
    std::atomic<uint64_t> total_bytes{ 0 };
    std::atomic<ULONGLONG> last_progress{ GetTickCount64() };

    unsigned hc = std::thread::hardware_concurrency();
    const int worker_count = static_cast<int>(std::clamp(hc == 0 ? 4u : hc, 2u, 4u));
    struct CatTotals {
        std::array<uint64_t, kCatCount> bytes{};
        std::array<uint64_t, kCatCount> files{};
    };
    std::vector<CatTotals> thread_cats(static_cast<size_t>(worker_count));
    using ExtMap = std::unordered_map<std::wstring, std::pair<uint64_t, uint64_t>>;
    std::vector<ExtMap> thread_exts(static_cast<size_t>(worker_count));
    constexpr size_t kTopFiles = 20;
    std::vector<std::vector<core::LargestFile>> thread_top_files(static_cast<size_t>(worker_count));

    auto worker = [&](int wi) {
        CatTotals& totals = thread_cats[static_cast<size_t>(wi)];
        ExtMap& exts = thread_exts[static_cast<size_t>(wi)];
        std::vector<core::LargestFile>& top_files =
            thread_top_files[static_cast<size_t>(wi)];
        top_files.reserve(kTopFiles);
        while (true) {
            Task task;
            {
                std::unique_lock<std::mutex> lk(qmu);
                while (!token->cancelled.load() && pending.empty() && active > 0)
                    qcv.wait_for(lk, std::chrono::milliseconds(50));
                if (token->cancelled.load())
                    return;
                if (pending.empty() && active == 0) {
                    qcv.notify_all();
                    return;
                }
                task = std::move(pending.front());
                pending.pop_front();
                ++active;
            }
            uint64_t bytes = 0;
            uint64_t files = 0;
            std::array<uint64_t, kCatCount> local_cat{};
            std::vector<SubDir> subdirs;
            if (!token->cancelled.load()) {
                const uint64_t dno = dirs_scanned.fetch_add(1) + 1;
                if (dno > kMaxDirsScanned) {
                    truncated.store(true);
                } else {
                    const std::wstring& dir = task.path;
                    const std::wstring pattern = dir.back() == L'\\' ? dir + L"*" : dir + L"\\*";
                    WIN32_FIND_DATAW fd{};
                    HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd,
                                                   FindExSearchNameMatch, nullptr,
                                                   FIND_FIRST_EX_LARGE_FETCH);
                    if (find != INVALID_HANDLE_VALUE) {
                        do {
                            if (token->cancelled.load())
                                break;
                            if (wcscmp(fd.cFileName, L".") == 0 ||
                                wcscmp(fd.cFileName, L"..") == 0)
                                continue;
                            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
                                continue;
                            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                                const std::wstring child_path =
                                    dir.back() == L'\\' ? dir + fd.cFileName
                                                        : dir + L"\\" + fd.cFileName;
                                SubDir sd;
                                sd.name = fd.cFileName;
                                sd.path = child_path;
                                sd.game = task.game || path_looks_game_context(child_path);
                                subdirs.push_back(std::move(sd));
                            } else {
                                const uint64_t n = entries.fetch_add(1) + 1;
                                if (n > kMaxFiles) {
                                    truncated.store(true);
                                    break;
                                }
                                if ((n & 255u) == 0) {
                                    const ULONGLONG now = GetTickCount64();
                                    ULONGLONG last = last_progress.load();
                                    if (now - last >= 200 &&
                                        last_progress.compare_exchange_strong(last, now)) {
                                        if (progress && dispatch) {
                                            const uint64_t e = entries.load();
                                            const uint64_t b = total_bytes.load();
                                            dispatch([progress, e, b]() { progress(e, b); });
                                        }
                                    }
                                }
                                const uint64_t sz =
                                    (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) |
                                    fd.nFileSizeLow;
                                bytes += sz;
                                ++files;
                                core::FileCategory cat =
                                    core::classify_file_category(fd.cFileName);
                                const std::wstring ext = lower_ext(fd.cFileName);
                                if (task.game &&
                                    (cat == core::FileCategory::Other ||
                                     cat == core::FileCategory::Archives))
                                    cat = core::FileCategory::Games;
                                const size_t ci = static_cast<size_t>(cat);
                                local_cat[ci] += sz;
                                totals.bytes[ci] += sz;
                                totals.files[ci] += 1;
                                auto& e = exts[ext];
                                e.first += sz;
                                e.second += 1;
                                total_bytes.fetch_add(sz);
                                // Keep only the worker-local top 20: the path is built and
                                // allocated only for a file that actually qualifies.
                                if (top_files.size() < kTopFiles ||
                                    sz > top_files.back().size) {
                                    core::LargestFile lf;
                                    lf.path = dir.back() == L'\\' ? dir + fd.cFileName
                                                                 : dir + L"\\" + fd.cFileName;
                                    lf.size = sz;
                                    lf.category = cat;
                                    auto pos = std::lower_bound(
                                        top_files.begin(), top_files.end(), lf,
                                        [](const core::LargestFile& a,
                                           const core::LargestFile& b) {
                                            if (a.size != b.size)
                                                return a.size > b.size;
                                            return a.path < b.path;
                                        });
                                    top_files.insert(pos, std::move(lf));
                                    if (top_files.size() > kTopFiles)
                                        top_files.pop_back();
                                }
                            }
                        } while (FindNextFileW(find, &fd));
                        FindClose(find);
                    }
                }
            }
            {
                std::lock_guard<std::mutex> lk(qmu);
                const bool stored = task.depth <= kMaxStoredDepth;
                if (stored) {
                    StoredDir& rec = nodes[static_cast<size_t>(task.owner)];
                    rec.files_bytes += bytes;
                    rec.files_count += files;
                    for (size_t c = 0; c < kCatCount; ++c)
                        rec.cat[c] += local_cat[c];
                    const int child_depth = task.depth + 1;
                    for (auto& sd : subdirs) {
                        if (token->cancelled.load())
                            break;
                        if (child_depth <= kMaxStoredDepth &&
                            nodes.size() < kMaxStoredDirs) {
                            StoredDir child;
                            child.name = std::move(sd.name);
                            child.path = std::move(sd.path);
                            child.parent = task.owner;
                            const int ni = static_cast<int>(nodes.size());
                            const std::wstring child_path = child.path;
                            nodes.push_back(std::move(child));
                            pending.push_back(Task{ child_path, ni, child_depth, sd.game });
                        } else {
                            // Deeper than stored depth (or cap): scan it but aggregate its
                            // files into the nearest stored ancestor.
                            pending.push_back(Task{ std::move(sd.path), task.owner,
                                                    child_depth, sd.game });
                        }
                    }
                } else {
                    // Deep task: no node allocation; aggregate directly into its owner.
                    StoredDir& rec = nodes[static_cast<size_t>(task.owner)];
                    rec.files_bytes += bytes;
                    rec.files_count += files;
                    for (size_t c = 0; c < kCatCount; ++c)
                        rec.cat[c] += local_cat[c];
                    const int child_depth = task.depth + 1;
                    for (auto& sd : subdirs) {
                        if (token->cancelled.load())
                            break;
                        pending.push_back(Task{ std::move(sd.path), task.owner, child_depth,
                                                sd.game });
                    }
                }
                --active;
                qcv.notify_one();
                if (active == 0 && pending.empty())
                    qcv.notify_all();
            }
        }
    };
    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(worker_count));
    for (int i = 0; i < worker_count; ++i)
        workers.emplace_back(worker, i);
    for (auto& w : workers)
        w.join();

    tree.cancelled = token->cancelled.load();
    tree.truncated = truncated.load();
    tree.entries = entries.load();
    for (size_t c = 0; c < kCatCount; ++c) {
        uint64_t b = 0, f = 0;
        for (const CatTotals& t : thread_cats) {
            b += t.bytes[c];
            f += t.files[c];
        }
        tree.category_bytes[c] = b;
        tree.category_files[c] = f;
    }
    // Merge per-worker extension totals into the top formats list (legend "Exts" view).
    {
        ExtMap merged;
        for (const ExtMap& e : thread_exts)
            for (const auto& kv : e) {
                merged[kv.first].first += kv.second.first;
                merged[kv.first].second += kv.second.second;
            }
        std::vector<core::ExtensionStat> stats;
        stats.reserve(merged.size());
        for (const auto& kv : merged) {
            core::ExtensionStat st;
            st.ext = kv.first;
            st.bytes = kv.second.first;
            st.files = kv.second.second;
            st.category = kv.first == L"(no ext)" ? core::FileCategory::Other
                                                  : core::classify_file_category(L"x" + kv.first);
            stats.push_back(std::move(st));
        }
        std::sort(stats.begin(), stats.end(), [](const core::ExtensionStat& a,
                                                 const core::ExtensionStat& b) {
            if (a.bytes != b.bytes)
                return a.bytes > b.bytes;
            return a.ext < b.ext;
        });
        if (stats.size() > 16)
            stats.resize(16);
        tree.top_extensions = std::move(stats);
    }
    // Merge worker-local largest-file lists (bounded 20 per worker).
    {
        std::vector<core::LargestFile> merged;
        merged.reserve(static_cast<size_t>(worker_count) * kTopFiles);
        for (auto& list : thread_top_files)
            for (core::LargestFile& f : list)
                merged.push_back(std::move(f));
        std::sort(merged.begin(), merged.end(),
                  [](const core::LargestFile& a, const core::LargestFile& b) {
                      if (a.size != b.size)
                          return a.size > b.size;
                      return a.path < b.path;
                  });
        if (merged.size() > kTopFiles)
            merged.resize(kTopFiles);
        tree.top_files = std::move(merged);
    }
    for (StoredDir& r : nodes) {
        r.size = r.files_bytes;
        r.subtree_files = r.files_count;
        r.sub_cat = r.cat;
    }
    for (size_t i = nodes.size(); i-- > 1;) {
        StoredDir& child = nodes[i];
        if (child.parent < 0 || static_cast<size_t>(child.parent) >= nodes.size())
            continue;
        StoredDir& parent = nodes[static_cast<size_t>(child.parent)];
        parent.size += child.size;
        parent.subtree_files += child.subtree_files;
        for (size_t c = 0; c < kCatCount; ++c)
            parent.sub_cat[c] += child.sub_cat[c];
    }
    // Folder/game context inheritance: unknown files under a game-dominated folder become Games.
    std::vector<char> game_inherited(nodes.size(), 0);
    for (size_t i = 0; i < nodes.size(); ++i) {
        nodes[i].category = best_category(nodes[i].sub_cat);
        if (i > 0) {
            const int p = nodes[i].parent;
            game_inherited[i] =
                p >= 0 && (game_inherited[static_cast<size_t>(p)] ||
                           nodes[static_cast<size_t>(p)].category == core::FileCategory::Games);
        }
        if (game_inherited[i] && nodes[i].category == core::FileCategory::Other)
            nodes[i].category = core::FileCategory::Games;
    }
    if (!tree.cancelled) {
        std::vector<core::DiskUsageNode> built(nodes.size());
        for (size_t i = 0; i < nodes.size(); ++i) {
            built[i].name = nodes[i].name;
            built[i].path = nodes[i].path;
            built[i].size = nodes[i].size;
            built[i].file_count = nodes[i].subtree_files;
            built[i].is_dir = true;
            built[i].category = nodes[i].category;
            if (nodes[i].files_count > 0) {
                core::DiskUsageNode files_node;
                // Label the direct-files tile with its parent folder name instead of the
                // anonymous "N files" text; tooltip paints the count and "direct files".
                files_node.name = nodes[i].name;
                files_node.path = nodes[i].path;
                files_node.size = nodes[i].files_bytes;
                files_node.file_count = nodes[i].files_count;
                files_node.is_dir = false;
                files_node.is_files = true;
                files_node.category = nodes[i].category;
                built[i].children.push_back(std::move(files_node));
            }
        }
        for (size_t i = nodes.size(); i-- > 1;) {
            const int p = nodes[i].parent;
            if (p >= 0 && static_cast<size_t>(p) < built.size())
                built[static_cast<size_t>(p)].children.push_back(std::move(built[i]));
        }
        tree.root_node = std::move(built[0]);
        tree.total_bytes = tree.root_node.size;
        tree.ok = true;
    }
    return tree;
}

} // namespace platform
