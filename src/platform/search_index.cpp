#include "platform/search_index.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "core/model.h"

namespace platform {

namespace {

constexpr size_t kMaxIndexEntries = 200000;  // bounded memory for very large trees
constexpr size_t kMaxIndexDirs = 50000;
constexpr size_t kMaxCachedIndexes = 6;
constexpr int kInitialBatch = 24;            // fast first results
constexpr int kMaxBatch = 2048;

struct Index {
    std::mutex mu;
    std::condition_variable cv;
    std::wstring folder;
    std::wstring query_key;
    bool show_hidden = false;
    std::vector<core::FileEntry> entries;
    bool complete = false;
    bool cancelled = false;
    bool truncated = false;
    bool building = false;
    std::shared_ptr<core::CancelToken> build_token;
    uint64_t last_use = 0;
    int active_queries = 0;
};

uint64_t filetime_u64(const FILETIME& ft)
{
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

core::FileEntry make_index_entry(const std::wstring& dir, const WIN32_FIND_DATAW& fd)
{
    core::FileEntry e;
    e.name = fd.cFileName;
    e.path = core::join_path(dir, e.name);
    e.attrs = fd.dwFileAttributes;
    e.is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    e.is_hidden = (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0;
    e.size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
    e.mtime = filetime_u64(fd.ftLastWriteTime);
    e.ctime = filetime_u64(fd.ftCreationTime);
    e.type_name = core::type_name_for(e.name, e.is_dir);
    e.is_image = !e.is_dir && core::is_image_file(e.name);
    e.is_text = !e.is_dir && core::is_text_file(e.name);
    return e;
}

void run_build(std::shared_ptr<Index> idx)
{
    auto token = idx->build_token;
    std::vector<std::wstring> queue;
    queue.push_back(idx->folder);
    size_t head = 0;
    size_t queued_dirs = 1;
    std::vector<core::FileEntry> pending;
    pending.reserve(256);
    auto flush = [&]() {
        if (pending.empty())
            return;
        {
            std::lock_guard<std::mutex> lock(idx->mu);
            if (idx->cancelled || token->cancelled.load())
                return;
            idx->entries.insert(idx->entries.end(), std::make_move_iterator(pending.begin()),
                                std::make_move_iterator(pending.end()));
        }
        pending.clear();
        idx->cv.notify_all();
    };

    while (head < queue.size() && !token->cancelled.load()) {
        const std::wstring dir = queue[head++];
        const std::wstring pattern = core::join_path(dir, L"*");
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                       FIND_FIRST_EX_LARGE_FETCH);
        if (find == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
                continue;
            const bool hidden = (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0;
            if (hidden && !idx->show_hidden)
                continue;
            // Never follow reparse points (symlinks/junctions) or mount points: avoids loops,
            // network stalls and duplicate results.
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
                continue;
            core::FileEntry entry = make_index_entry(dir, fd);
            pending.push_back(entry);
            if (entry.is_dir && queued_dirs < kMaxIndexDirs) {
                queue.push_back(entry.path);
                ++queued_dirs;
            }
            {
                std::lock_guard<std::mutex> lock(idx->mu);
                if (idx->entries.size() + pending.size() >= kMaxIndexEntries) {
                    idx->truncated = true;
                    break;
                }
            }
            if (pending.size() >= 256) {
                flush();
                if (token->cancelled.load())
                    break;
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
        flush();
    }
    flush();
    {
        std::lock_guard<std::mutex> lock(idx->mu);
        idx->building = false;
        idx->complete = true;
        if (token->cancelled.load() || idx->cancelled)
            idx->entries.clear();
    }
    idx->cv.notify_all();
}

}  // namespace

struct SearchEngine::Impl {
    Dispatch dispatch;
    std::mutex mu;
    std::unordered_map<std::wstring, std::shared_ptr<Index>> indexes;
    bool shutdown = false;
};

SearchEngine::SearchEngine(Dispatch dispatch) : impl_(std::make_shared<Impl>())
{
    impl_->dispatch = std::move(dispatch);
}

SearchEngine::~SearchEngine()
{
    shutdown();
}

void SearchEngine::shutdown()
{
    std::vector<std::shared_ptr<Index>> all;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->shutdown)
            return;
        impl_->shutdown = true;
        for (auto& kv : impl_->indexes)
            all.push_back(kv.second);
        impl_->indexes.clear();
    }
    for (auto& idx : all) {
        {
            std::lock_guard<std::mutex> lock(idx->mu);
            idx->cancelled = true;
            if (idx->build_token)
                idx->build_token->cancelled.store(true);
        }
        idx->cv.notify_all();
    }
}

bool SearchEngine::windows_search_available() const
{
    // Optional Windows Search provider probe (SystemIndex service). The cached directory-walk
    // index is the primary deterministic path; this probe lets callers/telemetry know whether
    // the system catalog could be used as a complement on machines where the service is active.
    HKEY key = nullptr;
    bool available = false;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows Search", 0, KEY_READ, &key) ==
        ERROR_SUCCESS) {
        DWORD value = 0, bytes = sizeof(value), type = 0;
        if (RegQueryValueExW(key, L"SetupCompletedSuccessfully", nullptr, &type, reinterpret_cast<BYTE*>(&value),
                             &bytes) == ERROR_SUCCESS &&
            type == REG_DWORD)
            available = value != 0;
        RegCloseKey(key);
    }
    return available;
}

std::shared_ptr<core::CancelToken> SearchEngine::request_search(
    const std::wstring& folder, const std::wstring& query, bool show_hidden, uint64_t generation,
    std::function<void(core::SearchResult)> done)
{
    auto token = std::make_shared<core::CancelToken>();
    const std::wstring norm_folder = core::normalize_path_lexical(folder);
    const std::wstring cache_key = core::to_lower(norm_folder) + (show_hidden ? L"|h" : L"|v");
    std::shared_ptr<Index> idx;
    bool start_build = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->shutdown) {
            token->cancelled.store(true);
            return token;
        }
        auto it = impl_->indexes.find(cache_key);
        if (it == impl_->indexes.end()) {
            idx = std::make_shared<Index>();
            idx->folder = norm_folder;
            idx->query_key = cache_key;
            idx->show_hidden = show_hidden;
            idx->building = true;
            idx->build_token = std::make_shared<core::CancelToken>();
            impl_->indexes[cache_key] = idx;
            start_build = true;
        } else {
            idx = it->second;
        }
        idx->last_use = GetTickCount64();
        // LRU: keep memory bounded by evicting completed idle indexes.
        if (impl_->indexes.size() > kMaxCachedIndexes) {
            std::vector<std::pair<uint64_t, std::wstring>> idle;
            for (const auto& kv : impl_->indexes) {
                if (kv.first == cache_key)
                    continue;
                std::lock_guard<std::mutex> ilock(kv.second->mu);
                if (kv.second->complete && kv.second->active_queries == 0)
                    idle.push_back({ kv.second->last_use, kv.first });
            }
            std::sort(idle.begin(), idle.end());
            while (impl_->indexes.size() > kMaxCachedIndexes && !idle.empty()) {
                impl_->indexes.erase(idle.front().second);
                idle.erase(idle.begin());
            }
        }
    }
    if (start_build) {
        std::thread([idx]() { run_build(idx); }).detach();
    }
    auto dispatch = impl_->dispatch;
    std::thread([idx, token, query, show_hidden, generation, dispatch, done]() {
        bool cache_hit = false;
        {
            std::lock_guard<std::mutex> lock(idx->mu);
            cache_hit = idx->complete;
            idx->active_queries++;
            idx->last_use = GetTickCount64();
        }
        const uint64_t start = GetTickCount64();
        size_t next = 0;
        int batch = 0;
        int target = kInitialBatch;
        bool emitted_first = false;
        bool emitted_done = false;
        while (!token->cancelled.load()) {
            std::vector<core::FileEntry> batch_entries;
            bool complete = false;
            bool cancelled = false;
            size_t indexed = 0;
            {
                std::unique_lock<std::mutex> lock(idx->mu);
                while (!token->cancelled.load() && !idx->cancelled && !idx->complete &&
                       next >= idx->entries.size()) {
                    idx->cv.wait_for(lock, std::chrono::milliseconds(20));
                }
                if (token->cancelled.load() || idx->cancelled) {
                    cancelled = true;
                } else {
                    while (next < idx->entries.size() && batch_entries.size() < static_cast<size_t>(target)) {
                        const core::FileEntry& e = idx->entries[next++];
                        if (!show_hidden && e.is_hidden)
                            continue;
                        if (core::matches_filter(e, query, false))
                            batch_entries.push_back(e);
                    }
                    complete = idx->complete;
                    indexed = idx->entries.size();
                }
            }
            if (cancelled)
                break;
            const bool finished = complete && next >= indexed;
            if (batch_entries.empty() && !finished)
                continue;
            core::SearchResult r;
            r.generation = generation;
            r.folder = idx->folder;
            r.query = query;
            r.entries = std::move(batch_entries);
            r.done = finished;
            r.cache_hit = cache_hit;
            r.index_building = !cache_hit;
            r.indexed_entries = indexed;
            r.batch_index = batch;
            r.elapsed_ms = GetTickCount64() - start;
            if (!emitted_first && !r.entries.empty()) {
                emitted_first = true;
                r.first_batch_ms = r.elapsed_ms;
            }
            if (r.done)
                emitted_done = true;
            auto shared_cb = std::make_shared<std::function<void(core::SearchResult)>>(done);
            auto deliver = [shared_cb, r]() {
                if (*shared_cb)
                    (*shared_cb)(r);
            };
            if (dispatch)
                dispatch(deliver);
            else
                deliver();
            if (r.done)
                break;
            ++batch;
            target = std::min(kMaxBatch, target * 3);
        }
        (void)emitted_done;
        {
            std::lock_guard<std::mutex> lock(idx->mu);
            idx->active_queries--;
            idx->last_use = GetTickCount64();
        }
    }).detach();
    return token;
}

void SearchEngine::cancel_search(const std::shared_ptr<core::CancelToken>& token)
{
    if (token)
        token->cancelled.store(true);
}

void SearchEngine::invalidate(const std::wstring& path)
{
    std::vector<std::shared_ptr<Index>> removed;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        for (auto it = impl_->indexes.begin(); it != impl_->indexes.end();) {
            const bool match = path.empty() || core::path_is_within(it->second->folder, path) ||
                               core::path_is_within(path, it->second->folder);
            if (match) {
                removed.push_back(it->second);
                it = impl_->indexes.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& idx : removed) {
        {
            std::lock_guard<std::mutex> lock(idx->mu);
            idx->cancelled = true;
            if (idx->build_token)
                idx->build_token->cancelled.store(true);
        }
        idx->cv.notify_all();
    }
}

}  // namespace platform
