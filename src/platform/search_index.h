#pragma once

#include <functional>
#include <memory>
#include <string>

#include "core/platform.h"

namespace platform {

// Recursive async search engine with a cached in-memory index per folder (+ hidden mode).
// - Enumerates each folder once on a detached worker (reparse points skipped; hidden entries
//   skipped unless show_hidden; cap-bounded) and keeps the completed index in a small LRU.
// - Queries filter/sort incrementally on workers and stream batches; each keystroke cancels the
//   previous query token, but never restarts/cancels the shared index build.
// - No per-result shell icons, thumbnails or slow metadata lookups on the hot path.
class SearchEngine {
public:
    using Dispatch = std::function<void(std::function<void()>)>;
    explicit SearchEngine(Dispatch dispatch);
    ~SearchEngine();
    void shutdown();
    std::shared_ptr<core::CancelToken> request_search(const std::wstring& folder,
                                                      const std::wstring& query, bool show_hidden,
                                                      uint64_t generation,
                                                      std::function<void(core::SearchResult)> done);
    void cancel_search(const std::shared_ptr<core::CancelToken>& token);
    void invalidate(const std::wstring& path);
    // Optional probe: true when the Windows Search index service has at least one indexed
    // catalog (documented optional provider seam; directory-walk index is the deterministic path).
    bool windows_search_available() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace platform
