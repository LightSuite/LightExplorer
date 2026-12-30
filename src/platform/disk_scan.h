#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "core/disk_usage.h"
#include "core/platform.h"

namespace platform {

// Parallel depth-limited disk usage scan (worker threads, cancel token). Only folders down to
// a small depth are stored in the tree; deeper files are aggregated into their nearest stored
// ancestor so memory stays tiny regardless of tree depth/entry count.
core::DiskUsageTree scan_disk_usage_tree(
    const std::wstring& root, const std::shared_ptr<core::CancelToken>& token,
    const std::function<void(std::function<void()>)>& dispatch,
    const std::function<void(uint64_t, uint64_t)>& progress);

} // namespace platform
