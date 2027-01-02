#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <unknwn.h>

#include "core/picker_protocol.h"
#include "core/platform.h"

namespace platform {
class ShellWindowsHost;
class Win32Platform;
}

namespace ui {
class ExplorerApp;
}

// Win32 custom-frame host: forwards messages to the headless ExplorerApp, blits its Canvas
// and applies DWM Mica/dark/rounded attributes.
class MainWindow {
public:
    MainWindow(HINSTANCE instance, bool dev, std::wstring start_path, int picker_mode = 0,
               std::wstring picker_out = {}, bool secondary_instance = false, bool activate_on_show = false,
               bool explicit_new_window = false, std::wstring start_select_path = {},
               core::PickerRequest picker_request = {});
    ~MainWindow();

    bool create();
    int run();

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    LRESULT handle(UINT msg, WPARAM wparam, LPARAM lparam);
    void handle_window_command(int command);
    void sync_resolution_scale(int monitor_dpi, const RECT* suggested);
    void sync_window_state();
    void sync_animation_timer();
    void sync_preview_timer();
    void sync_caret_timer();
    void paint(HDC hdc, const RECT& update);
    void invalidate_client(const RECT* rect);
    void apply_theme();
    void apply_taskbar_visibility(bool visible);
    void sync_accessible(bool force = false);
    void register_shell_watch();
    void handle_shell_change(WPARAM wparam, LPARAM lparam);
    void start_folder_watcher();
    void stop_folder_watcher();
    void sync_folder_watch_path();
    void sync_shell_window_path();
    void schedule_shell_window_sync();
    void schedule_shell_refresh();
    void note_user_activity();
    bool idle_trim_busy(uint64_t now) const;
    void trim_idle_memory();
    void run_deferred_init();
    void refresh_title_tint_async();

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    bool dev_ = false;
    bool secondary_instance_ = false;
    bool activate_on_show_ = false;
    bool explicit_new_window_ = false;
    std::wstring start_path_;
    std::wstring start_select_path_;
    int picker_mode_ = 0;
    std::wstring picker_out_;
    core::PickerRequest picker_request_;
    HWND picker_owner_ = nullptr;
    std::unique_ptr<platform::Win32Platform> platform_;
    std::unique_ptr<core::IconProvider> icons_;
    std::unique_ptr<ui::ExplorerApp> app_;
    std::unique_ptr<platform::ShellWindowsHost> shell_windows_;
    // Shared with worker threads: the window handle tasks are posted to (null once destroyed).
    std::shared_ptr<std::atomic<HWND>> channel_;
    // Real monitor DPI for native frame metrics; effective UI DPI for layout/fonts/canvas.
    int monitor_dpi_ = 96;
    int dpi_ = 96;
    HMONITOR monitor_ = nullptr;
    RECT monitor_work_{};
    UINT_PTR animation_timer_ = 0;
    UINT_PTR close_timer_ = 0;
    UINT_PTR open_timer_ = 0;
    uint64_t open_fade_start_ = 0;
    int open_anim_x_ = 0;
    int open_anim_y_ = 0;
    int open_anim_start_y_ = 0;
    UINT_PTR coalesce_timer_ = 0;
    UINT_PTR caret_timer_ = 0;
    UINT_PTR preview_timer_ = 0;
    UINT_PTR shell_refresh_timer_ = 0;
    ULONG shell_notify_register_ = 0;
    std::wstring shell_refresh_path_;
    std::thread folder_watch_thread_;
    std::mutex folder_watch_mu_;
    std::wstring folder_watch_path_;
    HANDLE folder_watch_wake_ = nullptr;
    std::atomic<bool> folder_watch_stop_{ false };
    uint64_t last_async_paint_ms_ = 0;
    ULONGLONG last_activity_tick_ = 0;
    ULONGLONG last_trim_tick_ = 0;
    bool startup_deferred_done_ = false;
    bool title_tint_refresh_pending_ = false;
    bool title_tint_refresh_again_ = false;
    uint64_t title_tint_request_seq_ = 0;
    ULONGLONG title_tint_refresh_started_tick_ = 0;
    uint64_t close_fade_start_ = 0;
    bool closing_ = false;
    bool mouse_tracking_ = false;
    bool destroyed_ = false;
    bool shutdown_done_ = false;
    int exit_code_ = 0;
    IUnknown* accessible_ = nullptr;
    std::wstring accessible_key_;
    std::wstring window_title_;
};
