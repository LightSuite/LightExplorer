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
                   const std::wstring& folder_path, std::vector<core::ShellMenuEntry>& out);
    bool enumerate_submenu(const std::vector<uint32_t>& path, std::vector<core::ShellMenuEntry>& out);
    bool invoke(uint32_t command_id);
    void release();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace platform
