#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/platform.h"

namespace platform {

// Hidden helper-process mode (`LightExplorer.exe --shell-menu-host <in> <out>`): owns the real
// shell IContextMenu session (QueryContextMenu + InvokeCommand) so third-party shell extensions
// and the Windows shell namespace providers they drag in never load into the UI process.
int run_shell_menu_host(void* in_handle, void* out_handle);

// Client side used by Win32Platform: spawns the helper for one context menu session, streams the
// enumerated entry tree back, forwards the chosen command id for InvokeCommand, and terminates
// the helper as soon as the popup closes/cancels/navigates. Any failure fails open (returns
// false) so the UI falls back to the built-in menu.
class ShellMenuHostClient {
public:
    ShellMenuHostClient();
    ~ShellMenuHostClient();
    ShellMenuHostClient(const ShellMenuHostClient&) = delete;
    ShellMenuHostClient& operator=(const ShellMenuHostClient&) = delete;

    bool enumerate(uint64_t owner_hwnd, const std::vector<std::wstring>& paths,
                   const std::wstring& folder_path, std::vector<core::ShellMenuEntry>& out,
                   bool include_icons = true, uint64_t extra_state = 0);
    // Non-blocking cache lookup (no pipe round-trip); on hit sets the active live session.
    bool try_cached(uint64_t owner_hwnd, const std::vector<std::wstring>& paths,
                    const std::wstring& folder_path, bool include_icons, uint64_t extra_state,
                    std::vector<core::ShellMenuEntry>& out, core::ShellMenuTimings* timings = nullptr);
    // Background pre-warm + prefetch: spawns/loads the helper and enumerates the given target
    // off the UI thread after a debounce, caching root entries in a small LRU keyed by
    // selection/folder + clipboard + filesystem stamp; the first right-click for the same target
    // opens instantly from the live helper session.
    void prefetch(uint64_t owner_hwnd, const std::vector<std::wstring>& paths,
                  const std::wstring& folder_path, uint32_t debounce_ms = 180,
                  bool include_icons = true, uint64_t extra_state = 0);
    void cancel_prefetch();
    void cancel_pending_prefetch();
    bool prefetch_ready() const;
    bool has_live_helper() const;
    bool is_prefetch_busy() const;
    bool last_enumerate_from_cache() const;
    core::ShellMenuTimings last_timings() const;
    bool enumerate_submenu(const std::vector<uint32_t>& path, std::vector<core::ShellMenuEntry>& out);
    bool invoke(uint32_t command_id);
    void release();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace platform
