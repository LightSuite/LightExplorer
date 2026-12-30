#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>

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
               std::wstring picker_out = {}, bool secondary_instance = false, bool activate_on_show = false);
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
    void paint(HDC hdc);
    void apply_theme();
    void apply_taskbar_visibility(bool visible);
    void sync_accessible(bool force = false);

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    bool dev_ = false;
    bool secondary_instance_ = false;
    bool activate_on_show_ = false;
    std::wstring start_path_;
    int picker_mode_ = 0;
    std::wstring picker_out_;
    std::unique_ptr<platform::Win32Platform> platform_;
    std::unique_ptr<core::IconProvider> icons_;
    std::unique_ptr<ui::ExplorerApp> app_;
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
    UINT_PTR coalesce_timer_ = 0;
    UINT_PTR caret_timer_ = 0;
    UINT_PTR preview_timer_ = 0;
    uint64_t last_async_paint_ms_ = 0;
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
