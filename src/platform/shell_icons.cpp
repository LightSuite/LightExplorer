#include "shell_icons.h"

#include <algorithm>
#include <list>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

#include <objbase.h>

#include "core/model.h"
#include "shell_image.h"
#include "work_pool.h"

namespace platform {

namespace {

constexpr size_t kIconCacheCap = 1024;
constexpr size_t kExtIconByteBudget = 2u * 1024u * 1024u;
constexpr size_t kPathIconByteBudget = 4u * 1024u * 1024u;
constexpr size_t kFailedCap = 2048;

// UI-thread-only bounded LRU cache (map nodes stay valid across inserts/evictions), capped by
// both entry count and total BGRA bytes so large shell icons/folder previews cannot balloon
// the working set.
class IconCache {
public:
    struct Entry {
        core::IconImage image;
        std::list<std::wstring>::iterator order_it;
    };

    explicit IconCache(size_t byte_budget) : byte_budget_(byte_budget) {}

    const core::IconImage* find(const std::wstring& key)
    {
        auto it = map_.find(key);
        if (it == map_.end())
            return nullptr;
        order_.splice(order_.begin(), order_, it->second.order_it);
        return &it->second.image;
    }

    bool contains(const std::wstring& key) const { return map_.find(key) != map_.end(); }

    const core::IconImage* insert(const std::wstring& key, core::IconImage image)
    {
        auto it = map_.find(key);
        if (it != map_.end()) {
            bytes_ -= image_bytes(it->second.image);
            it->second.image = std::move(image);
            bytes_ += image_bytes(it->second.image);
            order_.splice(order_.begin(), order_, it->second.order_it);
        } else {
            order_.push_front(key);
            auto inserted = map_.emplace(key, Entry{ std::move(image), order_.begin() });
            bytes_ += image_bytes(inserted.first->second.image);
        }
        trim();
        auto found = map_.find(key);
        return found == map_.end() ? nullptr : &found->second.image;
    }

private:
    static size_t image_bytes(const core::IconImage& image)
    {
        return image.bgra.size() * sizeof(uint32_t);
    }

    void trim()
    {
        while (!map_.empty() && (map_.size() > kIconCacheCap || bytes_ > byte_budget_)) {
            const std::wstring last = order_.back();
            order_.pop_back();
            auto it = map_.find(last);
            if (it == map_.end())
                continue;
            bytes_ -= image_bytes(it->second.image);
            map_.erase(it);
        }
    }

    size_t byte_budget_ = 0;
    size_t bytes_ = 0;
    std::list<std::wstring> order_;
    std::unordered_map<std::wstring, Entry> map_;
};

struct ProviderState {
    std::function<void(std::function<void()>)> dispatch;
    std::function<void()> invalidate;
    ProviderState()
        : ext_cache(kExtIconByteBudget), path_cache(kPathIconByteBudget),
          folder_cache(512u * 1024u)
    {
    }
    IconCache ext_cache;    // ext|px (in-memory system image list)
    IconCache path_cache;   // icon|path|mtime|px (async shell lookup)
    IconCache folder_cache; // stock Windows 11 folder icon per px
    std::set<std::wstring> pending;
    // Failed lookups retry after a short TTL instead of sticking for the whole session or
    // repeating a synchronous shell call on every paint frame.
    std::unordered_map<std::wstring, ULONGLONG> failed_until;
};
constexpr ULONGLONG kIconFailureRetryMs = 15000;

bool load_path_icon_worker(const std::wstring& path, int px, bool link_overlay, core::IconImage& out)
{
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool ok = shell_image::shell_icon_from_path(path, px, link_overlay, out);
    if (SUCCEEDED(com))
        CoUninitialize();
    return ok;
}

bool load_ext_icon_worker(const std::wstring& name, int px, core::IconImage& out)
{
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool ok = shell_image::shell_icon_from_extension(name, px, out);
    if (SUCCEEDED(com))
        CoUninitialize();
    return ok;
}

class ShellIconProvider : public core::IconProvider {
public:
    explicit ShellIconProvider(std::function<void(std::function<void()>)> dispatch)
    {
        state_ = std::make_shared<ProviderState>();
        state_->dispatch = std::move(dispatch);
    }

    // Paint-safe: cache lookup only for both path-based and extension-keyed icons.
    const core::IconImage* file_icon(const core::FileEntry& entry, int px) override
    {
        if (px <= 0)
            return nullptr;
        if (core::icon_path_based(entry))
            return state_->path_cache.find(core::path_icon_cache_key(entry.path, entry.mtime, px));
        return state_->ext_cache.find(core::ext_icon_cache_key(entry.name, px));
    }

    const core::IconImage* folder_icon(int px) override
    {
        if (px <= 0)
            return nullptr;
        const std::wstring key = L"folder|" + std::to_wstring(px);
        if (const core::IconImage* cached = state_->folder_cache.find(key))
            return cached;
        const ULONGLONG now = GetTickCount64();
        auto fit = state_->failed_until.find(key);
        if (fit != state_->failed_until.end()) {
            if (now < fit->second)
                return nullptr;
            state_->failed_until.erase(fit);
        }
        if (!state_->pending.insert(key).second)
            return nullptr;
        std::shared_ptr<ProviderState> state = state_;
        shared_work_pool().post([state, key, px]() {
            const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            core::IconImage image;
            const bool ok = shell_image::shell_folder_icon(px, image);
            if (SUCCEEDED(com))
                CoUninitialize();
            auto deliver = [state, key, px, ok, image = std::move(image)]() mutable {
                state->pending.erase(key);
                if (ok && image.w == px && image.h == px && !image.bgra.empty()) {
                    state->folder_cache.insert(key, std::move(image));
                    state->failed_until.erase(key);
                } else {
                    if (state->failed_until.size() >= kFailedCap)
                        state->failed_until.clear();
                    state->failed_until[key] = GetTickCount64() + kIconFailureRetryMs;
                }
                if (state->invalidate)
                    state->invalidate();
            };
            if (state->dispatch)
                state->dispatch(std::move(deliver));
        });
        return nullptr;
    }

    bool request_icon(const core::FileEntry& entry, int px, std::function<void()> done) override
    {
        if (px <= 0 || !state_->dispatch)
            return false;
        if (done)
            state_->invalidate = done;
        const bool path_based = core::icon_path_based(entry);
        const std::wstring key = path_based ? core::path_icon_cache_key(entry.path, entry.mtime, px)
                                            : core::ext_icon_cache_key(entry.name, px);
        const bool cached = path_based ? state_->path_cache.contains(key) : state_->ext_cache.contains(key);
        if (cached || state_->pending.count(key))
            return false;
        auto fit = state_->failed_until.find(key);
        if (fit != state_->failed_until.end()) {
            if (GetTickCount64() < fit->second)
                return false;
            state_->failed_until.erase(fit);
        }
        state_->pending.insert(key);
        std::shared_ptr<ProviderState> state = state_;
        std::wstring path = entry.path;
        std::wstring name = entry.name;
        const std::wstring ext = core::extension_lower(entry.name);
        const bool link_overlay = path_based && !entry.is_dir && (ext == L".lnk" || ext == L".url");
        // Resolve shell extension/path icons on the bounded shared pool (system image list /
        // shell lookups can take tens of ms on first use); paint keeps drawing the vector
        // fallback until cached.
        shared_work_pool().post([state, key, path_based, path = std::move(path), name = std::move(name), px,
                                 link_overlay, done = std::move(done)]() {
            core::IconImage image;
            const bool ok = path_based ? load_path_icon_worker(path, px, link_overlay, image)
                                       : load_ext_icon_worker(name, px, image);
            auto deliver = [state, key, path_based, ok, image = std::move(image), done = std::move(done)]() mutable {
                state->pending.erase(key);
                if (ok && image.w > 0 && image.h > 0 && !image.bgra.empty()) {
                    if (path_based)
                        state->path_cache.insert(key, std::move(image));
                    else
                        state->ext_cache.insert(key, std::move(image));
                } else {
                    if (state->failed_until.size() >= kFailedCap)
                        state->failed_until.clear();
                    state->failed_until[key] = GetTickCount64() + kIconFailureRetryMs;
                }
                if (done)
                    done();
            };
            if (state->dispatch)
                state->dispatch(std::move(deliver));
        });
        return true;
    }

    bool has_pending_icons() const override { return state_ && !state_->pending.empty(); }

private:
    std::shared_ptr<ProviderState> state_;
};

}  // namespace

std::unique_ptr<core::IconProvider> create_shell_icon_provider(
    std::function<void(std::function<void()>)> dispatch)
{
    return std::make_unique<ShellIconProvider>(std::move(dispatch));
}

}  // namespace platform
