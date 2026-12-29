#pragma once

#include <functional>
#include <memory>

#include "core/platform.h"

namespace platform {

// Shell icon provider: extension-keyed system image list icons load synchronously from memory;
// path-based icons (folders, apps, shortcuts, archives) load on worker threads through the
// shell, cached by path + mtime + size and delivered on the UI thread via `dispatch`.
std::unique_ptr<core::IconProvider> create_shell_icon_provider(
    std::function<void(std::function<void()>)> dispatch = {});

}  // namespace platform
