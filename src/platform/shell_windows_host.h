#pragma once

#include <functional>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace platform {

// Registers a LightExplorer window with the Windows Shell's IShellWindows collection so
// SHOpenFolderAndSelectItems (VS Code, browsers, Electron, Task Manager, etc.) resolves in
// milliseconds instead of timing out for 20 seconds and delivers the exact selected item(s)
// via IShellView::SelectItem.
class ShellWindowsHost {
public:
    using SelectCallback =
        std::function<void(const std::wstring& folder_path, const std::wstring& item_path, unsigned int svsif_flags)>;

    ShellWindowsHost();
    ~ShellWindowsHost();

    ShellWindowsHost(const ShellWindowsHost&) = delete;
    ShellWindowsHost& operator=(const ShellWindowsHost&) = delete;

    // Binds to the host HWND and installs the selection callback (called on the UI thread).
    void initialize(HWND hwnd, SelectCallback on_select);

    // Updates the registered folder path (revoking and re-registering via RegisterPending +
    // Register when changed). Empty or virtual paths revoke the current registration.
    // Returns true when the folder is now registered/revoked; false when COM/registration
    // failed and the caller should retry later.
    bool set_folder(const std::wstring& folder_path);

    // Unregisters from IShellWindows immediately (safe to call multiple times).
    void shutdown();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace platform
