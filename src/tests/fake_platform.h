#pragma once

#include <map>
#include <string>
#include <vector>

#include "core/platform.h"

namespace tests {

// In-memory Platform seam used by unit tests and the windowless render harness. It never
// touches real files, the registry, the clipboard or the shell.
class FakePlatform : public core::Platform {
public:
    FakePlatform();

    // Neutral fixture matching the Win11 Explorer reference screens.
    void seed_standard();

    // ---- Platform ----
    bool is_dev() const override { return dev_flag; }
    core::AppIdentity identity() const override { return core::app_identity(dev_flag); }
    std::wstring home_dir() const override { return L"C:\\Users\\Alex"; }
    std::wstring known_folder(core::KnownFolder folder) const override;
    std::wstring onedrive_folder() const override { return onedrive_folder_path; }
    std::wstring local_app_data() const override { return L"C:\\Users\\Alex\\AppData\\Local"; }
    std::vector<core::DriveInfo> list_drives() const override { return drives_; }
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
    bool can_undo_delete() const override { return undo_available; }
    core::OpResult undo_delete() override;
    core::OpResult restore_recycle_items(const std::vector<std::wstring>& item_paths) override;
    core::OpResult delete_recycle_items(const std::vector<std::wstring>& item_paths) override;
    core::OpResult empty_recycle_bin() override;
    core::OpResult copy_items(const std::vector<std::wstring>& paths, const std::wstring& dest_dir,
                              bool move) override;
    uint32_t drag_files_out(const std::vector<std::wstring>& paths, bool allow_move) override;
    uint32_t drag_files_out_ext(const std::vector<std::wstring>& paths, uint32_t allowed_effects,
                                bool right_button) override;
    void show_error_dialog(const std::wstring& title, const std::wstring& message) override;

    bool set_clipboard_files(const std::vector<std::wstring>& paths, bool cut) override;
    bool get_clipboard_files(std::vector<std::wstring>& paths, bool& cut) override;
    bool set_clipboard_text(const std::wstring& text) override;
    bool get_clipboard_text(std::wstring& text) override;
    uint32_t clipboard_sequence() const override { return clipboard_seq; }
    std::vector<std::wstring> read_explorer_pinned_folders() override
    {
        return explorer_pinned_folders;
    }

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
    bool light_compressor_available() const override { return light_compressor; }
    core::OpResult rotate_image(const std::wstring& image_path, bool left) override;
    bool shell_folder_verb_registered() const override { return folder_verb; }
    bool shell_default_manager() const override { return default_manager; }
    bool shell_integration_active() const override { return integration_active; }
    core::OpResult set_shell_integration(bool folder_verb, bool default_manager) override;
    core::OpResult set_taskbar_integration(bool enable) override;

    core::Settings load_settings() override { return settings; }
    void save_settings(const core::Settings& value) override;
    void set_settings(const core::Settings& value) { settings = value; have_settings = true; }

    // ---- test hooks ----
    void complete_update_check(core::UpdateCheckResult r)
    {
        auto cb = std::move(pending_update_check);
        pending_update_check = nullptr;
        if (cb)
            cb(std::move(r));
    }
    void emit_update_progress(int pct)
    {
        if (update_progress_cb)
            update_progress_cb(pct);
    }
    void complete_update_download(core::UpdateDownloadResult r)
    {
        auto cb = std::move(pending_update_download);
        pending_update_download = nullptr;
        update_progress_cb = nullptr;
        if (update_download_cancelled)
            r.cancelled = true;
        if (cb)
            cb(std::move(r));
    }
    void complete_update_install(core::UpdateInstallResult r)
    {
        auto cb = std::move(pending_update_install);
        pending_update_install = nullptr;
        if (cb)
            cb(std::move(r));
    }
    // Optional deferred enumeration seam (default: immediate completion like before). Lets
    // tests simulate progressive/async enum batches while a rename/edit is active.
    struct PendingEnum {
        uint64_t generation = 0;
        std::wstring path;
        bool show_hidden = false;
        std::function<void(core::EnumResult)> done;
    };
    bool defer_enums = false;
    std::vector<PendingEnum> pending_enums;
    void emit_partial_enum(size_t index, const std::vector<std::wstring>& names);
    void finish_pending_enum(size_t index);

    void put_dir(const std::wstring& full_path, uint64_t mtime, bool hidden = false);
    void put_file(const std::wstring& full_path, uint64_t size, uint64_t mtime, bool hidden = false,
                  const std::wstring& preview_text = std::wstring(), bool system = false);
    const std::vector<core::FileEntry>* table(const std::wstring& dir) const;
    static core::ThumbResult make_photo(const std::wstring& name, int px);

    bool dev_flag = false;
    bool light_compressor = false;
    bool desktop_shortcut = true;
    bool start_menu_shortcut = true;
    bool fail_shortcut = false;
    std::wstring onedrive_folder_path = L"C:\\Users\\Alex\\OneDrive";
    bool folder_verb = false;
    bool default_manager = false;
    bool integration_active = false;
    bool taskbar_integration = false;
    bool taskbar_manual_needed = false;
    bool fail_integration = false;
    bool fail_taskbar = false;
    std::wstring taskbar_manual_message =
        L"Windows blocked programmatic taskbar pinning. Right-click LightExplorer in Start and choose Pin to taskbar.";
    int search_requests = 0;
    int search_cancels = 0;
    std::vector<std::wstring> search_queries;
    bool have_settings = false;
    // Real-shell context menu seam: when enabled, the UI renders shell_context_menu_entries
    // instead of built-in fallback items and leaf clicks invoke through the command id.
    bool shell_context_menu_enabled = false;
    std::vector<core::ShellMenuEntry> shell_context_menu_entries;
    std::vector<uint32_t> shell_context_menu_invoked;
    bool shell_menu_live = false;
    int shell_menu_releases = 0;
    int shell_prefetch_requests = 0;
    int shell_prefetch_hits = 0;
    int last_shell_prefetch_delay_ms = -1;
    bool enable_shell_prefetch_cache = false;
    bool shell_prefetch_cache_valid = false;
    std::vector<std::wstring> last_shell_prefetch_paths;
    std::wstring last_shell_prefetch_folder;
    std::vector<std::wstring> shell_prefetch_cache_paths;
    std::wstring shell_prefetch_cache_folder;
    std::vector<core::ShellMenuEntry> shell_prefetch_cache_entries;
    // Deterministic delete seam: the app always calls delete_items directly (production shows
    // only the native IFileOperation dialog); tests can emulate a canceled shell operation.
    bool cancel_next_delete = false;
    int delete_calls = 0;
    // OLE drag-out seam: records each started drag and returns drag_out_result immediately.
    int drag_out_calls = 0;
    bool drag_out_allow_move = false;
    uint32_t drag_out_allowed_effects = 0;
    bool drag_out_right_button = false;
    std::vector<std::wstring> drag_out_paths;
    uint32_t drag_out_result = 1;  // DROPEFFECT_COPY
    bool fail_copy = false;    // copy/move returns a sample OS error (error-dialog coverage)
    bool fail_delete = false;  // delete returns a sample OS error (error-dialog coverage)
    // Recycle Bin fixture + deterministic confirmation/error seams (never touches the real bin).
    std::vector<core::FileEntry> recycle_items;
    bool cancel_next_recycle_confirm = false;
    bool fail_recycle = false;
    int recycle_restore_calls = 0;
    int recycle_delete_calls = 0;
    int recycle_empty_calls = 0;
    bool fail_extract = false;
    bool fail_open = false;
    std::wstring fail_open_error = L"No application is associated with this file";
    std::vector<std::wstring> error_dialogs;
    // Update seam: calls stay pending until the harness completes them, so every UI state
    // (checking / available / downloading / installing / error) can be driven deterministically.
    std::function<void(core::UpdateCheckResult)> pending_update_check;
    std::function<void(int)> update_progress_cb;
    std::function<void(core::UpdateDownloadResult)> pending_update_download;
    std::function<void(core::UpdateInstallResult)> pending_update_install;
    int update_check_requests = 0;
    int update_download_requests = 0;
    int update_install_requests = 0;
    int update_cancel_requests = 0;
    bool update_download_cancelled = false;
    // LightLink seam (key "explorer"): in-memory snapshots and queued commands.
    struct LinkPublish {
        std::vector<std::pair<std::string, std::string>> fields;
    };
    std::vector<LinkPublish> lightlink_publishes;
    std::vector<std::string> lightlink_commands;
    int lightlink_poll_count = 0;
    bool lightlink_cleared = false;
    // Preview seam: default deterministic in-memory previews; optional real decoder hook
    // (dev preview harness) runs the actual platform decoder over real fixture files, and
    // `defer_previews` keeps requests pending for async/cancel/cache tests.
    bool defer_previews = false;
    int preview_requests = 0;
    int preview_cancels = 0;
    std::function<bool(const std::wstring&, int, int, core::PreviewResult&)> real_preview_decoder;
    void complete_pending_previews();
    // Folder-size seam: deterministic pending queue (no real disk walk); values/failures are
    // keyed case-insensitively by path. complete_pending_folder_sizes() completes all pending
    // requests (also cancelled ones, whose callbacks carry cancelled=true).
    bool defer_folder_sizes = true;
    int folder_size_requests = 0;
    int folder_size_cancels = 0;
    std::map<std::wstring, uint64_t> folder_size_values;
    std::vector<std::wstring> folder_size_failures;
    void set_folder_size(const std::wstring& path, uint64_t bytes) { folder_size_values[key(path)] = bytes; }
    void fail_folder_size(const std::wstring& path) { folder_size_failures.push_back(key(path)); }
    int pending_folder_size_count() const { return static_cast<int>(pending_folder_sizes_.size()); }
    bool complete_folder_size(const std::wstring& path);
    int complete_pending_folder_sizes();
    // Disk-usage drawer seam: deterministic tree; defer keeps the scan pending so tests can
    // drive progress/done/cancel without touching real disks.
    bool defer_disk_usage = true;
    int disk_usage_requests = 0;
    int disk_usage_cancels = 0;
    std::wstring last_disk_usage_root;
    uint64_t last_disk_usage_generation = 0;
    bool disk_usage_pending = false;
    std::function<void(uint64_t, uint64_t)> pending_disk_usage_progress;
    std::function<void(core::DiskUsageTree)> pending_disk_usage_done;
    core::DiskUsageTree next_disk_usage_tree;
    void complete_disk_usage_scan();
    core::DiskUsageTree make_default_disk_usage_tree(const std::wstring& root) const;
    core::Settings settings;
    int save_count = 0;
    mutable int thumb_requests = 0;
    std::vector<std::wstring> ops_log;
    std::vector<core::DriveInfo> drives_;
    std::vector<std::wstring> clipboard;
    bool clipboard_cut = false;
    uint32_t clipboard_seq = 0;
    std::wstring clipboard_text;
    std::vector<std::wstring> explorer_pinned_folders;

private:
    struct UndoEntry {
        std::wstring parent_key;
        core::FileEntry entry;
        std::wstring text;
        bool has_text = false;
    };
    struct PendingPreview {
        std::wstring path;
        int max_w = 0;
        int max_h = 0;
        std::shared_ptr<core::CancelToken> token;
        std::function<void(core::PreviewResult)> done;
    };
    std::vector<PendingPreview> pending_previews_;
    struct PendingFolderSize {
        std::wstring path;
        std::shared_ptr<core::CancelToken> token;
        std::function<void(core::FolderSizeResult)> done;
    };
    std::vector<PendingFolderSize> pending_folder_sizes_;
    std::map<std::wstring, std::vector<core::FileEntry>> tables_;
    std::map<std::wstring, std::wstring> text_files_;
    std::vector<UndoEntry> undo_entries_;
    bool undo_available = false;
    static std::wstring key(const std::wstring& path);
    std::vector<std::wstring> names_in(const std::wstring& dir) const;
    core::ThumbResult make_folder_preview(const std::wstring& path, int px) const;
    core::FileEntry* find_entry(const std::wstring& path, std::wstring* parent_key);
};

// In-memory async icon provider for harness tests: path-based entries queue a synthetic icon
// keyed by path + mtime + size (deduplicated while pending) and complete via
// complete_pending(), mirroring the real shell provider contract without touching the shell.
class FakeIconProvider : public core::IconProvider {
public:
    const core::IconImage* file_icon(const core::FileEntry& entry, int px) override;
    const core::IconImage* folder_icon(int px) override;
    bool request_icon(const core::FileEntry& entry, int px, std::function<void()> done) override;
    void complete_pending();
    // When enabled, fake directory path icons resolve to the same stock folder image so tests can
    // verify there is no pending -> resolved folder-icon swap.
    bool folder_icon_enabled = false;
    int request_count = 0;
    int pending_count() const { return static_cast<int>(pending_.size()); }
    int cache_count() const { return static_cast<int>(cache_.size()); }

private:
    struct Pending {
        std::wstring path;
        int px = 0;
        bool is_dir = false;
        std::function<void()> done;
    };
    std::map<std::wstring, core::IconImage> cache_;
    std::map<std::wstring, Pending> pending_;
    std::map<int, core::IconImage> folder_icons_;
};

}  // namespace tests
