#include "shell_icons.h"

#include <algorithm>
#include <list>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

#include <objbase.h>

#include "core/model.h"
#include "shell_image.h"

namespace platform {

namespace {

constexpr size_t kIconCacheCap = 1024;
constexpr size_t kFailedCap = 2048;

// UI-thread-only bounded LRU cache (map nodes stay valid across inserts/evictions).
class IconCache {
public:
    struct Entry {
        core::IconImage image;
        std::list<std::wstring>::iterator order_it;
    };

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
            it->second.image = std::move(image);
            order_.splice(order_.begin(), order_, it->second.order_it);
            return &it->second.image;
        }
        order_.push_front(key);
        auto inserted = map_.emplace(key, Entry{ std::move(image), order_.begin() });
        while (map_.size() > kIconCacheCap) {
            map_.erase(order_.back());
            order_.pop_back();
        }
        return &inserted.first->second.image;
    }

private:
    std::list<std::wstring> order_;
    std::unordered_map<std::wstring, Entry> map_;
};

struct ProviderState {
    std::function<void(std::function<void()>)> dispatch;
    IconCache ext_cache;    // ext|px (in-memory system image list)
    IconCache path_cache;   // icon|path|mtime|px (async shell lookup)
    std::set<std::wstring> pending;
    std::set<std::wstring> failed;
};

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

    bool request_icon(const core::FileEntry& entry, int px, std::function<void()> done) override
    {
        if (px <= 0 || !state_->dispatch)
            return false;
        const bool path_based = core::icon_path_based(entry);
        const std::wstring key = path_based ? core::path_icon_cache_key(entry.path, entry.mtime, px)
                                            : core::ext_icon_cache_key(entry.name, px);
        const bool cached = path_based ? state_->path_cache.contains(key) : state_->ext_cache.contains(key);
        if (cached || state_->pending.count(key) || state_->failed.count(key))
            return false;
        state_->pending.insert(key);
        std::shared_ptr<ProviderState> state = state_;
        std::wstring path = entry.path;
        std::wstring name = entry.name;
        const std::wstring ext = core::extension_lower(entry.name);
        const bool link_overlay = path_based && !entry.is_dir && (ext == L".lnk" || ext == L".url");
        // Resolve shell extension/path icons on a worker (system image list / shell lookups can
        // take tens of ms on first use); paint keeps drawing the vector fallback until cached.
        std::thread([state, key, path_based, path = std::move(path), name = std::move(name), px, link_overlay,
                     done = std::move(done)]() {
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
                    if (state->failed.size() >= kFailedCap)
                        state->failed.clear();
                    state->failed.insert(key);
                }
                if (done)
                    done();
            };
            if (state->dispatch)
                state->dispatch(std::move(deliver));
        }).detach();
        return true;
    }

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
