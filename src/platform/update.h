#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>

#include "core/platform.h"

namespace platform {

// In-app updater platform layer (GitHub Releases + WinHTTP + BCrypt SHA-256).
// Pure parsing lives in core/update.*; callers run these on a worker thread.
struct UpdateDownloadInfo {
    std::wstring asset_url;
    std::wstring checksum_url;
    std::wstring asset_name;
    bool is_setup = true;
    std::wstring release_url;
};

// Fetches releases/latest, parses it and compares with current_version. Fills `detail` (when
// given) with the verified HTTPS GitHub URLs needed for download_update.
bool update_check_latest(const std::wstring& current_version, core::UpdateCheckResult& out,
                         UpdateDownloadInfo* detail);

// Downloads the asset + its .sha256 sidecar into %TEMP%\LightExplorer-update, streams SHA-256
// via BCrypt, requires the sidecar to match (deletes the file on mismatch/missing/invalid).
// `progress` receives 0..100; `cancel` aborts and removes partial files.
bool update_download_verified(const UpdateDownloadInfo& info, const std::function<void(int)>& progress,
                              const std::shared_ptr<std::atomic<bool>>& cancel, std::wstring& out_path,
                              bool& cancelled, std::wstring& error);

// Starts the verified installer (silent, waits for `wait_pid` to exit, then installs into the
// current exe folder and relaunches) or the portable zip fallback via tar.exe.
bool update_launch_installer(const std::wstring& path, bool is_setup, unsigned long wait_pid,
                             std::wstring& error);

}  // namespace platform
