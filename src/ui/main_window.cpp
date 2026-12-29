#include "main_window.h"

#include <algorithm>

#include <windowsx.h>

#include "app_version.h"
#include "core/model.h"
#include "core/ui_scale.h"
#include "explorer_app.h"
#include "gfx.h"
#include "icons.h"
#include "metrics.h"
#include "platform/shell_icons.h"
#include "platform/win32_platform.h"
#include "theme.h"

namespace {

constexpr UINT kWmTask = WM_APP + 1;
constexpr UINT_PTR kAnimationTimerId = 1;
constexpr UINT kAnimationFrameMs = 15;  // ~66 fps for the 150 ms popup open animation
constexpr UINT_PTR kCloseFadeTimerId = 2;
constexpr UINT kCloseFadeFrameMs = 15;
constexpr int kCloseFadeMs = 140;       // short Win11-style close fade (120-150 ms)
constexpr UINT_PTR kOpenFadeTimerId = 5;
constexpr int kOpenFadeMs = 150;        // Win11-style open fade-in after first painted frame
constexpr UINT_PTR kLightLinkTimerId = 3;
constexpr UINT kLightLinkIntervalMs = 1000;  // LightLink publish tick (dirty-checked + 2 s heartbeat)
constexpr UINT_PTR kCoalesceInvalidateTimerId = 4;
constexpr UINT kCoalesceInvalidateMs = 15;  // batch async icon/thumbnail completions into one frame

bool system_animations_enabled()
{
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0))
        return enabled != FALSE;
    return true;
}

// Invisible resize-frame thickness of a WS_THICKFRAME window at the given DPI. A maximized
// frame window extends this far past the work area, so the custom client rect must be inset
// by the same amount to make the visible content exactly fill the work area.
void frame_insets_for_dpi(int dpi, int& fx, int& fy)
{
    typedef int(WINAPI * GetSystemMetricsForDpiFn)(int, UINT);
    static GetSystemMetricsForDpiFn for_dpi = reinterpret_cast<GetSystemMetricsForDpiFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetSystemMetricsForDpi")));
    auto metric = [&](int index) {
        return for_dpi ? for_dpi(index, static_cast<UINT>(dpi)) : MulDiv(GetSystemMetrics(index), dpi, 96);
    };
    fx = metric(SM_CXFRAME) + metric(SM_CXPADDEDBORDER);
    fy = metric(SM_CYFRAME) + metric(SM_CXPADDEDBORDER);
}

// Work area of the monitor nearest to the window (falls back to the primary monitor).
bool work_area_for_window(HWND hwnd, HMONITOR& mon_out, RECT& work)
{
    mon_out = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : nullptr;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon_out && GetMonitorInfoW(mon_out, &mi)) {
        work = mi.rcWork;
        return work.right > work.left && work.bottom > work.top;
    }
    mon_out = nullptr;
    work = {};
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0))
        return work.right > work.left && work.bottom > work.top;
    work = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    return work.right > work.left && work.bottom > work.top;
}

bool point_in_client_border(HWND hwnd, int x, int y, int border, LRESULT& hit)
{
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int w = rc.right;
    const int h = rc.bottom;
    const bool left = x < border;
    const bool right = x >= w - border;
    const bool top = y < border;
    const bool bottom = y >= h - border;
    if (top && left) { hit = HTTOPLEFT; return true; }
    if (top && right) { hit = HTTOPRIGHT; return true; }
    if (bottom && left) { hit = HTBOTTOMLEFT; return true; }
    if (bottom && right) { hit = HTBOTTOMRIGHT; return true; }
    if (left) { hit = HTLEFT; return true; }
    if (right) { hit = HTRIGHT; return true; }
    if (top) { hit = HTTOP; return true; }
    if (bottom) { hit = HTBOTTOM; return true; }
    return false;
}

}  // namespace

MainWindow::MainWindow(HINSTANCE instance, bool dev, std::wstring start_path, int picker_mode,
                       std::wstring picker_out)
    : instance_(instance), dev_(dev), start_path_(std::move(start_path)), picker_mode_(picker_mode),
      picker_out_(std::move(picker_out))
{
}

MainWindow::~MainWindow()
{
    if (app_ && !shutdown_done_)
        app_->shutdown();
    app_.reset();
    icons_.reset();
    platform_.reset();
}

bool MainWindow::create()
{
    const core::AppIdentity id = core::app_identity(dev_);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = &MainWindow::wnd_proc;
    wc.hInstance = instance_;
    wc.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(101));
    wc.hIconSm = static_cast<HICON>(LoadImageW(instance_, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                               GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = id.window_class;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;

    // WS_CAPTION keeps DWM's native minimize/maximize/restore transitions and taskbar
    // behavior; WM_NCCALCSIZE still returns the full window rect as client area.
    const DWORD style = WS_POPUP | WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU;
    channel_ = std::make_shared<std::atomic<HWND>>(nullptr);
    hwnd_ = CreateWindowExW(0, id.window_class, id.window_title, style, 0, 0, 1220, 780, nullptr, nullptr,
                            instance_, this);
    if (!hwnd_)
        return false;
    channel_->store(hwnd_);

    // Worker threads only touch the shared channel (never MainWindow), so a late completion
    // after shutdown is simply dropped.
    std::shared_ptr<std::atomic<HWND>> channel = channel_;
    auto dispatch = [channel](std::function<void()> fn) {
        auto* task = new std::function<void()>(std::move(fn));
        const HWND target = channel ? channel->load() : nullptr;
        if (!target || !PostMessageW(target, kWmTask, 0, reinterpret_cast<LPARAM>(task)))
            delete task;
    };
    platform_ = std::make_unique<platform::Win32Platform>(dev_, dispatch);
    platform_->set_owner_window(hwnd_);
    if (dev_ && !platform_->paths_valid()) {
        MessageBoxW(hwnd_,
                    L"LightExplorer DEV could not resolve its isolated data folder. Aborting instead of "
                    L"touching the installed app's data.",
                    L"LightExplorer DEV", MB_ICONERROR | MB_OK);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        return false;
    }

    icons_ = platform::create_shell_icon_provider(dispatch);
    monitor_dpi_ = static_cast<int>(GetDpiForWindow(hwnd_));
    if (monitor_dpi_ <= 0)
        monitor_dpi_ = 96;
    HMONITOR mon = nullptr;
    RECT work{};
    work_area_for_window(hwnd_, mon, work);
    monitor_ = mon;
    monitor_work_ = work;
    dpi_ = core::resolve_ui_dpi(monitor_dpi_, work.right - work.left, work.bottom - work.top, 1220, 780);

    app_ = std::make_unique<ui::ExplorerApp>(*platform_, icons_.get());
    app_->set_dpi(dpi_);
    RECT client{};
    GetClientRect(hwnd_, &client);
    app_->set_size(std::max<int>(320, client.right - client.left), std::max<int>(240, client.bottom - client.top));
    app_->set_invalidate_callback([this]() {
        if (coalesce_timer_) {
            KillTimer(hwnd_, kCoalesceInvalidateTimerId);
            coalesce_timer_ = 0;
        }
        if (hwnd_)
            InvalidateRect(hwnd_, nullptr, FALSE);
        sync_animation_timer();
    });
    app_->set_async_invalidate_callback([this]() {
        if (!hwnd_ || closing_)
            return;
        const uint64_t now = GetTickCount64();
        if (now - last_async_paint_ms_ >= kCoalesceInvalidateMs) {
            // Leading edge: first completion after a quiet period paints immediately.
            last_async_paint_ms_ = now;
            if (coalesce_timer_) {
                KillTimer(hwnd_, kCoalesceInvalidateTimerId);
                coalesce_timer_ = 0;
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
        } else if (!coalesce_timer_) {
            const UINT delay = static_cast<UINT>(
                std::max<uint64_t>(1, last_async_paint_ms_ + kCoalesceInvalidateMs - now));
            coalesce_timer_ = SetTimer(hwnd_, kCoalesceInvalidateTimerId, delay, nullptr);
        }
    });
    app_->set_close_callback([this]() {
        if (hwnd_)
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    });
    app_->set_window_command_callback([this](int command) { handle_window_command(command); });
    app_->set_client_to_screen_callback([this](POINT pt) {
        if (hwnd_)
            ClientToScreen(hwnd_, &pt);
        return pt;
    });
    app_->set_window_visible_provider([this]() {
        return hwnd_ && IsWindowVisible(hwnd_) && !IsIconic(hwnd_);
    });
    app_->set_show_window_callback([this]() {
        if (!hwnd_)
            return;
        ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(hwnd_);
    });

    // Read the saved window placement before the app falls back to defaults.
    const core::Settings saved = platform_->load_settings();
    app_->initialize();
    if (picker_mode_ != 0)
        app_->set_picker_mode(picker_mode_, picker_out_);
    if (!start_path_.empty())
        app_->navigate(start_path_);
    apply_theme();

    int w = saved.window_w > 0 ? saved.window_w : MulDiv(1220, dpi_, 96);
    int h = saved.window_h > 0 ? saved.window_h : MulDiv(780, dpi_, 96);
    w = std::clamp(w, MulDiv(640, dpi_, 96), 16384);
    h = std::clamp(h, MulDiv(480, dpi_, 96), 16384);
    int x = saved.window_x;
    int y = saved.window_y;
    const int work_w = work.right > work.left ? work.right - work.left : GetSystemMetrics(SM_CXSCREEN);
    const int work_h = work.bottom > work.top ? work.bottom - work.top : GetSystemMetrics(SM_CYSCREEN);
    if (x < -10000 || y < -10000 || x > 30000 || y > 30000 || (saved.window_x < 0)) {
        const RECT wa = work.right > work.left ? work : RECT{ 0, 0, work_w, work_h };
        x = wa.left + std::max(0, (static_cast<int>(wa.right - wa.left) - w) / 2);
        y = wa.top + std::max(0, (static_cast<int>(wa.bottom - wa.top) - h) / 2);
    } else {
        // Keep the title strip reachable if monitors changed since the last session.
        if (x > work_w - 160)
            x = std::max(0, work_w - w);
        if (y > work_h - 80)
            y = std::max(0, work_h - h);
    }
    SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    // Cold start: keep the window out of DWM composition until ShowWindow and
    // UpdateWindow have synchronously painted the first theme frame, then
    // reveal the already-rendered window (no empty frame/background flash).
    // With system animations on, reveal it through a short Win11-style fade-in.
    const bool animate_open = system_animations_enabled();
    if (animate_open) {
        const LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
        if (!(ex & WS_EX_LAYERED))
            SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex | WS_EX_LAYERED);
        SetLayeredWindowAttributes(hwnd_, 0, 0, LWA_ALPHA);
    }
    const bool cloaked = apply_window_cloak(hwnd_, true);
    InvalidateRect(hwnd_, nullptr, FALSE);
    ShowWindow(hwnd_, saved.maximized ? SW_MAXIMIZE : SW_SHOWNORMAL);
    UpdateWindow(hwnd_);
    if (cloaked)
        apply_window_cloak(hwnd_, false);
    if (animate_open) {
        open_fade_start_ = GetTickCount64();
        open_timer_ = SetTimer(hwnd_, kOpenFadeTimerId, kCloseFadeFrameMs, nullptr);
    }
    app_->lightlink_tick();
    SetTimer(hwnd_, kLightLinkTimerId, kLightLinkIntervalMs, nullptr);
    return true;
}

int MainWindow::run()
{
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void MainWindow::apply_theme()
{
    if (hwnd_ && app_)
        apply_window_theme(hwnd_, app_->theme());
}

void MainWindow::sync_animation_timer()
{
    if (!hwnd_ || !app_)
        return;
    if (app_->menu_animating()) {
        if (!animation_timer_)
            animation_timer_ = SetTimer(hwnd_, kAnimationTimerId, kAnimationFrameMs, nullptr);
    } else if (animation_timer_) {
        KillTimer(hwnd_, kAnimationTimerId);
        animation_timer_ = 0;
    }
}

void MainWindow::handle_window_command(int command)
{
    if (!hwnd_)
        return;
    // Route through WM_SYSCOMMAND like native caption buttons so DWM plays the system
    // minimize / maximize / restore animation instead of snapping.
    if (command == 0) {
        PostMessageW(hwnd_, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    } else if (command == 1) {
        PostMessageW(hwnd_, WM_SYSCOMMAND, IsZoomed(hwnd_) ? SC_RESTORE : SC_MAXIMIZE, 0);
    } else if (command == 2) {
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    }
}

void MainWindow::sync_window_state()
{
    if (!app_ || !hwnd_ || IsIconic(hwnd_))
        return;
    if (IsZoomed(hwnd_)) {
        // Keep the last normal placement so restore returns to the real window size instead
        // of the work-area rectangle (saved and restored across sessions).
        const core::Settings s = app_->current_settings();
        app_->set_window_state(s.window_x, s.window_y, s.window_w, s.window_h, true);
        return;
    }
    RECT wr{};
    GetWindowRect(hwnd_, &wr);
    app_->set_window_state(wr.left, wr.top, wr.right - wr.left, wr.bottom - wr.top, false);
}

void MainWindow::sync_resolution_scale(int monitor_dpi, const RECT* suggested)
{
    if (monitor_dpi <= 0) {
        if (hwnd_ && IsWindow(hwnd_))
            monitor_dpi = static_cast<int>(GetDpiForWindow(hwnd_));
        if (monitor_dpi <= 0)
            monitor_dpi = monitor_dpi_ > 0 ? monitor_dpi_ : 96;
    }
    HMONITOR mon = nullptr;
    RECT work{};
    work_area_for_window(hwnd_, mon, work);
    monitor_ = mon;
    monitor_work_ = work;
    monitor_dpi_ = monitor_dpi;

    const int old_dpi = dpi_ > 0 ? dpi_ : 96;
    const int new_dpi = core::resolve_ui_dpi(monitor_dpi_, work.right - work.left,
                                             work.bottom - work.top, 1220, 780);
    const bool changed = new_dpi != dpi_;
    dpi_ = new_dpi;
    if (app_ && changed)
        app_->set_dpi(dpi_);

    if (!hwnd_ || !IsWindow(hwnd_) || work.right <= work.left || work.bottom <= work.top)
        return;
    if (IsIconic(hwnd_)) {
        if (changed)
            InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (IsZoomed(hwnd_)) {
        // Maximized content follows the work area; only repaint at the new effective DPI.
        if (changed)
            InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    RECT cur{};
    GetWindowRect(hwnd_, &cur);
    int w = cur.right - cur.left;
    int h = cur.bottom - cur.top;
    // Preserve the logical window size when the effective scale changes.
    if (changed && old_dpi > 0) {
        w = MulDiv(w, dpi_, old_dpi);
        h = MulDiv(h, dpi_, old_dpi);
    }
    const int work_w = work.right - work.left;
    const int work_h = work.bottom - work.top;
    w = std::clamp(w, std::min(MulDiv(640, dpi_, 96), work_w), work_w);
    h = std::clamp(h, std::min(MulDiv(480, dpi_, 96), work_h), work_h);
    int x = cur.left;
    int y = cur.top;
    if (suggested) {
        x = suggested->left;
        y = suggested->top;
    }
    x = std::clamp<int>(x, work.left, std::max<int>(work.left, work.right - w));
    y = std::clamp<int>(y, work.top, std::max<int>(work.top, work.bottom - h));
    if (x != cur.left || y != cur.top || w != cur.right - cur.left || h != cur.bottom - cur.top)
        SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::paint(HDC hdc)
{
    if (!app_)
        return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0)
        return;
    if (app_->dpi() != dpi_)
        app_->set_dpi(dpi_);
    Canvas canvas;
    if (!canvas.begin(hdc, w, h, app_->theme().base, dpi_))
        return;
    app_->paint(canvas);
    canvas.end(0, 0);
}

LRESULT CALLBACK MainWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = static_cast<MainWindow*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (!self)
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    return self->handle(msg, wparam, lparam);
}

LRESULT MainWindow::handle(UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg) {
    case WM_NCCREATE:
        return DefWindowProcW(hwnd_, msg, wparam, lparam);
    case WM_NCCALCSIZE:
        if (wparam == TRUE) {
            if (IsZoomed(hwnd_)) {
                auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
                int fx = 0, fy = 0;
                frame_insets_for_dpi(monitor_dpi_ > 0 ? monitor_dpi_ : 96, fx, fy);
                params->rgrc[0].left += fx;
                params->rgrc[0].right -= fx;
                params->rgrc[0].top += fy;
                params->rgrc[0].bottom -= fy;
            }
            return 0;
        }
        break;
    case WM_NCPAINT:
        return 0;
    case WM_NCACTIVATE:
        return TRUE;
    case WM_ERASEBKGND:
        return 1;
    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lparam);
        HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi)) {
            mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
            mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
            mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
            mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
            mmi->ptMaxTrackSize.x = mmi->ptMaxSize.x;
            mmi->ptMaxTrackSize.y = mmi->ptMaxSize.y;
        }
        mmi->ptMinTrackSize.x = MulDiv(640, dpi_, 96);
        mmi->ptMinTrackSize.y = MulDiv(480, dpi_, 96);
        return 0;
    }
    case WM_NCHITTEST: {
        if (!app_)
            break;
        POINT pt{ GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
        ScreenToClient(hwnd_, &pt);
        if (!IsZoomed(hwnd_)) {
            const int border = std::max(4, MulDiv(6, monitor_dpi_, 96));
            LRESULT hit = HTCLIENT;
            if (point_in_client_border(hwnd_, pt.x, pt.y, border, hit))
                return hit;
        }
        if (!app_->menus().empty() || app_->columns_dialog_active() || app_->settings_active())
            return HTCLIENT;
        if (pt.y < MulDiv(ui::metrics::kTabStripH, dpi_, 96)) {
            const ui::Hit h = app_->hit_test(pt.x, pt.y);
            if (h.kind == ui::Hit::Kind::None && pt.y > MulDiv(3, dpi_, 96))
                return HTCAPTION;
        }
        return HTCLIENT;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd_, &ps);
        paint(hdc);
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_SIZE: {
        if (app_) {
            const int w = LOWORD(lparam);
            const int h = HIWORD(lparam);
            if (w > 0 && h > 0) {
                app_->set_size(w, h);
                sync_window_state();
            }
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_MOVE: {
        sync_window_state();
        // Monitor switches with the same monitor DPI do not send WM_DPICHANGED.
        if (hwnd_) {
            HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
            RECT work{};
            if (work_area_for_window(hwnd_, mon, work) &&
                (mon != monitor_ || work.left != monitor_work_.left || work.top != monitor_work_.top ||
                 work.right != monitor_work_.right || work.bottom != monitor_work_.bottom)) {
                sync_resolution_scale(0, nullptr);
            }
        }
        return 0;
    }
    case WM_DISPLAYCHANGE:
        sync_resolution_scale(0, nullptr);
        return 0;
    case WM_DPICHANGED: {
        sync_resolution_scale(HIWORD(wparam), reinterpret_cast<const RECT*>(lparam));
        apply_theme();
        InvalidateRect(hwnd_, nullptr, TRUE);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT && app_ && !closing_) {
            POINT pt{};
            if (GetCursorPos(&pt) && ScreenToClient(hwnd_, &pt)) {
                const ui::Hit::Kind hk = app_->hit_test(pt.x, pt.y).kind;
                if (app_->nav_resizing() || app_->detail_resizing() || hk == ui::Hit::Kind::NavDivider ||
                    hk == ui::Hit::Kind::DetailDivider) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                    return TRUE;
                }
            }
        }
        break;
    case WM_TIMER:
        if (wparam == kAnimationTimerId) {
            if (app_)
                app_->animation_tick();
            if (!app_ || !app_->menu_animating()) {
                KillTimer(hwnd_, kAnimationTimerId);
                animation_timer_ = 0;
            }
            return 0;
        }
        if (wparam == kLightLinkTimerId) {
            if (app_)
                app_->lightlink_tick();
            return 0;
        }
        if (wparam == kCoalesceInvalidateTimerId) {
            KillTimer(hwnd_, kCoalesceInvalidateTimerId);
            coalesce_timer_ = 0;
            last_async_paint_ms_ = GetTickCount64();
            if (hwnd_ && !closing_)
                InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        if (wparam == kOpenFadeTimerId) {
            const uint64_t elapsed = GetTickCount64() - open_fade_start_;
            if (elapsed >= static_cast<uint64_t>(kOpenFadeMs)) {
                KillTimer(hwnd_, kOpenFadeTimerId);
                open_timer_ = 0;
                SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
                const LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
                if (ex & WS_EX_LAYERED)
                    SetWindowLongPtrW(hwnd_, GWL_EXSTYLE,
                                      ex & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
                RedrawWindow(hwnd_, nullptr, nullptr,
                             RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW);
                return 0;
            }
            const int alpha =
                std::clamp(static_cast<int>(elapsed * 255 / kOpenFadeMs), 0, 255);
            SetLayeredWindowAttributes(hwnd_, 0, static_cast<BYTE>(alpha), LWA_ALPHA);
            return 0;
        }
        if (wparam == kCloseFadeTimerId) {
            const uint64_t elapsed = GetTickCount64() - close_fade_start_;
            if (elapsed >= static_cast<uint64_t>(kCloseFadeMs)) {
                KillTimer(hwnd_, kCloseFadeTimerId);
                close_timer_ = 0;
                DestroyWindow(hwnd_);
                return 0;
            }
            const int alpha = std::clamp(255 - static_cast<int>(elapsed * 255 / kCloseFadeMs), 1, 255);
            SetLayeredWindowAttributes(hwnd_, 0, static_cast<BYTE>(alpha), LWA_ALPHA);
            return 0;
        }
        break;
    case WM_SETTINGCHANGE:
        if (wparam == SPI_SETWORKAREA ||
            (lparam && wcscmp(reinterpret_cast<const wchar_t*>(lparam), L"WorkArea") == 0)) {
            sync_resolution_scale(0, nullptr);
        }
        [[fallthrough]];
    case WM_THEMECHANGED:
    case WM_DWMCOLORIZATIONCOLORCHANGED:
        // ImmersiveColorSet / ColorizationColor / DWM colorization changes: re-derive the
        // palette from the live system theme + accent and repaint.
        if (app_) {
            app_->system_theme_changed();
            apply_theme();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSEMOVE: {
        if (!mouse_tracking_) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd_;
            TrackMouseEvent(&tme);
            mouse_tracking_ = true;
        }
        if (app_)
            app_->mouse_move(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
        return 0;
    }
    case WM_MOUSELEAVE:
        mouse_tracking_ = false;
        if (app_)
            app_->mouse_leave();
        return 0;
    case WM_LBUTTONDOWN: {
        SetFocus(hwnd_);
        if (app_) {
            app_->mouse_down(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), false,
                             (wparam & MK_CONTROL) != 0, (wparam & MK_SHIFT) != 0, false);
            if (app_->mouse_captured())
                SetCapture(hwnd_);
            if (app_->take_close_request())
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        if (app_) {
            app_->mouse_down(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), false,
                             (wparam & MK_CONTROL) != 0, (wparam & MK_SHIFT) != 0, true);
            if (app_->take_close_request())
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (app_)
            app_->mouse_up(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
        if (GetCapture() == hwnd_)
            ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:
        if (app_)
            app_->mouse_capture_lost();
        return 0;
    case WM_RBUTTONDOWN:
        if (app_) {
            app_->mouse_down(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), true,
                             (wparam & MK_CONTROL) != 0, (wparam & MK_SHIFT) != 0, false);
            // Held right-drag on empty content owns the mouse until release/Esc.
            if (app_->mouse_captured())
                SetCapture(hwnd_);
        }
        return 0;
    case WM_RBUTTONUP:
        if (app_)
            app_->mouse_up(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), true);
        if (GetCapture() == hwnd_)
            ReleaseCapture();
        return 0;
    case WM_MOUSEWHEEL: {
        if (app_) {
            POINT pt{ GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
            ScreenToClient(hwnd_, &pt);
            app_->mouse_move(pt.x, pt.y);
            app_->mouse_wheel(GET_WHEEL_DELTA_WPARAM(wparam), (LOWORD(wparam) & MK_SHIFT) != 0);
        }
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        if (app_) {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            if (app_->key_down(static_cast<int>(wparam), ctrl, shift, alt)) {
                if (app_->take_close_request())
                    PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                return 0;
            }
        }
        break;
    }
    case WM_CHAR:
        if (app_)
            app_->char_input(static_cast<wchar_t>(wparam));
        return 0;
    case WM_COPYDATA: {
        const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
        if (cds && cds->dwData == 0x4C454E41UL && cds->lpData && cds->cbData >= sizeof(wchar_t) &&
            app_) {
            const std::wstring path(static_cast<const wchar_t*>(cds->lpData));
            if (!path.empty())
                app_->navigate(path);
            return TRUE;
        }
        return FALSE;
    }
    case kWmTask: {
        auto* task = reinterpret_cast<std::function<void()>*>(lparam);
        if (task) {
            (*task)();
            delete task;
        }
        return 0;
    }
    case WM_CLOSE:
        if (closing_)
            return 0;
        if (open_timer_) {
            KillTimer(hwnd_, kOpenFadeTimerId);
            open_timer_ = 0;
            SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
        }
        sync_window_state();
        if (app_ && !shutdown_done_) {
            app_->shutdown();
            shutdown_done_ = true;
        }
        // Smooth Win11-like close: short layered alpha fade, skipped when the user disabled
        // system animations.
        if (system_animations_enabled() && IsWindowVisible(hwnd_)) {
            closing_ = true;
            const LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
            if (!(ex & WS_EX_LAYERED))
                SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex | WS_EX_LAYERED);
            SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
            close_fade_start_ = GetTickCount64();
            close_timer_ = SetTimer(hwnd_, kCloseFadeTimerId, kCloseFadeFrameMs, nullptr);
            return 0;
        }
        DestroyWindow(hwnd_);
        return 0;
    case WM_DESTROY:
        destroyed_ = true;
        if (animation_timer_) {
            KillTimer(hwnd_, kAnimationTimerId);
            animation_timer_ = 0;
        }
        if (close_timer_) {
            KillTimer(hwnd_, kCloseFadeTimerId);
            close_timer_ = 0;
        }
        if (open_timer_) {
            KillTimer(hwnd_, kOpenFadeTimerId);
            open_timer_ = 0;
        }
        if (coalesce_timer_) {
            KillTimer(hwnd_, kCoalesceInvalidateTimerId);
            coalesce_timer_ = 0;
        }
        KillTimer(hwnd_, kLightLinkTimerId);
        if (channel_)
            channel_->store(nullptr);
        hwnd_ = nullptr;
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wparam, lparam);
}
