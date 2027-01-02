#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/disk_usage.h"
#include "core/explorer_integration.h"
#include "core/model.h"

namespace core {

// Request cancellation token shared between the UI and worker threads.
struct CancelToken {
    std::atomic<bool> cancelled{ false };
};

struct EnumResult {
    uint64_t generation = 0;
    std::wstring path;
    std::vector<FileEntry> entries;
    std::wstring error;
    bool cancelled = false;
    bool partial = false;  // progressive batch (more results follow for the same generation)
};

struct ThumbResult {
    std::wstring path;
    int size = 0;
    int w = 0;
    int h = 0;
    int image_w = 0;  // original source dimensions when known (Content view metadata)
    int image_h = 0;
    std::vector<uint32_t> bgra;  // premultiplied BGRA, stride = w
    bool ok = false;
    bool cancelled = false;
};

// Recursive directory size for the optional Details "Folder size" column (off by default;
// only requested while that column is enabled and visible in Details view).
struct FolderSizeResult {
    std::wstring path;
    uint64_t bytes = 0;
    bool ok = false;
    bool cancelled = false;
};

// Preview pane decode result (images/documents/audio art), decoded to fit the pane box.
enum class PreviewKind {
    None = 0,
    Image,
    Text,
    Audio,
    Video,
    Pdf,
    Office,
    Archive,
    Document,  // Adobe formats (PSD/PSB/AI/EPS/INDD) decoded from embedded/native previews
    Unsupported,
};

struct ArchiveEntry {
    std::wstring name;
    uint64_t uncompressed = 0;
    uint64_t compressed = 0;
    bool is_dir = false;
    bool encrypted = false;
};

struct PreviewResult {
    std::wstring path;
    PreviewKind kind = PreviewKind::None;
    std::wstring format;  // short format label ("PSD", "PDF", "DOCX", "ZIP", ...) when known
    int max_w = 0;
    int max_h = 0;
    int w = 0;
    int h = 0;
    std::vector<uint32_t> bgra;  // premultiplied BGRA, stride = w
    std::wstring text;           // text previews / extracted Office text / archive error message
    bool ok = false;
    bool cancelled = false;
    // Vector-layout sources (PDF/AI-as-PDF/native Office) are rendered at the requested target
    // box; the app debounces re-render when the pane grows past the current render resolution.
    bool vector_source = false;
    int target_w = 0;
    int target_h = 0;
    std::wstring message;  // clear fallback/empty message (archive empty/corrupt, etc.)
    // ZIP archive listing (central directory only; never extracted).
    std::vector<ArchiveEntry> archive_entries;
    size_t archive_total = 0;
    size_t archive_files = 0;
    size_t archive_dirs = 0;
    uint64_t archive_uncompressed = 0;
    uint64_t archive_compressed = 0;
    bool archive_truncated = false;
    bool archive_has_encrypted = false;
};

// One asynchronous recursive search batch. The platform enumerates a folder once into an
// in-memory cached index (reparse points skipped, hidden entries skipped unless enabled), then
// filters/sorts incrementally on a worker and streams batches; stale queries are cancelled by
// generation/token and never touch shell icons/thumbnails/metadata on the hot path.
struct SearchResult {
    uint64_t generation = 0;
    std::wstring folder;
    std::wstring query;
    std::vector<FileEntry> entries;
    bool done = false;
    bool cancelled = false;
    bool cache_hit = false;
    bool index_building = false;
    uint64_t first_batch_ms = 0;
    uint64_t elapsed_ms = 0;
    size_t indexed_entries = 0;
    int batch_index = 0;
};

struct OpResult {
    bool ok = false;
    bool cancelled = false;  // user dismissed a native shell confirmation/operation
    std::wstring path;
    std::wstring error;
    std::wstring info;  // optional extra status/warning shown on success
};

// In-app update results (GitHub Releases; network/download/install blocked in DEV).
struct UpdateCheckResult {
    bool ok = false;
    bool available = false;
    std::wstring current_version;
    std::wstring latest_version;
    std::wstring release_url;
    std::wstring asset_name;
    std::wstring error;
};

struct UpdateDownloadResult {
    bool ok = false;
    bool cancelled = false;
    std::wstring error;
};

struct UpdateInstallResult {
    bool ok = false;
    std::wstring error;
};

// One enumerated shell IContextMenu entry (bounded tree; icons are premultiplied BGRA).
struct ShellMenuEntry {
    std::wstring label;
    std::wstring shortcut;
    uint32_t command_id = 0;  // relative idCmdFirst offset for leaf commands
    bool separator = false;
    bool enabled = true;
    bool checked = false;
    bool radio = false;
    bool has_submenu = false;  // lazy shell submenu: children are fetched when it actually opens
    uint32_t menu_index = 0;   // positional index in the native HMENU level (lazy path element)
    int icon_w = 0;
    int icon_h = 0;
    std::vector<uint32_t> icon_bgra;
    std::vector<ShellMenuEntry> submenu;
};

// Per-request profile breakdown (microseconds) exchanged by the helper and client/probe.
struct ShellMenuTimings {
    uint32_t spawn_us = 0;        // client CreateProcess + pipes
    uint32_t owner_us = 0;        // helper hidden owner window creation
    uint32_t query_us = 0;        // helper shell object + QueryContextMenu/extension init
    uint32_t walk_us = 0;         // helper menu walk (incl. icon extraction)
    uint32_t icon_us = 0;         // helper icon bitmap extraction subset of walk
    uint32_t host_total_us = 0;   // helper full request handling
    uint32_t pipe_us = 0;         // client write request + read response
    uint32_t decode_us = 0;       // client decode entries
    uint32_t total_us = 0;        // client enumerate/submenu total
    uint32_t submenu_host_us = 0; // helper submenu enumeration
    uint32_t submenu_total_us = 0;// client submenu total
};

// UI-free platform seam. The real implementation lives in src/platform/win32_platform.cpp;
// tests and the windowless harness use FakePlatform. Async completion callbacks are always
// delivered on the UI thread (the real platform posts through its dispatcher).
class Platform {
public:
    virtual ~Platform() = default;

    virtual bool is_dev() const = 0;
    virtual AppIdentity identity() const = 0;
    virtual std::wstring home_dir() const = 0;
    virtual std::wstring known_folder(KnownFolder folder) const = 0;
    // Resolved existing OneDrive sync folder (env vars, registry Accounts\UserFolder, fallback
    // home\OneDrive); empty when the user has no valid OneDrive folder.
    virtual std::wstring onedrive_folder() const = 0;
    virtual std::wstring local_app_data() const = 0;
    virtual std::vector<DriveInfo> list_drives() const = 0;

    // Worker-safe enumeration (no UI). Does not cancel mid-way; request_enum wraps it.
    virtual std::vector<FileEntry> enumerate_dir(const std::wstring& path, bool show_hidden,
                                                 std::wstring& error) const = 0;
    virtual std::shared_ptr<CancelToken> request_enum(uint64_t generation,
                                                      const std::wstring& path, bool show_hidden,
                                                      std::function<void(EnumResult)> done) = 0;
    virtual void cancel_enum(const std::shared_ptr<CancelToken>& token) = 0;
    // Recursive asynchronous search over a cached per-folder index; cancels stale queries via
    // the token, streams result batches (`done=true` on the final batch).
    virtual std::shared_ptr<CancelToken> request_search(const std::wstring& folder,
                                                        const std::wstring& query,
                                                        bool show_hidden, uint64_t generation,
                                                        std::function<void(SearchResult)> done) = 0;
    virtual void cancel_search(const std::shared_ptr<CancelToken>& token) = 0;
    // Drops cached indexes for `path` and its ancestors (empty path clears every index).
    virtual void invalidate_search_cache(const std::wstring& path) = 0;
    // Drives are enumerated off the UI thread (GetDiskFreeSpaceExW can block on slow media).
    virtual void request_drives(std::function<void(std::vector<DriveInfo>)> done) = 0;

    virtual std::shared_ptr<CancelToken> request_thumb(const std::wstring& path, int px,
                                                       std::function<void(ThumbResult)> done) = 0;
    virtual void cancel_thumb(const std::shared_ptr<CancelToken>& token) = 0;
    // Async preview pane decode fitted to the pane box (max_w x max_h physical px). Workers
    // check the token; stale completions are ignored by the caller's generation/request id.
    virtual std::shared_ptr<CancelToken> request_preview(const std::wstring& path, int max_w,
                                                         int max_h,
                                                         std::function<void(PreviewResult)> done) = 0;
    virtual void cancel_preview(const std::shared_ptr<CancelToken>& token) = 0;
    // Optional Details "Folder size" column: recursive directory size computed off the UI
    // thread (skips reparse points/access errors, bounded). Zero requests while the column is
    // hidden. Stale completions are ignored by the caller's generation token.
    virtual std::shared_ptr<CancelToken> request_folder_size(
        const std::wstring& path, std::function<void(FolderSizeResult)> done) = 0;
    virtual void cancel_folder_size(const std::shared_ptr<CancelToken>& token) = 0;
    // On-demand disk usage scan for the This PC bottom drawer. Only called while the drawer
    // is expanded/visible; cancellation stops the worker; progress/done dispatch on the UI thread.
    virtual void start_disk_usage_scan(const std::wstring& root, uint64_t generation,
                                       std::function<void(uint64_t entries, uint64_t bytes)> progress,
                                       std::function<void(DiskUsageTree tree)> done)
    {
        (void)generation;
        (void)progress;
        DiskUsageTree t;
        t.root = root;
        t.error = L"Disk usage scan is not available.";
        if (done)
            done(std::move(t));
    }
    virtual void cancel_disk_usage_scan() {}

    virtual std::wstring load_text_preview(const std::wstring& path, size_t max_bytes) = 0;
    virtual bool dir_exists(const std::wstring& path) const = 0;
    virtual bool file_exists(const std::wstring& path) const = 0;

    // File operations (all user-initiated; DEV walls apply to global side effects).
    virtual OpResult create_folder(const std::wstring& dir, const std::wstring& name) = 0;
    virtual OpResult create_text_file(const std::wstring& dir, const std::wstring& name) = 0;
    virtual OpResult create_bitmap_file(const std::wstring& dir, const std::wstring& name) = 0;
    virtual OpResult create_shortcut(const std::wstring& dir, const std::wstring& target,
                                     const std::wstring& name) = 0;
    virtual OpResult create_zip_file(const std::wstring& dir, const std::wstring& name) = 0;
    virtual OpResult compress_to_zip(const std::vector<std::wstring>& paths, const std::wstring& dir,
                                     const std::wstring& zip_name) = 0;
    virtual OpResult extract_archive(const std::wstring& zip_path, const std::wstring& dest_dir) = 0;
    virtual OpResult rename_item(const std::wstring& path, const std::wstring& new_name) = 0;
    virtual OpResult delete_items(const std::vector<std::wstring>& paths, bool permanent) = 0;
    // True while the last delete can still be restored (recycle-bin delete that has not been
    // undone yet); drives the background context menu's "Undo Delete" (Ctrl+Z) row.
    virtual bool can_undo_delete() const = 0;
    virtual OpResult undo_delete() = 0;
    // Recycle Bin shell items (paths are the shell parsing names enumerated for kRecycleBinPath).
    // restore_recycle_items moves them back to their original locations; delete_recycle_items
    // permanently deletes the selected items and empty_recycle_bin permanently deletes all of
    // them. Production shows a native confirmation before destructive operations; DEV/harness
    // expose deterministic fake seams.
    virtual OpResult restore_recycle_items(const std::vector<std::wstring>& item_paths) = 0;
    virtual OpResult delete_recycle_items(const std::vector<std::wstring>& item_paths) = 0;
    virtual OpResult empty_recycle_bin() = 0;
    virtual OpResult copy_items(const std::vector<std::wstring>& paths,
                                const std::wstring& dest_dir, bool move) = 0;
    // Native OLE drag-out source (CF_HDROP + IDropSource). Blocks until drop/cancel; returns
    // the resulting drop effect bitmask (1 copy, 2 move, 4 link, 0 cancel/none).
    virtual uint32_t drag_files_out(const std::vector<std::wstring>& paths, bool allow_move)
    {
        (void)paths;
        (void)allow_move;
        return 0;
    }
    // Extended drag-out: allowed_effects bitmask (1 copy, 2 move, 4 link); right_button selects
    // Explorer right-drag semantics (right-button hold, drop on right release, cancel on Esc or
    // left click). Default records the options and forwards to drag_files_out so platform
    // implementations can reuse their existing OLE source.
    virtual uint32_t drag_files_out_ext(const std::vector<std::wstring>& paths,
                                        uint32_t allowed_effects, bool right_button)
    {
        pending_drag_allowed_effects_ = allowed_effects;
        pending_drag_right_button_ = right_button;
        return drag_files_out(paths, (allowed_effects & 2u) != 0);
    }
    uint32_t pending_drag_allowed_effects() const { return pending_drag_allowed_effects_; }
    bool pending_drag_right_button() const { return pending_drag_right_button_; }
    // Native Win11-style task dialog for failed file operations (operation name + OS error text).
    virtual void show_error_dialog(const std::wstring& title, const std::wstring& message) = 0;

    virtual bool set_clipboard_files(const std::vector<std::wstring>& paths, bool cut) = 0;
    virtual bool get_clipboard_files(std::vector<std::wstring>& paths, bool& cut) = 0;
    virtual bool set_clipboard_text(const std::wstring& text) = 0;
    // Reads CF_UNICODETEXT from the OS clipboard (independent of the file clipboard cache;
    // an internal file copy never shadows real text paste).
    virtual bool get_clipboard_text(std::wstring& text) = 0;
    // OS clipboard change counter (GetClipboardSequenceNumber); invalidates internal caches.
    virtual uint32_t clipboard_sequence() const = 0;

    // Windows Explorer Quick Access pinned folder paths (genuinely pinned entries only,
    // resolved to existing directories, deduplicated, best-effort). Read-only; never modifies
    // Explorer state or touches the registry.
    virtual std::vector<std::wstring> read_explorer_pinned_folders() = 0;

    virtual OpResult open_path(const std::wstring& path) = 0;
    virtual void open_with(const std::wstring& path) = 0;
    virtual void show_properties(const std::wstring& path) = 0;
    virtual void show_in_explorer(const std::wstring& path) = 0;
    virtual void open_shell_folder(const std::wstring& shell_uri) = 0;
    virtual void open_new_window(const std::wstring& path) = 0;
    virtual void open_folder_options() = 0;
    // Opens the Windows "Add a network location" wizard (best-effort shell dialog).
    virtual void add_network_location() = 0;
    // Enumerates the real shell IContextMenu for the selection (or folder background when
    // paths is empty) into a bounded item tree; invoke_shell_context_menu_command runs the
    // chosen leaf command through the same live IContextMenu session. DEV/harness return false
    // and the UI uses its built-in fallback items.
    virtual bool enumerate_shell_context_menu(const std::vector<std::wstring>& paths,
                                              const std::wstring& folder_path,
                                              std::vector<ShellMenuEntry>& out,
                                              bool include_icons = true) = 0;
    // Background pre-warm/prefetch for the upcoming right-click (UI thread, non-blocking).
    // Real platform debounces, loads the helper off-thread and caches root entries in a small
    // LRU; include_icons=false lets modern-menu prefetch skip shell bitmap extraction.
    virtual void prefetch_shell_context_menu(const std::vector<std::wstring>& paths,
                                             const std::wstring& folder_path,
                                             int delay_ms = 180, bool include_icons = true)
    {
        (void)paths;
        (void)folder_path;
        (void)delay_ms;
        (void)include_icons;
    }
    virtual void cancel_pending_shell_context_prefetch() {}
    virtual void cancel_shell_context_prefetch() {}
    // Lazily populates one shell submenu identified by its positional path from the root popup
    // (top-level item index, then child index, ...), matching Explorer's hover-time expansion.
    virtual bool enumerate_shell_context_submenu(const std::vector<uint32_t>& path,
                                                 std::vector<ShellMenuEntry>& out) = 0;
    virtual bool invoke_shell_context_menu_command(uint32_t command_id) = 0;
    // Releases the live shell IContextMenu session and unloads unused in-proc shell extensions
    // as soon as the popup closes/cancels or the folder/application goes away.
    virtual void release_shell_context_menu() = 0;
    // Immediately drops warm shell-menu helper processes (e.g. window minimized/hidden) so
    // third-party shell extensions do not sit in RAM while the user is not using the app.
    virtual void suspend_shell_context_menu() { release_shell_context_menu(); }
    // Opens a file in Notepad (context menu "Edit in Notepad" / "Open with > Notepad").
    virtual void open_in_notepad(const std::wstring& path) = 0;
    // Opens an https URL in the default browser (GitHub project link in Settings). DEV-blocked.
    virtual void open_url(const std::wstring& url) = 0;
    // Per-user app shortcuts (Desktop / Start Menu primary app shortcut): presence query and
    // idempotent create/delete via IShellLinkW. Shortcut mutations are blocked in DEV.
    virtual bool app_shortcut_present(bool desktop) const = 0;
    virtual OpResult set_app_shortcut(bool desktop, bool enable) = 0;

    // Explicit in-app updates (GitHub Releases; WinHTTP + BCrypt SHA-256; per-user setup).
    // Workers never block the UI; completions/progress run on the UI thread. DEV fails closed.
    virtual void check_for_updates(std::function<void(UpdateCheckResult)> done) = 0;
    // Downloads the asset from the last successful check, verifies its SHA-256 sidecar and
    // reports 0..100 progress. `cancel_update_download` aborts a running download.
    virtual void download_update(std::function<void(int)> progress,
                                 std::function<void(UpdateDownloadResult)> done) = 0;
    virtual void cancel_update_download() = 0;
    // Launches the verified per-user setup silently (waits for this process to exit, then
    // installs and relaunches) or the portable zip fallback. Completion runs on the UI thread.
    virtual void install_update(std::function<void(UpdateInstallResult)> done) = 0;

    // LightLink ("explorer") state publishing; DEV never touches the real LightSuite folder.
    virtual bool lightlink_publish_state(const std::vector<std::pair<std::string, std::string>>& fields) = 0;
    virtual std::vector<std::string> lightlink_poll_commands() = 0;
    virtual void lightlink_clear_state() = 0;

    // Global side effects: blocked in DEV by the platform implementation.
    virtual OpResult set_as_background(const std::wstring& image_path) = 0;
    virtual OpResult run_as_admin(const std::wstring& path) = 0;
    virtual bool light_compressor_available() const = 0;
    virtual OpResult rotate_image(const std::wstring& image_path, bool left) = 0;

    // HKCU-only Explorer integration (reversible, blocked in DEV).
    virtual bool shell_folder_verb_registered() const = 0;
    virtual bool shell_default_manager() const = 0;
    virtual bool shell_integration_active() const = 0;
    virtual OpResult set_shell_integration(bool folder_verb, bool default_manager) = 0;
    virtual OpResult set_taskbar_integration(bool enable) = 0;

    virtual Settings load_settings() = 0;
    virtual void save_settings(const Settings& settings) = 0;

protected:
    uint32_t pending_drag_allowed_effects_ = 3;
    bool pending_drag_right_button_ = false;
};

// Applies the CLI/menu Explorer integration toggle through the Platform seam. Enable registers
// our verbs and selects LightExplorer as the default file manager; disable restores Windows
// Explorer defaults and removes our verbs/default selection. DEV always returns exit code 3.
IntegrationResult run_explorer_integration(Platform& platform, bool enable, bool taskbar = true,
                                           int folder_verb = -1);

// Real shell icon provider contract (implemented in src/platform/shell_icons.cpp; tests use
// nullptr to fall back to vector icons).
struct IconImage {
    int w = 0;
    int h = 0;
    std::vector<uint32_t> bgra;  // premultiplied BGRA, stride = w
};

class IconProvider {
public:
    virtual ~IconProvider() = default;
    // Returns a cached icon image for the entry at the given pixel size, or nullptr. Must never
    // block: path-based shell icons are only read from cache here (paint path).
    virtual const IconImage* file_icon(const FileEntry& entry, int px) = 0;
    // Cached stock Windows 11 folder icon (same style as resolved shell folder icons), used as the
    // synchronous loading placeholder for directories so pending/resolved frames never swap shape.
    virtual const IconImage* folder_icon(int px)
    {
        (void)px;
        return nullptr;
    }
    // Starts an async shell request for path-based entries on a cache miss (deduplicated by
    // path + mtime + size). `done` runs on the UI thread when the cache has been updated.
    virtual bool request_icon(const FileEntry& entry, int px, std::function<void()> done)
    {
        (void)entry;
        (void)px;
        (void)done;
        return false;
    }
    // True while async shell icon lookups are still in flight (used to defer idle trimming).
    virtual bool has_pending_icons() const { return false; }
};

}  // namespace core
