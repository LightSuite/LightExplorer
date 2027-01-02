#include "main_window.h"

#include <algorithm>
#include <malloc.h>

#include <oleacc.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windowsx.h>

#include "app_version.h"
#include "core/diag_log.h"
#include "core/file_change.h"
#include "core/memory_trim.h"
#include "core/model.h"
#include "core/ui_scale.h"
#include "explorer_app.h"
#include "gfx.h"
#include "icons.h"
#include "metrics.h"
#include "platform/ole_drop.h"
#include "platform/shell_icons.h"
#include "platform/shell_windows_host.h"
#include "platform/win32_platform.h"
#include "platform/work_pool.h"
#include "theme.h"

namespace {

constexpr UINT kWmTask = WM_APP + 1;
constexpr UINT_PTR kAnimationTimerId = 1;
constexpr UINT kAnimationFrameMs = 15;  // ~66 fps for the 150 ms popup open animation
constexpr UINT_PTR kCloseFadeTimerId = 2;
constexpr UINT kCloseFadeFrameMs = 15;
constexpr UINT_PTR kOpenFadeTimerId = 5;
constexpr UINT_PTR kLightLinkTimerId = 3;
constexpr UINT kLightLinkIntervalMs = 1000;  // LightLink publish tick (dirty-checked + 2 s heartbeat)
constexpr UINT_PTR kCoalesceInvalidateTimerId = 4;
constexpr UINT kCoalesceInvalidateMs = 15;  // batch async icon/thumbnail completions into one frame
constexpr UINT_PTR kCaretTimerId = 6;
constexpr UINT kCaretTimerMs = 50;           // centralized blink tick for all text edits
constexpr UINT_PTR kPreviewTimerId = 7;      // debounced PDF/AI/Office vector re-render settle
constexpr UINT kWmShellChange = WM_APP + 2;  // SHChangeNotifyRegister notifications
constexpr UINT kWmFolderWatch = WM_APP + 3;  // ReadDirectoryChanges-style active folder watcher
constexpr UINT_PTR kShellRefreshTimerId = 8;
constexpr UINT_PTR kDiagHealthTimerId = 9;  // DEV diag periodic health snapshot (opt-in)
constexpr UINT_PTR kIdleTrimTimerId = 10;   // throttled idle heap/working-set compaction
constexpr UINT_PTR kDeferredInitTimerId = 11;  // post-first-paint shell watch/watcher/theme warmup
constexpr UINT_PTR kShellWindowSyncTimerId = 12;  // deferred IShellWindows registration
constexpr UINT kShellRefreshDebounceMs = 60; // coalesce shell event bursts
constexpr UINT kShellRefreshDuringRenameMs = 200;  // defer while inline rename owns keys
constexpr UINT kIdleTrimTickMs = 5000;
constexpr UINT kDeferredInitDelayMs = 200;   // after the 150 ms open fade settles
constexpr UINT kShellWindowSyncDelayMs = 150;
constexpr UINT kShellWindowSyncRetryMs = 3000;  // retry failed IShellWindows registration
constexpr ULONGLONG kTitleTintRefreshStaleMs = 5000;

bool system_animations_enabled()
{
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0))
        return enabled != FALSE;
    return true;
}

// Robust foreground activation for new windows: restore/show, attach to the current
// foreground/target input queues, topmost toggle, SetForegroundWindow + SwitchToThisWindow + focus.
void force_foreground_window(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd))
        return;
    if (IsIconic(hwnd))
        ShowWindow(hwnd, SW_RESTORE);
    else
        ShowWindow(hwnd, SW_SHOW);
    // Fast path: normal activation succeeds when the launcher already holds the foreground
    // lock. Avoid AttachThreadInput/topmost toggles unless they are actually needed, since
    // those visibly flicker/stutter cold opens.
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    if (GetForegroundWindow() == hwnd) {
        SetFocus(hwnd);
        return;
    }
    const DWORD target_thread = GetWindowThreadProcessId(hwnd, nullptr);
    const DWORD fg = GetForegroundWindow() ? GetWindowThreadProcessId(GetForegroundWindow(), nullptr) : 0;
    const DWORD self = GetCurrentThreadId();
    const bool attach_target = target_thread && target_thread != self &&
                               AttachThreadInput(self, target_thread, TRUE);
    const bool attach_fg = fg && fg != self && fg != target_thread &&
                           AttachThreadInput(self, fg, TRUE);
    BringWindowToTop(hwnd);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd);
    SwitchToThisWindow(hwnd, TRUE);
    SetFocus(hwnd);
    if (attach_fg)
        AttachThreadInput(self, fg, FALSE);
    if (attach_target)
        AttachThreadInput(self, target_thread, FALSE);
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

// Minimal MSAA provider for the custom-drawn menu/settings focus target. Screen readers query
// Name/Role/State/Description on the single focused child; toggles map to checked / not checked.
class AccessibleTarget final : public IAccessible {
public:
    using Provider = std::function<ui::ExplorerApp::AccessibleItem()>;
    explicit AccessibleTarget(Provider provider) : provider_(std::move(provider)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDispatch || riid == IID_IAccessible) {
            *ppv = static_cast<IAccessible*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG refs = --refs_;
        if (refs == 0)
            delete this;
        return refs;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* pctinfo) override
    {
        if (pctinfo)
            *pctinfo = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*, EXCEPINFO*,
                                     UINT*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE get_accParent(IDispatch** ppdispParent) override
    {
        if (ppdispParent)
            *ppdispParent = nullptr;
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE get_accChildCount(long* pcountChildren) override
    {
        if (pcountChildren)
            *pcountChildren = item().active ? 1 : 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accChild(VARIANT, IDispatch** ppdispChild) override
    {
        if (ppdispChild)
            *ppdispChild = nullptr;
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE get_accName(VARIANT varChild, BSTR* pszName) override
    {
        if (!pszName)
            return E_POINTER;
        const auto it = item();
        if (child(varChild) == CHILDID_SELF)
            *pszName = SysAllocString(it.name.empty() ? L"LightExplorer" : it.name.c_str());
        else if (it.active)
            *pszName = SysAllocString(it.name.c_str());
        else
            *pszName = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accValue(VARIANT, BSTR* pszValue) override
    {
        if (pszValue)
            *pszValue = nullptr;
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE get_accDescription(VARIANT varChild, BSTR* pszDescription) override
    {
        if (!pszDescription)
            return E_POINTER;
        *pszDescription = nullptr;
        const auto it = item();
        if (child(varChild) != CHILDID_SELF && it.active && it.checkable)
            *pszDescription = SysAllocString(it.checked ? L"Checked" : L"Not checked");
        return *pszDescription ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE get_accRole(VARIANT varChild, VARIANT* pvarRole) override
    {
        if (!pvarRole)
            return E_POINTER;
        VariantInit(pvarRole);
        pvarRole->vt = VT_I4;
        const auto it = item();
        if (child(varChild) == CHILDID_SELF)
            pvarRole->lVal = it.menu ? ROLE_SYSTEM_MENUPOPUP : ROLE_SYSTEM_DIALOG;
        else if (it.radio)
            pvarRole->lVal = ROLE_SYSTEM_RADIOBUTTON;
        else if (it.menu)
            pvarRole->lVal = ROLE_SYSTEM_MENUITEM;
        else
            pvarRole->lVal = ROLE_SYSTEM_PUSHBUTTON;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accState(VARIANT varChild, VARIANT* pvarState) override
    {
        if (!pvarState)
            return E_POINTER;
        VariantInit(pvarState);
        pvarState->vt = VT_I4;
        const auto it = item();
        long state = 0;
        if (child(varChild) == CHILDID_SELF) {
            if (it.active)
                state |= STATE_SYSTEM_FOCUSABLE;
        } else if (it.active) {
            state |= STATE_SYSTEM_FOCUSABLE | STATE_SYSTEM_FOCUSED;
            if (!it.enabled)
                state |= STATE_SYSTEM_UNAVAILABLE;
            if (it.checkable && it.checked)
                state |= STATE_SYSTEM_CHECKED;
        }
        pvarState->lVal = state;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accHelp(VARIANT, BSTR* pszHelp) override
    {
        if (pszHelp)
            *pszHelp = nullptr;
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE get_accHelpTopic(BSTR*, VARIANT, long*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_accKeyboardShortcut(VARIANT, BSTR* pszKeyboardShortcut) override
    {
        if (pszKeyboardShortcut)
            *pszKeyboardShortcut = nullptr;
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE get_accFocus(VARIANT* pvarChild) override
    {
        if (!pvarChild)
            return E_POINTER;
        VariantInit(pvarChild);
        pvarChild->vt = VT_I4;
        pvarChild->lVal = item().active ? 1 : CHILDID_SELF;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accSelection(VARIANT* pvarChildren) override
    {
        if (pvarChildren)
            VariantInit(pvarChildren);
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE get_accDefaultAction(VARIANT varChild, BSTR* pszDefaultAction) override
    {
        if (!pszDefaultAction)
            return E_POINTER;
        *pszDefaultAction = nullptr;
        const auto it = item();
        if (child(varChild) != CHILDID_SELF && it.active) {
            if (it.menu && !it.checkable)
                *pszDefaultAction = nullptr;  // submenus/action rows have no toggle default action
            else
                *pszDefaultAction = SysAllocString(it.menu ? L"Toggle" : L"Press");
        }
        return *pszDefaultAction ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE accSelect(long, VARIANT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE accLocation(long* pxLeft, long* pyTop, long* pcxWidth, long* pcyHeight,
                                          VARIANT) override
    {
        if (pxLeft) *pxLeft = 0;
        if (pyTop) *pyTop = 0;
        if (pcxWidth) *pcxWidth = 0;
        if (pcyHeight) *pcyHeight = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE accNavigate(long, VARIANT, VARIANT* pvarEndUpAt) override
    {
        if (pvarEndUpAt)
            VariantInit(pvarEndUpAt);
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE accHitTest(long, long, VARIANT* pvarChild) override
    {
        if (pvarChild) {
            VariantInit(pvarChild);
            pvarChild->vt = VT_I4;
            pvarChild->lVal = item().active ? 1 : CHILDID_SELF;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE accDoDefaultAction(VARIANT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_accName(VARIANT, BSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_accValue(VARIANT, BSTR) override { return E_NOTIMPL; }

private:
    static long child(const VARIANT& v)
    {
        return (v.vt == VT_I4) ? v.lVal : CHILDID_SELF;
    }
    ui::ExplorerApp::AccessibleItem item() const { return provider_ ? provider_() : ui::ExplorerApp::AccessibleItem{}; }

    Provider provider_;
    LONG refs_ = 1;
};

}  // namespace

MainWindow::MainWindow(HINSTANCE instance, bool dev, std::wstring start_path, int picker_mode,
                       std::wstring picker_out, bool secondary_instance, bool activate_on_show,
                       bool explicit_new_window, std::wstring start_select_path,
                       core::PickerRequest picker_request)
    : instance_(instance), dev_(dev), secondary_instance_(secondary_instance),
      activate_on_show_(activate_on_show), explicit_new_window_(explicit_new_window),
      start_path_(std::move(start_path)), start_select_path_(std::move(start_select_path)),
      picker_mode_(picker_mode), picker_out_(std::move(picker_out)),
      picker_request_(std::move(picker_request))
{
}

MainWindow::~MainWindow()
{
    platform::unregister_ole_drop_target(hwnd_);
    if (shell_windows_) {
        shell_windows_->shutdown();
        shell_windows_.reset();
    }
    stop_folder_watcher();
    if (shell_notify_register_) {
        SHChangeNotifyDeregister(shell_notify_register_);
        shell_notify_register_ = 0;
    }
    if (accessible_) {
        accessible_->Release();
        accessible_ = nullptr;
    }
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
    if (picker_mode_ != 0)
        wc.lpszClassName = dev_ ? L"LightExplorerPickerDevWindow" : L"LightExplorerPickerWindow";
    else
        wc.lpszClassName = id.window_class;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;

    // WS_CAPTION keeps DWM's native minimize/maximize/restore transitions and taskbar
    // behavior; WM_NCCALCSIZE still returns the full window rect as client area.
    const DWORD style = WS_POPUP | WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU;
    channel_ = std::make_shared<std::atomic<HWND>>(nullptr);
    const bool picker = picker_mode_ != 0;
    const std::wstring window_title =
        picker ? (picker_request_.title.empty() ? core::picker_default_title(picker_mode_)
                                                : picker_request_.title)
               : std::wstring(id.window_title);
    if (picker && !picker_request_.owner.empty()) {
        const HWND candidate = reinterpret_cast<HWND>(
            static_cast<uintptr_t>(_wcstoui64(picker_request_.owner.c_str(), nullptr, 10)));
        if (candidate && IsWindow(candidate))
            picker_owner_ = candidate;
    }
    hwnd_ = CreateWindowExW(picker ? WS_EX_TOOLWINDOW : 0, wc.lpszClassName, window_title.c_str(), style,
                            0, 0, picker ? MulDiv(ui::metrics::kPickerW, 96, 96) : 1220,
                            picker ? 600 : 780, picker_owner_, nullptr, instance_, this);
    if (!hwnd_)
        return false;
    channel_->store(hwnd_);
    // External shell drops use a native OLE drop target registered below (picker keeps the
    // legacy WM_DROPFILES pin-only path).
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
    platform_->set_secondary_instance(secondary_instance_);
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
    // Compact picker centers on the current monitor.
    HWND anchor_hwnd = hwnd_;
    monitor_dpi_ = static_cast<int>(GetDpiForWindow(anchor_hwnd));
    if (monitor_dpi_ <= 0)
        monitor_dpi_ = static_cast<int>(GetDpiForWindow(hwnd_));
    if (monitor_dpi_ <= 0)
        monitor_dpi_ = 96;
    HMONITOR mon = nullptr;
    RECT work{};
    work_area_for_window(anchor_hwnd, mon, work);
    monitor_ = mon;
    monitor_work_ = work;
    dpi_ = picker ? core::resolve_ui_dpi(monitor_dpi_, work.right - work.left, work.bottom - work.top,
                                         ui::metrics::kPickerW, ui::metrics::kPickerH)
                  : core::resolve_ui_dpi(monitor_dpi_, work.right - work.left, work.bottom - work.top, 1220, 780);

    app_ = std::make_unique<ui::ExplorerApp>(*platform_, icons_.get());
    app_->set_animations_enabled(system_animations_enabled());
    app_->set_dpi(dpi_);
    RECT client{};
    GetClientRect(hwnd_, &client);
    app_->set_size(std::max<int>(320, client.right - client.left), std::max<int>(240, client.bottom - client.top));
    app_->set_invalidate_callback([this]() { invalidate_client(nullptr); });
    app_->set_invalidate_rect_callback([this](const RECT& r) { invalidate_client(&r); });
    app_->set_taskbar_visibility_callback([this](bool visible) { apply_taskbar_visibility(visible); });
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
        note_user_activity();
        force_foreground_window(hwnd_);
    });

    // Read the saved window placement before the app falls back to defaults.
    const core::Settings saved = platform_->load_settings();
    // Fresh launch restores the persisted session (when enabled); explicit new windows,
    // pickers and path launches stay single-tab (This PC / requested path).
    const bool fresh_window = picker_mode_ != 0 || explicit_new_window_ || !start_path_.empty();
    app_->initialize(fresh_window, &saved);
    if (picker_mode_ != 0) {
        if (picker_request_.mode != 0)
            app_->set_picker_request(picker_request_);
        else
            app_->set_picker_mode(picker_mode_, picker_out_);
    }
    if (!picker && !dev_) {
        shell_windows_ = std::make_unique<platform::ShellWindowsHost>();
        std::shared_ptr<std::atomic<HWND>> sw_channel = channel_;
        shell_windows_->initialize(
            hwnd_,
            [this, sw_channel](const std::wstring& folder, const std::wstring& item_path,
                               unsigned int svsif_flags) {
                const bool deselect_others = (svsif_flags & 0x00000004u) != 0;  // SVSI_DESELECTOTHERS
                auto* task = new std::function<void()>(
                    [this, folder, item_path, deselect_others, svsif_flags]() {
                        if (!app_ || closing_ || destroyed_)
                            return;
                        core::diag_log(L"IShellWindows.SelectItem folder=\"%ls\" item=\"%ls\" flags=0x%x",
                                       folder.c_str(), item_path.c_str(), svsif_flags);
                        if (!item_path.empty())
                            app_->reveal_items(folder, { item_path }, deselect_others);
                        else
                            app_->reveal_items(folder, {}, deselect_others);
                        sync_folder_watch_path();
                        force_foreground_window(hwnd_);
                    });
                const HWND target = sw_channel ? sw_channel->load() : nullptr;
                if (!target || !PostMessageW(target, kWmTask, 0, reinterpret_cast<LPARAM>(task)))
                    delete task;
            });
    }
    if (!picker && !start_path_.empty())
        app_->navigate(start_path_, start_select_path_);
    // Shell-menu helper pre-warm is lazy (first user interaction in ExplorerApp); launching an
    // idle window no longer spawns a helper process that loads every shell extension.
    if (picker) {
        const int pw = std::min(MulDiv(ui::metrics::kPickerW, dpi_, 96),
                                std::max(MulDiv(320, dpi_, 96), static_cast<int>(monitor_work_.right - monitor_work_.left)));
        const int ph = std::min(MulDiv(ui::metrics::kPickerH, dpi_, 96),
                                std::max(MulDiv(240, dpi_, 96), static_cast<int>(monitor_work_.bottom - monitor_work_.top)));
        app_->set_size(pw, ph);
    }
    apply_theme();

    if (!picker) {
        platform::OleDropCallbacks drop_cb;
        drop_cb.drag_over = [this](const std::vector<std::wstring>& paths, POINT pt, DWORD allowed,
                                   bool ctrl, bool shift) -> DWORD {
            if (!app_ || closing_ || destroyed_)
                return DROPEFFECT_NONE;
            return static_cast<DWORD>(
                app_->drop_effect_at(pt.x, pt.y, static_cast<uint32_t>(allowed), ctrl, shift, paths));
        };
        drop_cb.drop = [this](const std::vector<std::wstring>& paths, POINT pt, DWORD effect) -> bool {
            if (!app_ || closing_ || destroyed_)
                return false;
            return app_->drop_external_paths_at(paths, pt.x, pt.y, static_cast<uint32_t>(effect));
        };
        drop_cb.right_drop = [this](const std::vector<std::wstring>& paths, POINT pt) {
            if (!app_ || closing_ || destroyed_)
                return;
            app_->show_right_drag_drop_menu(paths, pt.x, pt.y);
        };
        if (!platform::register_ole_drop_target(hwnd_, std::move(drop_cb)))
            DragAcceptFiles(hwnd_, TRUE);
    } else {
        DragAcceptFiles(hwnd_, TRUE);
    }

    const int work_w = work.right > work.left ? work.right - work.left : GetSystemMetrics(SM_CXSCREEN);
    const int work_h = work.bottom > work.top ? work.bottom - work.top : GetSystemMetrics(SM_CYSCREEN);
    const bool maximize_picker = saved.maximized;
    int w = 0, h = 0, x = 0, y = 0;
    if (picker) {
        const RECT wa = work.right > work.left ? work : RECT{ 0, 0, work_w, work_h };
        w = std::clamp(MulDiv(ui::metrics::kPickerW, dpi_, 96), MulDiv(560, dpi_, 96),
                       std::max(MulDiv(560, dpi_, 96), static_cast<int>(wa.right - wa.left)));
        h = std::clamp(MulDiv(ui::metrics::kPickerH, dpi_, 96), MulDiv(440, dpi_, 96),
                       std::max(MulDiv(440, dpi_, 96), static_cast<int>(wa.bottom - wa.top)));
        x = wa.left + std::max(0, (static_cast<int>(wa.right - wa.left) - w) / 2);
        y = wa.top + std::max(0, (static_cast<int>(wa.bottom - wa.top) - h) / 2);
    } else {
        const ui::InitialWindowPlacement placement =
            ui::initial_main_window_placement(saved, dpi_, work.left, work.top, work_w, work_h);
        x = placement.x;
        y = placement.y;
        w = placement.width;
        h = placement.height;
        if (secondary_instance_) {
            // Cascade spawned windows off the primary placement so the new window is visibly
            // distinct instead of opening exactly on top of the existing one.
            const int off = MulDiv(32, dpi_, 96);
            const int wl = work.right > work.left ? work.left : 0;
            const int wt = work.bottom > work.top ? work.top : 0;
            const int wr = work.right > work.left ? work.right : GetSystemMetrics(SM_CXSCREEN);
            const int wb = work.bottom > work.top ? work.bottom : GetSystemMetrics(SM_CYSCREEN);
            x += off;
            y += off;
            if (x + w > wr)
                x = wl + off;
            if (y + h > wb)
                y = wt + off;
            x = std::clamp(x, wl, std::max(wl, wr - w));
            y = std::clamp(y, wt, std::max(wt, wb - h));
        }
    }
    const bool animate_open = system_animations_enabled();
    open_anim_x_ = x;
    open_anim_y_ = y;
    open_anim_start_y_ = y + (animate_open ? MulDiv(10, dpi_, 96) : 0);
    SetWindowPos(hwnd_, nullptr, x, open_anim_start_y_, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    DIAG_INFO("ui", "window_create",
              L"hwnd=0x%llx class=\"%ls\" x=%d y=%d w=%d h=%d dpi=%d monitor_dpi=%d dev=%d picker=%d "
              L"fresh=%d secondary=%d title=\"%ls\"",
              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(hwnd_)), wc.lpszClassName, x, y, w, h,
              dpi_, monitor_dpi_, dev_ ? 1 : 0, picker ? 1 : 0, fresh_window ? 1 : 0,
              secondary_instance_ ? 1 : 0, window_title.c_str());
    if (core::diag::enabled() && core::diag::health_interval_ms() > 0)
        SetTimer(hwnd_, kDiagHealthTimerId, static_cast<UINT>(core::diag::health_interval_ms()), nullptr);
    DIAG_HEALTH(core::diag::Level::Info, "startup", L"dev=%d", dev_ ? 1 : 0);
    (void)maximize_picker;
    // Cold start: keep the window out of DWM composition until ShowWindow and
    // UpdateWindow have synchronously painted the first theme frame, then reveal the
    // already-rendered window (no empty frame/background flash). With system animations on,
    // reuse the shared 150 ms ease-out curve (same as tab/menu motion) for fade + slight slide.
    if (animate_open) {
        const LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
        if (!(ex & WS_EX_LAYERED))
            SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex | WS_EX_LAYERED);
        SetLayeredWindowAttributes(hwnd_, 0, 0, LWA_ALPHA);
    }
    const bool cloaked = apply_window_cloak(hwnd_, true);
    InvalidateRect(hwnd_, nullptr, FALSE);
    ShowWindow(hwnd_, (!picker && maximize_picker) ? SW_MAXIMIZE : SW_SHOWNORMAL);
    UpdateWindow(hwnd_);
    if (cloaked)
        apply_window_cloak(hwnd_, false);
    if (picker) {
        force_foreground_window(hwnd_);
    } else {
        apply_taskbar_visibility(app_->show_in_taskbar());
        if (activate_on_show_)
            force_foreground_window(hwnd_);
    }
    if (animate_open) {
        open_fade_start_ = GetTickCount64();
        open_timer_ = SetTimer(hwnd_, kOpenFadeTimerId, kCloseFadeFrameMs, nullptr);
        if (!open_timer_) {
            SetWindowPos(hwnd_, nullptr, open_anim_x_, open_anim_y_, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
            const LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
            if (ex & WS_EX_LAYERED)
                SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
        }
    }
    if (!picker)
        SetTimer(hwnd_, kLightLinkTimerId, kLightLinkIntervalMs, nullptr);
    // Non-essential startup work (shell watch, folder watcher, IShellWindows registration,
    // legacy-verb cleanup, LightLink publish, wallpaper tint sample) is deferred until the
    // open fade has settled so cold shell/registry/disk calls never chop the animation.
    last_activity_tick_ = GetTickCount64();
    SetTimer(hwnd_, kIdleTrimTimerId, kIdleTrimTickMs, nullptr);
    if (!SetTimer(hwnd_, kDeferredInitTimerId, kDeferredInitDelayMs, nullptr))
        run_deferred_init();
    return true;
}

void MainWindow::run_deferred_init()
{
    if (!hwnd_ || closing_ || destroyed_ || !app_)
        return;
    if (!dev_) {
        // Registry-only maintenance: keep the 54 legacy-verb deletes off the UI thread.
        platform::shared_work_pool().post([]() { platform::Win32Platform::cleanup_legacy_shell_entries(); });
    }
    register_shell_watch();
    start_folder_watcher();
    sync_folder_watch_path();
    startup_deferred_done_ = true;
    bool has_watched_folder = false;
    {
        std::lock_guard<std::mutex> lk(folder_watch_mu_);
        has_watched_folder = !folder_watch_path_.empty();
    }
    if (has_watched_folder)
        schedule_shell_window_sync();
    refresh_title_tint_async();
    if (picker_mode_ == 0)
        app_->lightlink_tick();
}

void MainWindow::refresh_title_tint_async()
{
    if (!app_ || closing_ || destroyed_)
        return;
    const ULONGLONG now = GetTickCount64();
    if (title_tint_refresh_pending_) {
        title_tint_refresh_again_ = true;
        // A lost/failed completion must not suppress all future refreshes forever.
        if (now >= title_tint_refresh_started_tick_ &&
            now - title_tint_refresh_started_tick_ < kTitleTintRefreshStaleMs)
            return;
    }
    title_tint_refresh_pending_ = true;
    title_tint_refresh_again_ = false;
    title_tint_refresh_started_tick_ = now;
    const uint64_t seq = ++title_tint_request_seq_;
    auto channel = channel_;
    auto done = [this, seq](TitleTint tint) {
        const bool current = seq == title_tint_request_seq_;
        if (current)
            title_tint_refresh_pending_ = false;
        // Skip a stale sample when a newer theme notification already queued a resample.
        if (current && !title_tint_refresh_again_ && !closing_ && !destroyed_ && app_ &&
            tint.valid && app_->set_title_tint(tint)) {
            apply_theme();
            invalidate_client(nullptr);
        }
        if (title_tint_refresh_again_) {
            title_tint_refresh_again_ = false;
            refresh_title_tint_async();
        }
    };
    platform::shared_work_pool().post([channel, done = std::move(done)]() mutable {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const TitleTint tint = system_title_tint(true);
        if (SUCCEEDED(com))
            CoUninitialize();
        auto* task = new std::function<void()>([done = std::move(done), tint]() { done(tint); });
        const HWND target = channel ? channel->load() : nullptr;
        if (!target || !PostMessageW(target, kWmTask, 0, reinterpret_cast<LPARAM>(task)))
            delete task;
    });
}

void MainWindow::register_shell_watch()
{
    if (!hwnd_ || shell_notify_register_)
        return;
    PIDLIST_ABSOLUTE desktop = nullptr;
    if (FAILED(SHGetSpecialFolderLocation(hwnd_, CSIDL_DESKTOP, &desktop)) || !desktop)
        return;
    SHChangeNotifyEntry entry{};
    entry.pidl = desktop;
    entry.fRecursive = TRUE;
    shell_notify_register_ = SHChangeNotifyRegister(
        hwnd_, SHCNRF_ShellLevel | SHCNRF_InterruptLevel | SHCNRF_NewDelivery, SHCNE_DISKEVENTS,
        kWmShellChange, 1, &entry);
    CoTaskMemFree(desktop);
}

void MainWindow::handle_shell_change(WPARAM wparam, LPARAM lparam)
{
    if (!app_ || closing_ || destroyed_ || !wparam || !lparam || app_->tab_count() == 0)
        return;
    // SHCNRF_NewDelivery: wParam is the shared-memory handle and lParam the sender process id;
    // SHChangeNotification_Lock yields the two PIDLs and the actual event mask safely (using a
    // hand-rolled SHNOTIFYSTRUCT pointer here crashed on real shell notifications).
    LONG event_mask = 0;
    PIDLIST_ABSOLUTE* pidls = nullptr;
    const HANDLE lock = SHChangeNotification_Lock(reinterpret_cast<HANDLE>(wparam),
                                                  static_cast<DWORD>(lparam), &pidls, &event_mask);
    if (!lock || !pidls)
        return;
    std::wstring item1, item2;
    wchar_t buf[MAX_PATH * 4]{};
    if (pidls[0] && SHGetPathFromIDListW(pidls[0], buf))
        item1 = buf;
    if (pidls[1] && SHGetPathFromIDListW(pidls[1], buf))
        item2 = buf;
    SHChangeNotification_Unlock(lock);
    const std::wstring folder = app_->tab().path;
    const bool active_folder = !folder.empty() && !core::is_this_pc(folder);
    const uint32_t mask = static_cast<uint32_t>(event_mask);
    struct BitKind {
        decltype(SHCNE_DELETE) bit;
        core::FileChangeKind kind;
    };
    static const BitKind kBits[] = {
        { SHCNE_DELETE, core::FileChangeKind::Delete },
        { SHCNE_CREATE, core::FileChangeKind::Create },
        { SHCNE_MKDIR, core::FileChangeKind::Mkdir },
        { SHCNE_RMDIR, core::FileChangeKind::Rmdir },
        { SHCNE_UPDATEITEM, core::FileChangeKind::UpdateItem },
        { SHCNE_ATTRIBUTES, core::FileChangeKind::Attributes },
        { SHCNE_UPDATEDIR, core::FileChangeKind::UpdateDir },
        { SHCNE_RENAMEITEM, core::FileChangeKind::RenameItem },
        { SHCNE_RENAMEFOLDER, core::FileChangeKind::RenameFolder },
    };
    bool affects = false;
    for (const BitKind& bk : kBits) {
        if ((mask & static_cast<uint32_t>(bk.bit)) == 0)
            continue;
        if (active_folder && core::file_change_affects_folder(bk.kind, item1, item2, folder))
            affects = true;
        // Inactive folder tabs must be marked stale even when This PC is the active tab.
        app_->mark_inactive_tabs_for_change(bk.kind, item1, item2);
    }
    if (!affects)
        return;
    schedule_shell_refresh();
}

void MainWindow::schedule_shell_refresh()
{
    if (!hwnd_ || !app_ || closing_ || destroyed_ || app_->tab_count() == 0)
        return;
    shell_refresh_path_ = app_->tab().path;
    // Restart the short debounce window so a burst (delete + update + directory change)
    // triggers one refresh; never refresh while an inline rename owns the keyboard.
    if (shell_refresh_timer_)
        KillTimer(hwnd_, kShellRefreshTimerId);
    const UINT delay = app_->rename_active() ? kShellRefreshDuringRenameMs : kShellRefreshDebounceMs;
    shell_refresh_timer_ = SetTimer(hwnd_, kShellRefreshTimerId, delay, nullptr);
}

void MainWindow::sync_shell_window_path()
{
    if (!shell_windows_ || !app_ || app_->tab_count() == 0 || closing_ || destroyed_)
        return;
    std::wstring path = app_->tab().path;
    if (path.empty() || core::is_this_pc(path) ||
        (path.size() >= 2 && path[0] == L':' && path[1] == L':'))
        path.clear();
    // ShellWindowsHost already early-outs when the same folder is registered; do not cache
    // success here so a failed COM/registration attempt is retried instead of sticking.
    if (!shell_windows_->set_folder(path) && hwnd_ && !closing_ && !destroyed_)
        SetTimer(hwnd_, kShellWindowSyncTimerId, kShellWindowSyncRetryMs, nullptr);
}

void MainWindow::schedule_shell_window_sync()
{
    // IShellWindows registration activates a local COM server and parses PIDLs; never run it
    // on the startup/navigation frame or during the open fade. Coalesce via a short timer.
    if (!hwnd_ || !shell_windows_ || closing_ || destroyed_ || !startup_deferred_done_)
        return;
    SetTimer(hwnd_, kShellWindowSyncTimerId, kShellWindowSyncDelayMs, nullptr);
}

void MainWindow::sync_folder_watch_path()
{
    if (!app_ || app_->tab_count() == 0)
        return;
    std::wstring path = app_->tab().path;
    if (path.empty() || core::is_this_pc(path) ||
        (path.size() >= 2 && path[0] == L':' && path[1] == L':'))
        path.clear();
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(folder_watch_mu_);
        if (folder_watch_path_ == path)
            return;
        folder_watch_path_ = std::move(path);
        changed = true;
        if (folder_watch_wake_)
            SetEvent(folder_watch_wake_);
    }
    if (changed)
        schedule_shell_window_sync();
}

void MainWindow::note_user_activity()
{
    last_activity_tick_ = GetTickCount64();
}

bool MainWindow::idle_trim_busy(uint64_t now) const
{
    if (!hwnd_ || closing_ || destroyed_ || !app_)
        return true;
    // Never interrupt open/close fades, menu/tab animations, coalesced async paints,
    // pending shell refreshes or preview re-renders.
    if (open_timer_ || close_timer_ || animation_timer_ || coalesce_timer_ ||
        shell_refresh_timer_ || preview_timer_)
        return true;
    if (last_async_paint_ms_ != 0 && now >= last_async_paint_ms_ &&
        now - last_async_paint_ms_ < 1000)
        return true;
    return app_->background_busy();
}

void MainWindow::trim_idle_memory()
{
    // Working-set/heap compaction only: icon/thumbnail/preview/search caches and all app state
    // stay intact (pages fault back in on demand), so returning to the window is unchanged.
    _heapmin();
    HeapCompact(GetProcessHeap(), 0);
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
    last_trim_tick_ = GetTickCount64();
    DIAG_INFO("ui", "idle_trim", L"ws_trim=1");
}

void MainWindow::start_folder_watcher()
{
    if (folder_watch_thread_.joinable())
        return;
    folder_watch_wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    folder_watch_stop_.store(false);
    auto channel = channel_;
    folder_watch_thread_ = std::thread([this, channel]() {
        const DWORD kFilter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                              FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE |
                              FILE_NOTIFY_CHANGE_ATTRIBUTES;
        while (!folder_watch_stop_.load()) {
            std::wstring path;
            {
                std::lock_guard<std::mutex> lk(folder_watch_mu_);
                path = folder_watch_path_;
            }
            if (path.empty()) {
                WaitForSingleObject(folder_watch_wake_, 500);
                continue;
            }
            HANDLE change = FindFirstChangeNotificationW(path.c_str(), FALSE, kFilter);
            if (change == INVALID_HANDLE_VALUE) {
                WaitForSingleObject(folder_watch_wake_, 500);
                continue;
            }
            while (!folder_watch_stop_.load()) {
                {
                    std::lock_guard<std::mutex> lk(folder_watch_mu_);
                    if (folder_watch_path_ != path)
                        break;
                }
                HANDLE handles[2] = { folder_watch_wake_, change };
                const DWORD w = WaitForMultipleObjects(2, handles, FALSE, 400);
                if (w == WAIT_OBJECT_0) {
                    std::lock_guard<std::mutex> lk(folder_watch_mu_);
                    if (folder_watch_path_ != path)
                        break;
                    continue;
                }
                if (w == WAIT_OBJECT_0 + 1 && !folder_watch_stop_.load()) {
                    const HWND target = channel ? channel->load() : nullptr;
                    if (target)
                        PostMessageW(target, kWmFolderWatch, 0, 0);
                    if (!FindNextChangeNotification(change))
                        break;
                }
            }
            FindCloseChangeNotification(change);
        }
    });
}

void MainWindow::stop_folder_watcher()
{
    if (!folder_watch_thread_.joinable()) {
        if (folder_watch_wake_) {
            CloseHandle(folder_watch_wake_);
            folder_watch_wake_ = nullptr;
        }
        return;
    }
    folder_watch_stop_.store(true);
    if (folder_watch_wake_)
        SetEvent(folder_watch_wake_);
    folder_watch_thread_.join();
    if (folder_watch_wake_) {
        CloseHandle(folder_watch_wake_);
        folder_watch_wake_ = nullptr;
    }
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

void MainWindow::apply_taskbar_visibility(bool visible)
{
    if (!hwnd_ || picker_mode_ != 0)
        return;
    ITaskbarList* tb = nullptr;
    if (FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_ITaskbarList,
                                reinterpret_cast<void**>(&tb))) ||
        !tb)
        return;
    if (SUCCEEDED(tb->HrInit())) {
        if (visible)
            tb->AddTab(hwnd_);
        else
            tb->DeleteTab(hwnd_);
    }
    tb->Release();
}

void MainWindow::sync_accessible(bool force)
{
    if (!hwnd_ || !app_)
        return;
    const ui::ExplorerApp::AccessibleItem it = app_->accessible_item();
    std::wstring key;
    if (it.active) {
        key = it.name;
        key += it.menu ? L"|m" : L"|s";
        key += it.enabled ? L"|e" : L"|d";
        if (it.checkable)
            key += it.checked ? L"|c" : L"|u";
        if (it.radio)
            key += L"|r";
    }
    if (!force && key == accessible_key_)
        return;
    const bool had = !accessible_key_.empty();
    const bool had_state = had && key.size() >= 2 && accessible_key_.substr(0, key.size()) == key;
    const std::wstring old = accessible_key_;
    accessible_key_ = key;
    if (!it.active)
        return;
    const bool same_name = !had_state && old.size() > 2 &&
                           old.substr(0, old.find(L'|')) == it.name;
    if (same_name)
        NotifyWinEvent(EVENT_OBJECT_STATECHANGE, hwnd_, OBJID_CLIENT, 1);
    else
        NotifyWinEvent(EVENT_OBJECT_FOCUS, hwnd_, OBJID_CLIENT, 1);
    if (it.checkable)
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, hwnd_, OBJID_CLIENT, 1);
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

void MainWindow::sync_caret_timer()
{
    if (!hwnd_ || !app_)
        return;
    if (app_->caret_blinking()) {
        if (!caret_timer_)
            caret_timer_ = SetTimer(hwnd_, kCaretTimerId, kCaretTimerMs, nullptr);
    } else if (caret_timer_) {
        KillTimer(hwnd_, kCaretTimerId);
        caret_timer_ = 0;
    }
}

void MainWindow::sync_preview_timer()
{
    if (!hwnd_ || !app_)
        return;
    if (app_->preview_refresh_pending()) {
        const UINT delay = static_cast<UINT>(
            std::clamp<uint64_t>(app_->preview_settle_remaining_ms(), 1, 250));
        if (preview_timer_)
            KillTimer(hwnd_, kPreviewTimerId);
        preview_timer_ = SetTimer(hwnd_, kPreviewTimerId, delay, nullptr);
    } else if (preview_timer_) {
        KillTimer(hwnd_, kPreviewTimerId);
        preview_timer_ = 0;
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

void MainWindow::invalidate_client(const RECT* rect)
{
    if (!hwnd_ || closing_)
        return;
    if (rect) {
        if (rect->right <= rect->left || rect->bottom <= rect->top)
            return;
        InvalidateRect(hwnd_, rect, FALSE);
    } else {
        if (coalesce_timer_) {
            KillTimer(hwnd_, kCoalesceInvalidateTimerId);
            coalesce_timer_ = 0;
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    sync_animation_timer();
    sync_caret_timer();
    sync_preview_timer();
}

void MainWindow::paint(HDC hdc, const RECT& update)
{
    if (!app_)
        return;
    core::diag::SlowTimer diag_paint_timer("paint", "paint");
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    RECT dirty{};
    if (!IntersectRect(&dirty, &rc, &update))
        return;
    const int w = dirty.right - dirty.left;
    const int h = dirty.bottom - dirty.top;
    if (w <= 0 || h <= 0)
        return;
    if (app_->dpi() != dpi_)
        app_->set_dpi(dpi_);
    sync_folder_watch_path();
    if (picker_mode_ == 0) {
        // Folder Options > "Display the full path in the title bar" (synced with navigation).
        const std::wstring title = app_->window_title();
        if (title != window_title_) {
            window_title_ = title;
            SetWindowTextW(hwnd_, title.c_str());
        }
    }
    // Dirty-rect double buffer: ExplorerApp::paint fills the base itself, so the canvas only
    // covers the update rect (Canvas origin keeps absolute client coordinates) and the initial
    // full-surface clear is skipped (no redundant framebuffer clear per frame).
    Canvas canvas;
    if (!canvas.begin(hdc, w, h, app_->theme().base, dpi_, dirty.left, dirty.top, false))
        return;
    app_->paint(canvas);
    canvas.end(dirty.left, dirty.top);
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
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_XBUTTONDBLCLK:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP:
    case WM_CHAR:
    case WM_SYSCHAR:
    case WM_COPYDATA:
    case WM_DROPFILES:
        note_user_activity();
        break;
    case WM_ACTIVATE:
        if (LOWORD(wparam) != WA_INACTIVE)
            note_user_activity();
        break;
    default:
        break;
    }
    switch (msg) {
    case WM_NCCREATE:
        return DefWindowProcW(hwnd_, msg, wparam, lparam);
    case WM_NCCALCSIZE:
        // Keep the custom frame's client area equal to the full window rect (except the
        // invisible resize-frame inset when maximized). Both wParam forms matter:
        // CreateWindowExW first queries with wParam=FALSE (plain RECT*); falling through to
        // DefWindowProc there subtracts the stock caption/border, shrinking the first client
        // rect and clipping the top/bottom chrome until the first resize re-runs this with
        // wParam=TRUE.
        if (wparam == TRUE) {
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
            if (IsZoomed(hwnd_)) {
                int fx = 0, fy = 0;
                frame_insets_for_dpi(monitor_dpi_ > 0 ? monitor_dpi_ : 96, fx, fy);
                params->rgrc[0].left += fx;
                params->rgrc[0].right -= fx;
                params->rgrc[0].top += fy;
                params->rgrc[0].bottom -= fy;
            }
            return 0;
        }
        if (lparam) {
            auto* rc = reinterpret_cast<RECT*>(lparam);
            if (IsZoomed(hwnd_)) {
                int fx = 0, fy = 0;
                frame_insets_for_dpi(monitor_dpi_ > 0 ? monitor_dpi_ : 96, fx, fy);
                rc->left += fx;
                rc->right -= fx;
                rc->top += fy;
                rc->bottom -= fy;
            }
            return 0;
        }
        break;
    case WM_NCPAINT:
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wparam) == WA_INACTIVE && app_)
            app_->window_deactivated();
        return 0;
    case WM_NCACTIVATE:
        return TRUE;
    case WM_ERASEBKGND:
        return 1;
    case WM_GETOBJECT:
        if (static_cast<LONG>(lparam) == OBJID_CLIENT) {
            if (!accessible_) {
                accessible_ = new AccessibleTarget([this]() {
                    return app_ ? app_->accessible_item() : ui::ExplorerApp::AccessibleItem{};
                });
            }
            return LresultFromObject(IID_IAccessible, wparam, accessible_);
        }
        break;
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
        if (app_->nchittest_client_only())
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
        paint(hdc, ps.rcPaint);
        EndPaint(hwnd_, &ps);
        sync_preview_timer();
        return 0;
    }
    case kWmShellChange:
        handle_shell_change(wparam, lparam);
        return 0;
    case kWmFolderWatch:
        if (app_)
            app_->mark_inactive_tabs_stale();
        schedule_shell_refresh();
        return 0;
    case WM_SIZE: {
        if (app_) {
            const int w = LOWORD(lparam);
            const int h = HIWORD(lparam);
            if (w > 0 && h > 0) {
                app_->set_size(w, h);
                sync_window_state();
            }
            if (wparam == SIZE_MINIMIZED)
                app_->suspend_shell_context();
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
        DIAG_INFO("ui", "dpi_changed", L"dpi=%u dpi_old=%d", static_cast<unsigned>(HIWORD(wparam)), dpi_);
        sync_resolution_scale(HIWORD(wparam), reinterpret_cast<const RECT*>(lparam));
        apply_theme();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT && app_ && !closing_) {
            POINT pt{};
            if (GetCursorPos(&pt) && ScreenToClient(hwnd_, &pt)) {
                const ui::Hit::Kind hk = app_->hit_test(pt.x, pt.y).kind;
                if (app_->nav_resizing() || app_->detail_resizing() || app_->pane_resizing() ||
                    hk == ui::Hit::Kind::NavDivider || hk == ui::Hit::Kind::DetailDivider ||
                    hk == ui::Hit::Kind::PaneDivider) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                    return TRUE;
                }
                if (app_->wants_ibeam_cursor_for(pt, hk)) {
                    SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                    return TRUE;
                }
                if (app_->wants_hand_cursor_for(hk)) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
                SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                return TRUE;
            }
        }
        break;
    case WM_TIMER:
        if (wparam == kDiagHealthTimerId) {
            DIAG_HEALTH(core::diag::Level::Info, "periodic", L"");
            return 0;
        }
        if (wparam == kIdleTrimTimerId) {
            if (!hwnd_ || closing_ || destroyed_ || !app_)
                return 0;
            const uint64_t now = GetTickCount64();
            const bool hidden = !IsWindowVisible(hwnd_) || IsIconic(hwnd_);
            if (core::should_trim_idle(now, last_activity_tick_, last_trim_tick_, hidden,
                                       idle_trim_busy(now)))
                trim_idle_memory();
            return 0;
        }
        if (wparam == kDeferredInitTimerId) {
            KillTimer(hwnd_, kDeferredInitTimerId);
            run_deferred_init();
            return 0;
        }
        if (wparam == kShellWindowSyncTimerId) {
            KillTimer(hwnd_, kShellWindowSyncTimerId);
            sync_shell_window_path();
            return 0;
        }
        if (wparam == kShellRefreshTimerId) {
            if (shell_refresh_timer_) {
                KillTimer(hwnd_, kShellRefreshTimerId);
                shell_refresh_timer_ = 0;
            }
            if (!app_ || closing_ || destroyed_ || app_->tab_count() == 0)
                return 0;
            if (!core::file_change_affects_folder(core::FileChangeKind::UpdateDir,
                                                  shell_refresh_path_, L"", app_->tab().path))
                return 0;
            if (app_->rename_active()) {
                shell_refresh_timer_ =
                    SetTimer(hwnd_, kShellRefreshTimerId, kShellRefreshDuringRenameMs, nullptr);
                return 0;
            }
            shell_refresh_path_.clear();
            app_->refresh();
            sync_accessible();
            return 0;
        }
        if (wparam == kAnimationTimerId) {
            if (app_)
                app_->animation_tick();
            sync_accessible();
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
        if (wparam == kCaretTimerId) {
            if (app_ && app_->caret_blinking())
                app_->invalidate_caret();
            else {
                KillTimer(hwnd_, kCaretTimerId);
                caret_timer_ = 0;
            }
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
        if (wparam == kPreviewTimerId) {
            if (app_)
                app_->preview_tick();
            sync_preview_timer();
            return 0;
        }
        if (wparam == kOpenFadeTimerId) {
            const uint64_t elapsed = GetTickCount64() - open_fade_start_;
            if (elapsed >= static_cast<uint64_t>(core::kUiAnimMs)) {
                KillTimer(hwnd_, kOpenFadeTimerId);
                open_timer_ = 0;
                if (!IsIconic(hwnd_))
                    SetWindowPos(hwnd_, nullptr, open_anim_x_, open_anim_y_, 0, 0,
                                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
                const LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
                if (ex & WS_EX_LAYERED)
                    SetWindowLongPtrW(hwnd_, GWL_EXSTYLE,
                                      ex & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
                RedrawWindow(hwnd_, nullptr, nullptr,
                             RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW);
                return 0;
            }
            const double p = core::ui_ease_out(
                static_cast<double>(elapsed) / static_cast<double>(core::kUiAnimMs));
            const int alpha = std::clamp(static_cast<int>(p * 255.0 + 0.5), 1, 255);
            if (!IsIconic(hwnd_)) {
                const int y = open_anim_y_ +
                              static_cast<int>((open_anim_start_y_ - open_anim_y_) * (1.0 - p));
                SetWindowPos(hwnd_, nullptr, open_anim_x_, y, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            SetLayeredWindowAttributes(hwnd_, 0, static_cast<BYTE>(alpha), LWA_ALPHA);
            return 0;
        }
        if (wparam == kCloseFadeTimerId) {
            const uint64_t elapsed = GetTickCount64() - close_fade_start_;
            if (elapsed >= static_cast<uint64_t>(core::kUiAnimMs)) {
                KillTimer(hwnd_, kCloseFadeTimerId);
                close_timer_ = 0;
                DestroyWindow(hwnd_);
                return 0;
            }
            const double p = core::ui_ease_out(
                static_cast<double>(elapsed) / static_cast<double>(core::kUiAnimMs));
            const int alpha = std::clamp(static_cast<int>(255.0 * (1.0 - p) + 0.5), 1, 255);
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
            refresh_title_tint_async();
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
        if (app_) {
            app_->mouse_move(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), (wparam & MK_CONTROL) != 0,
                             (wparam & MK_SHIFT) != 0);
            // A drag-out ended the app-side gesture: release our capture if still held.
            if (!app_->mouse_captured() && GetCapture() == hwnd_)
                ReleaseCapture();
        }
        sync_accessible();
        return 0;
    }
    case WM_MOUSELEAVE:
        mouse_tracking_ = false;
        if (app_)
            app_->mouse_leave();
        sync_accessible();
        return 0;
    case WM_LBUTTONDOWN: {
        SetFocus(hwnd_);
        if (app_) {
            app_->mouse_down(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), false,
                             (wparam & MK_CONTROL) != 0, (wparam & MK_SHIFT) != 0, false,
                             (GetKeyState(VK_MENU) & 0x8000) != 0);
            if (app_->mouse_captured())
                SetCapture(hwnd_);
            if (app_->take_close_request())
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        }
        sync_accessible();
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        SetFocus(hwnd_);
        if (app_) {
            app_->mouse_down(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), false,
                             (wparam & MK_CONTROL) != 0, (wparam & MK_SHIFT) != 0, true,
                             (GetKeyState(VK_MENU) & 0x8000) != 0);
            // Same capture contract as WM_LBUTTONDOWN: a double-click may start a marquee,
            // divider drag or header drag and must still receive the release outside.
            if (app_->mouse_captured())
                SetCapture(hwnd_);
            if (app_->take_close_request())
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        }
        sync_accessible();
        return 0;
    }
    case WM_LBUTTONUP:
        if (app_)
            app_->mouse_up(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), false,
                           (GetKeyState(VK_CONTROL) & 0x8000) != 0,
                           (GetKeyState(VK_SHIFT) & 0x8000) != 0,
                           (GetKeyState(VK_MENU) & 0x8000) != 0);
        if (GetCapture() == hwnd_)
            ReleaseCapture();
        sync_accessible();
        return 0;
    case WM_CAPTURECHANGED:
        if (app_)
            app_->mouse_capture_lost();
        return 0;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONDBLCLK:
        if (app_)
            app_->middle_click(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
        sync_accessible();
        return 0;
    case WM_XBUTTONDOWN:
    case WM_XBUTTONDBLCLK:
        if (app_) {
            const WORD btn = GET_XBUTTON_WPARAM(wparam);
            if (btn == XBUTTON1)
                app_->go_back();
            else if (btn == XBUTTON2)
                app_->go_forward();
        }
        sync_accessible();
        return TRUE;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK:
        if (app_) {
            app_->mouse_down(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), true,
                             (wparam & MK_CONTROL) != 0, (wparam & MK_SHIFT) != 0, false);
            // Held right-drag on empty content owns the mouse until release/Esc.
            if (app_->mouse_captured())
                SetCapture(hwnd_);
        }
        sync_accessible();
        return 0;
    case WM_RBUTTONUP:
        if (app_)
            app_->mouse_up(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), true,
                           (GetKeyState(VK_CONTROL) & 0x8000) != 0,
                           (GetKeyState(VK_SHIFT) & 0x8000) != 0,
                           (GetKeyState(VK_MENU) & 0x8000) != 0);
        if (GetCapture() == hwnd_)
            ReleaseCapture();
        sync_accessible();
        return 0;
    case WM_MOUSEWHEEL: {
        if (app_) {
            POINT pt{ GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
            ScreenToClient(hwnd_, &pt);
            app_->mouse_move(pt.x, pt.y, (GetKeyState(VK_CONTROL) & 0x8000) != 0, false, true);
            app_->mouse_wheel(GET_WHEEL_DELTA_WPARAM(wparam), (LOWORD(wparam) & MK_SHIFT) != 0,
                              (GET_KEYSTATE_WPARAM(wparam) & MK_CONTROL) != 0);
        }
        sync_accessible();
        return 0;
    }
    case WM_MOUSEHWHEEL: {
        if (app_) {
            POINT pt{ GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
            ScreenToClient(hwnd_, &pt);
            app_->mouse_move(pt.x, pt.y, (GetKeyState(VK_CONTROL) & 0x8000) != 0, false, true);
            // Positive horizontal wheel delta scrolls right; mouse_wheel treats negative as
            // advancing right/down like a vertical wheel.
            app_->mouse_wheel(-GET_WHEEL_DELTA_WPARAM(wparam), true,
                              (GET_KEYSTATE_WPARAM(wparam) & MK_CONTROL) != 0);
        }
        sync_accessible();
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
                sync_accessible();
                return 0;
            }
        }
        sync_accessible();
        break;
    }
    case WM_CHAR:
        if (app_)
            app_->char_input(static_cast<wchar_t>(wparam));
        return 0;
    case WM_COPYDATA: {
        const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
        if (!cds || !cds->lpData || !app_)
            return FALSE;
        if (cds->dwData == 0x4C454E41UL && cds->cbData >= sizeof(wchar_t)) {  // 'LENA'
            // Copy path and defer processing via kWmTask so this handler returns immediately.
            // If SendMessageTimeout is used by the caller, returning fast prevents timeouts
            // even if the enum worker mutex is briefly held.
            const std::wstring path(static_cast<const wchar_t*>(cds->lpData),
                                    cds->cbData / sizeof(wchar_t));
            const std::wstring path_clean = path.substr(0, path.find(L'\0'));
            core::diag_log(L"COPYDATA LENA \"%ls\"", path_clean.c_str());
            if (!path_clean.empty()) {
                auto* task = new std::function<void()>([this, path_clean]() {
                    if (!app_ || closing_ || destroyed_)
                        return;
                    app_->reveal_items(path_clean, {}, true);
                    sync_folder_watch_path();
                    ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
                    force_foreground_window(hwnd_);
                });
                if (!PostMessageW(hwnd_, kWmTask, 0, reinterpret_cast<LPARAM>(task)))
                    delete task;
            }
            return TRUE;
        }
        if (cds->dwData == 0x4C45534CUL && cds->cbData >= sizeof(wchar_t) * 2) {  // 'LESL'
            const wchar_t* data = static_cast<const wchar_t*>(cds->lpData);
            const size_t total_chars = cds->cbData / sizeof(wchar_t);
            const size_t first_len = wcsnlen(data, total_chars);
            if (first_len < total_chars) {
                const std::wstring folder(data, first_len);
                const wchar_t* second = data + first_len + 1;
                const size_t rem = total_chars - (first_len + 1);
                const size_t second_len = wcsnlen(second, rem);
                const std::wstring select_item(second, second_len);
                core::diag_log(L"COPYDATA LESL folder=\"%ls\" item=\"%ls\"", folder.c_str(),
                               select_item.c_str());
                if (!folder.empty()) {
                    // Post async so we return TRUE immediately — the sender (another LightExplorer
                    // process or any tool calling ShellExecute explorer /select) is blocked in
                    // SendMessageTimeout until we return. Deferring via kWmTask lets rapid bursts
                    // of reveal calls all forward without timing out or spawning extra windows.
                    auto* task = new std::function<void()>([this, folder, select_item]() {
                        if (!app_ || closing_ || destroyed_)
                            return;
                        if (!select_item.empty())
                            app_->reveal_items(folder, { select_item }, true);
                        else
                            app_->reveal_items(folder, {}, true);
                        sync_folder_watch_path();
                        force_foreground_window(hwnd_);
                    });
                    if (!PostMessageW(hwnd_, kWmTask, 0, reinterpret_cast<LPARAM>(task)))
                        delete task;
                }
                return TRUE;
            }
        }
        return FALSE;
    }
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wparam);
        if (drop && app_) {
            POINT pt{ 0, 0 };
            DragQueryPoint(drop, &pt);
            std::vector<std::wstring> paths;
            const UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
            for (UINT i = 0; i < count && i < 64; ++i) {
                const UINT len = DragQueryFileW(drop, i, nullptr, 0);
                if (len == 0)
                    continue;
                std::wstring buf(len + 1, L'\0');
                if (DragQueryFileW(drop, i, buf.data(), len + 1) == 0)
                    continue;
                buf.resize(len);
                paths.push_back(std::move(buf));
            }
            DragFinish(drop);
            if (!paths.empty()) {
                const bool want_move = (GetKeyState(VK_SHIFT) & 0x8000) != 0 &&
                                       (GetKeyState(VK_CONTROL) & 0x8000) == 0;
                app_->drop_external_paths_at(paths, pt.x, pt.y, want_move ? 2u : 1u);
            }
            return 0;
        }
        if (drop)
            DragFinish(drop);
        return 0;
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
        DIAG_HEALTH(core::diag::Level::Info, "shutdown", L"reason=wm_close");
        DIAG_INFO("lifecycle", "closing", L"hwnd=0x%llx tabs=%zu",
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(hwnd_)),
                  app_ ? app_->tab_count() : 0);
        // Closing a picker via the caption X counts as Cancel.
        if (picker_mode_ != 0 && app_ && !app_->picker_result_written())
            app_->picker_cancel();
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
            if (!close_timer_) {
                closing_ = false;
                DestroyWindow(hwnd_);
            }
            return 0;
        }
        DestroyWindow(hwnd_);
        return 0;
    case WM_DESTROY:
        destroyed_ = true;
        platform::unregister_ole_drop_target(hwnd_);
        if (shell_windows_) {
            shell_windows_->shutdown();
            shell_windows_.reset();
        }
        stop_folder_watcher();
        if (shell_refresh_timer_) {
            KillTimer(hwnd_, kShellRefreshTimerId);
            shell_refresh_timer_ = 0;
        }
        if (shell_notify_register_) {
            SHChangeNotifyDeregister(shell_notify_register_);
            shell_notify_register_ = 0;
        }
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
        if (caret_timer_) {
            KillTimer(hwnd_, kCaretTimerId);
            caret_timer_ = 0;
        }
        if (preview_timer_) {
            KillTimer(hwnd_, kPreviewTimerId);
            preview_timer_ = 0;
        }
        KillTimer(hwnd_, kLightLinkTimerId);
        KillTimer(hwnd_, kDiagHealthTimerId);
        KillTimer(hwnd_, kIdleTrimTimerId);
        KillTimer(hwnd_, kDeferredInitTimerId);
        KillTimer(hwnd_, kShellWindowSyncTimerId);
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
