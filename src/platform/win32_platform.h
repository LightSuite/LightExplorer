#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/platform.h"

namespace platform {

struct UpdateDownloadInfo;
class SearchEngine;
class ShellMenuHostClient;

// Real Windows implementation of the core::Platform seam. All async completions are posted
// through the dispatcher supplied by the window host, so the UI code only ever runs on the
// window thread.
class Win32Platform : public core::Platform {
public:
    using Dispatch = std::function<void(std::function<void()>)>;
    Win32Platform(bool dev, Dispatch dispatch);
    ~Win32Platform() override;

    // False when DEV mode could not prove its isolated data directory; the host aborts.
    bool paths_valid() const { return paths_valid_; }
    const std::wstring& data_dir() const { return data_dir_; }
    // Owner window for modal shell UI (IContextMenu popups) on the UI thread.
    void set_owner_window(void* hwnd) { owner_ = hwnd; }
    // Secondary window spawned while another instance owns the session: save shared
    // preferences but preserve the primary window's placement/tabs from disk.
    void set_secondary_instance(bool secondary) { secondary_instance_ = secondary; }
    // One-shot post-first-paint cleanup of legacy Explorer verb keys (HKCU only; callers skip
    // DEV). Static/instance-free so it can run on the background work pool after the window shows.
    static void cleanup_legacy_shell_entries();

    bool is_dev() const override { return dev_; }
    core::AppIdentity identity() const override { return id_; }
    std::wstring home_dir() const override { return home_; }
    std::wstring known_folder(core::KnownFolder folder) const override;
    std::wstring onedrive_folder() const override;
    std::wstring local_app_data() const override { return local_app_; }
    std::vector<core::DriveInfo> list_drives() const override;

    std::vector<core::FileEntry> enumerate_dir(const std::wstring& path, bool show_hidden,
                                               std::wstring& error) const override;
    std::shared_ptr<core::CancelToken> request_enum(uint64_t generation, const std::wstring& path,
                                                    bool show_hidden,
                                                    std::function<void(core::EnumResult)> done) override;
    void cancel_enum(const std::shared_ptr<core::CancelToken>& token) override;
    std::shared_ptr<core::CancelToken> request_search(const std::wstring& folder, const std::wstring& query,
                                                      bool show_hidden, uint64_t generation,
                                                      std::function<void(core::SearchResult)> done) override;
    void cancel_search(const std::shared_ptr<core::CancelToken>& token) override;
    void invalidate_search_cache(const std::wstring& path) override;
    void request_drives(std::function<void(std::vector<core::DriveInfo>)> done) override;

    std::shared_ptr<core::CancelToken> request_thumb(const std::wstring& path, int px,
                                                     std::function<void(core::ThumbResult)> done) override;
    void cancel_thumb(const std::shared_ptr<core::CancelToken>& token) override;
    std::shared_ptr<core::CancelToken> request_preview(const std::wstring& path, int max_w, int max_h,
                                                       std::function<void(core::PreviewResult)> done) override;
    void cancel_preview(const std::shared_ptr<core::CancelToken>& token) override;
    std::shared_ptr<core::CancelToken> request_folder_size(
        const std::wstring& path, std::function<void(core::FolderSizeResult)> done) override;
    void cancel_folder_size(const std::shared_ptr<core::CancelToken>& token) override;
    void start_disk_usage_scan(const std::wstring& root, uint64_t generation,
                               std::function<void(uint64_t, uint64_t)> progress,
                               std::function<void(core::DiskUsageTree)> done) override;
    void cancel_disk_usage_scan() override;

    std::wstring load_text_preview(const std::wstring& path, size_t max_bytes) override;
    bool dir_exists(const std::wstring& path) const override;
    bool file_exists(const std::wstring& path) const override;

    core::OpResult create_folder(const std::wstring& dir, const std::wstring& name) override;
    core::OpResult create_text_file(const std::wstring& dir, const std::wstring& name) override;
    core::OpResult create_bitmap_file(const std::wstring& dir, const std::wstring& name) override;
    core::OpResult create_shortcut(const std::wstring& dir, const std::wstring& target,
                                   const std::wstring& name) override;
    core::OpResult create_zip_file(const std::wstring& dir, const std::wstring& name) override;
    core::OpResult compress_to_zip(const std::vector<std::wstring>& paths, const std::wstring& dir,
                                   const std::wstring& zip_name) override;
    core::OpResult extract_archive(const std::wstring& zip_path, const std::wstring& dest_dir) override;
    core::OpResult rename_item(const std::wstring& path, const std::wstring& new_name) override;
    core::OpResult delete_items(const std::vector<std::wstring>& paths, bool permanent) override;
    bool can_undo_delete() const override { return last_delete_undoable_; }
    core::OpResult undo_delete() override;
    core::OpResult restore_recycle_items(const std::vector<std::wstring>& item_paths) override;
    core::OpResult delete_recycle_items(const std::vector<std::wstring>& item_paths) override;
    core::OpResult empty_recycle_bin() override;
    core::OpResult copy_items(const std::vector<std::wstring>& paths, const std::wstring& dest_dir,
                              bool move) override;
    uint32_t drag_files_out(const std::vector<std::wstring>& paths, bool allow_move) override;
    void show_error_dialog(const std::wstring& title, const std::wstring& message) override;

    bool set_clipboard_files(const std::vector<std::wstring>& paths, bool cut) override;
    bool get_clipboard_files(std::vector<std::wstring>& paths, bool& cut) override;
    bool set_clipboard_text(const std::wstring& text) override;
    bool get_clipboard_text(std::wstring& text) override;
    uint32_t clipboard_sequence() const override;
    std::vector<std::wstring> read_explorer_pinned_folders() override;

    core::OpResult open_path(const std::wstring& path) override;
    void open_with(const std::wstring& path) override;
    void show_properties(const std::wstring& path) override;
    void show_in_explorer(const std::wstring& path) override;
    void open_shell_folder(const std::wstring& shell_uri) override;
    void open_new_window(const std::wstring& path) override;
    void open_folder_options() override;
    void add_network_location() override;
    bool enumerate_shell_context_menu(const std::vector<std::wstring>& paths,
                                      const std::wstring& folder_path,
                                      std::vector<core::ShellMenuEntry>& out,
                                      bool include_icons = true) override;
    void prefetch_shell_context_menu(const std::vector<std::wstring>& paths,
                                     const std::wstring& folder_path, int delay_ms = 180,
                                     bool include_icons = true) override;
    void cancel_pending_shell_context_prefetch() override;
    void cancel_shell_context_prefetch() override;
    void suspend_shell_context_menu() override;
    bool enumerate_shell_context_submenu(const std::vector<uint32_t>& path,
                                         std::vector<core::ShellMenuEntry>& out) override;
    bool invoke_shell_context_menu_command(uint32_t command_id) override;
    void release_shell_context_menu() override;
    void open_in_notepad(const std::wstring& path) override;
    void open_url(const std::wstring& url) override;
    bool app_shortcut_present(bool desktop) const override;
    core::OpResult set_app_shortcut(bool desktop, bool enable) override;

    void check_for_updates(std::function<void(core::UpdateCheckResult)> done) override;
    void download_update(std::function<void(int)> progress,
                         std::function<void(core::UpdateDownloadResult)> done) override;
    void cancel_update_download() override;
    void install_update(std::function<void(core::UpdateInstallResult)> done) override;

    bool lightlink_publish_state(
        const std::vector<std::pair<std::string, std::string>>& fields) override;
    std::vector<std::string> lightlink_poll_commands() override;
    void lightlink_clear_state() override;

    core::OpResult set_as_background(const std::wstring& image_path) override;
    core::OpResult run_as_admin(const std::wstring& path) override;
    bool light_compressor_available() const override { return false; }
    core::OpResult rotate_image(const std::wstring& image_path, bool left) override;

    bool shell_folder_verb_registered() const override;
    bool shell_default_manager() const override;
    bool shell_integration_active() const override;
    core::OpResult set_shell_integration(bool folder_verb, bool default_manager) override;
    core::OpResult set_taskbar_integration(bool enable) override;

    core::Settings load_settings() override;
    void save_settings(const core::Settings& settings) override;

private:
    struct Shared;
    std::shared_ptr<SearchEngine> search_;
    std::wstring settings_path() const;
    std::wstring exe_path() const;
    core::Settings read_settings_disk() const;

    bool dev_ = false;
    bool secondary_instance_ = false;
    core::Settings settings_baseline_;
    bool settings_baseline_valid_ = false;
    core::AppIdentity id_;
    std::wstring local_app_;
    std::wstring data_dir_;
    std::wstring home_;
    std::wstring known_[static_cast<int>(core::KnownFolder::Count)];
    bool paths_valid_ = true;
    std::shared_ptr<Shared> shared_;
    // Last recycle-bin delete performed through this app (undo restores those items).
    std::vector<std::wstring> last_delete_paths_;
    bool last_delete_undoable_ = false;
    void* owner_ = nullptr;
    // Helper processes owning live shell IContextMenu sessions (kept out of this process):
    // shell_prefetch_host_ shadows hover/navigation targets without contending with the
    // dedicated interactive fallback client shell_menu_host_; at most one of each is retained.
    std::unique_ptr<ShellMenuHostClient> shell_menu_host_;
    std::unique_ptr<ShellMenuHostClient> shell_prefetch_host_;
    ShellMenuHostClient* active_shell_client_ = nullptr;
    struct EnumWorker;
    struct EnumCache;
    std::unique_ptr<EnumWorker> enum_worker_;
    std::unique_ptr<EnumCache> enum_cache_;
    void release_shell_menu();
    std::shared_ptr<UpdateDownloadInfo> update_info_;
    std::shared_ptr<std::wstring> downloaded_update_;
    std::shared_ptr<std::atomic<bool>> download_cancel_;
};

}  // namespace platform
