// Embedded terminal pane: lifecycle, per-mode persistent sessions (PowerShell, Terminal/cmd,
// PowerShell Admin, Terminal Admin), mode selection and keyboard/mouse input forwarding.
// One main window keeps four embedded sessions in the right-pane slot. Admin sessions run in
// a UAC-elevated helper process bridged over a user-only named pipe; non-admin sessions use a
// hidden console attached to this process. Switching modes hides/deactivates the previous
// session without killing it (same PID/history on return); close X kills all; shutdown kills all.

#include "ui/explorer_app.h"

#include "core/caret_blink.h"

#include <algorithm>
#include <string>

namespace ui {

namespace {

std::string utf8_encode(const std::wstring& text)
{
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        uint32_t cp = static_cast<uint32_t>(text[i]);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < text.size()) {
            const uint32_t low = static_cast<uint32_t>(text[i + 1]);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                ++i;
            }
        }
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

bool is_real_folder(const std::wstring& path)
{
    return !path.empty() && !core::is_this_pc(path) && !core::is_recycle_bin_path(path);
}

TerminalMode nonadmin_mode(TerminalShell shell)
{
    return shell == TerminalShell::Cmd ? TerminalMode::Terminal : TerminalMode::PowerShell;
}

}  // namespace

ExplorerApp::~ExplorerApp()
{
    stop_all_terminal_sessions();
}

ExplorerApp::TerminalSession& ExplorerApp::terminal_session(TerminalMode mode)
{
    return terminal_sessions_[static_cast<int>(mode)];
}

const ExplorerApp::TerminalSession& ExplorerApp::terminal_session(TerminalMode mode) const
{
    return terminal_sessions_[static_cast<int>(mode)];
}

void ExplorerApp::ensure_terminal_backends()
{
    if (!terminal_backend_factory_) {
        terminal_backend_factory_ = [](TerminalMode mode) {
            return terminal_mode_is_admin(mode) ? make_win32_admin_terminal_backend()
                                                : make_win32_terminal_backend();
        };
    }
    for (int i = 0; i < 4; ++i) {
        TerminalSession& s = terminal_sessions_[i];
        if (s.backend)
            continue;
        s.backend = terminal_backend_factory_(static_cast<TerminalMode>(i));
        if (s.backend)
            s.backend->set_output_callback([this]() { invalidate_async(); });
    }
}

void ExplorerApp::set_terminal_backend_factory(
    std::function<std::unique_ptr<TerminalBackend>(TerminalMode)> factory)
{
    stop_all_terminal_sessions();
    for (int i = 0; i < 4; ++i) {
        TerminalSession& s = terminal_sessions_[i];
        if (s.backend)
            s.backend->stop();
        s.backend.reset();
        s.started = false;
        s.exited = false;
        s.error.clear();
        s.vt.reset(80, 24);
    }
    terminal_backend_factory_ = std::move(factory);
    ensure_terminal_backends();
}

// ---- accessors ----

bool ExplorerApp::terminal_session_started() const
{
    return active_terminal_session().started;
}

bool ExplorerApp::terminal_session_started_for(TerminalShell shell) const
{
    return terminal_session(nonadmin_mode(shell)).started;
}

bool ExplorerApp::terminal_session_started_for_mode(TerminalMode mode) const
{
    return terminal_session(mode).started;
}

bool ExplorerApp::terminal_exited() const
{
    return active_terminal_session().exited;
}

bool ExplorerApp::terminal_exited_for(TerminalShell shell) const
{
    return terminal_session(nonadmin_mode(shell)).exited;
}

bool ExplorerApp::terminal_exited_for_mode(TerminalMode mode) const
{
    return terminal_session(mode).exited;
}

const std::wstring& ExplorerApp::terminal_error() const
{
    return active_terminal_session().error;
}

const std::wstring& ExplorerApp::terminal_error_for(TerminalShell shell) const
{
    return terminal_session(nonadmin_mode(shell)).error;
}

const std::wstring& ExplorerApp::terminal_error_for_mode(TerminalMode mode) const
{
    return terminal_session(mode).error;
}

const TerminalVt& ExplorerApp::terminal_screen() const
{
    return active_terminal_session().vt;
}

const TerminalVt& ExplorerApp::terminal_screen_for(TerminalShell shell) const
{
    return terminal_session(nonadmin_mode(shell)).vt;
}

const TerminalVt& ExplorerApp::terminal_screen_for_mode(TerminalMode mode) const
{
    return terminal_session(mode).vt;
}

TerminalBackend* ExplorerApp::terminal_backend() const
{
    return active_terminal_session().backend.get();
}

TerminalBackend* ExplorerApp::terminal_backend_for(TerminalShell shell) const
{
    return terminal_session(nonadmin_mode(shell)).backend.get();
}

TerminalBackend* ExplorerApp::terminal_backend_for_mode(TerminalMode mode) const
{
    return terminal_session(mode).backend.get();
}

// ---- cursor / geometry helpers ----

uint64_t ExplorerApp::terminal_clock_now() const
{
    return menu_clock_now();
}

void ExplorerApp::reset_terminal_caret_clock()
{
    terminal_caret_epoch_ = terminal_clock_now();
}

bool ExplorerApp::terminal_cursor_blinking() const
{
    const TerminalSession& s = active_terminal_session();
    return terminal_visible() && terminal_focus_ && s.started && !s.exited;
}

bool ExplorerApp::terminal_cursor_visible() const
{
    if (!terminal_cursor_blinking())
        return true;
    // caret_blink_ms() uses GetCaretBlinkTime() (INFINITE -> 0 -> solid caret) and honors the
    // test override; the cursor stays solid for the first interval after focus/typing.
    return core::caret_visible_at(terminal_clock_now(), terminal_caret_epoch_, caret_blink_ms());
}

RECT ExplorerApp::terminal_cursor_rect() const
{
    const TerminalVt& vt = active_terminal_session().vt;
    if (!terminal_cursor_blinking() || !vt.cursor_visible() || vt.scroll_offset() != 0)
        return RECT{};
    const int cx = vt.cursor_x();
    const int cy = vt.cursor_y();
    if (cx < 0 || cx >= layout_.terminal_cols || cy < 0 || cy >= layout_.terminal_rows)
        return RECT{};
    const RECT area = layout_.terminal_text_area;
    const int x = area.left + cx * layout_.terminal_cell_w;
    const int cw = std::max(layout_.terminal_cell_w, S(6));
    const int y = area.top + cy * layout_.terminal_cell_h;
    return RECT{ x, y, std::min<int>(area.right, x + cw),
                 std::min<int>(area.bottom, y + layout_.terminal_cell_h) };
}

std::wstring ExplorerApp::terminal_title() const
{
    const TerminalSession& s = active_terminal_session();
    const bool admin = terminal_mode_is_admin(terminal_mode_);
    if (!s.vt.title().empty() && !s.exited)
        return s.vt.title();
    if (terminal_mode_shell(terminal_mode_) == TerminalShell::Cmd)
        return s.exited ? (admin ? L"Command Prompt (Admin) (exited)" : L"Command Prompt (exited)")
                        : (admin ? L"Command Prompt (Admin)" : L"Command Prompt");
    return s.exited ? (admin ? L"PowerShell (Admin) (exited)" : L"PowerShell (exited)")
                    : (admin ? L"PowerShell (Admin)" : L"PowerShell");
}

std::wstring ExplorerApp::terminal_cwd() const
{
    if (!tabs_.empty()) {
        const std::wstring& path = tab().path;
        if (is_real_folder(path) && platform_.dir_exists(path))
            return path;
    }
    return platform_.home_dir();
}

// ---- polling / lifecycle ----

bool ExplorerApp::terminal_poll()
{
    bool changed = false;
    TerminalSession& active = active_terminal_session();
    if (active.backend && active.started) {
        std::string out;
        if (active.backend->drain(out) > 0) {
            active.vt.feed(out);
            terminal_last_output_ms_ = GetTickCount64();
            changed = true;
        }
    }
    for (int i = 0; i < 4; ++i) {
        TerminalSession& s = terminal_sessions_[i];
        if (!s.backend || !s.started || s.exited)
            continue;
        if (s.backend->exited() || (i != static_cast<int>(terminal_mode_) && !s.backend->running() && s.backend->exited())) {
            s.exited = true;
            if (s.error.empty()) {
                const std::wstring& be = s.backend->last_error();
                if (!be.empty())
                    s.error = be;
            }
            changed = true;
        }
    }
    return changed;
}

void ExplorerApp::terminal_tick()
{
    if (terminal_poll())
        invalidate();
}

bool ExplorerApp::start_terminal_session(TerminalMode mode, bool deactivate_others)
{
    ensure_terminal_backends();
    const bool is_admin = terminal_mode_is_admin(mode);
    if (deactivate_others) {
        for (int i = 0; i < 4; ++i) {
            if (i == static_cast<int>(mode))
                continue;
            TerminalSession& other = terminal_sessions_[i];
            if (other.backend && other.started)
                other.backend->set_active(false);
        }
    }
    stop_terminal_session(mode);
    TerminalSession& s = terminal_session(mode);
    const int cols = std::max(1, layout_.terminal_cols > 0 ? layout_.terminal_cols : 80);
    const int rows = std::max(1, layout_.terminal_rows > 0 ? layout_.terminal_rows : 24);
    terminal_cols_ = cols;
    terminal_rows_ = rows;
    s.error.clear();
    s.exited = false;
    s.started = false;
    s.vt.reset(cols, rows);
    if (!s.backend) {
        s.error = L"Terminal backend is unavailable.";
        s.exited = true;
        relayout();
        invalidate();
        return false;
    }
    TerminalLaunchSpec spec;
    spec.shell = terminal_mode_shell(mode);
    spec.cwd = terminal_cwd();
    if (!s.backend->start(spec, cols, rows, s.error)) {
        if (s.error.empty()) {
            const std::wstring& be = s.backend->last_error();
            if (!be.empty())
                s.error = be;
        }
        if (s.error.empty())
            s.error = is_admin ? L"Unable to start the elevated terminal." : L"Unable to start the terminal.";
        s.started = false;
        s.exited = true;
        relayout();
        invalidate();
        return false;
    }
    s.backend->set_output_callback([this]() { invalidate_async(); });
    s.started = true;
    s.exited = false;
    reset_terminal_caret_clock();
    relayout();
    invalidate();
    return true;
}

void ExplorerApp::stop_terminal_session(TerminalMode mode)
{
    TerminalSession& s = terminal_session(mode);
    if (s.backend)
        s.backend->stop();
    s.started = false;
    s.exited = false;
    s.error.clear();
}

void ExplorerApp::stop_all_terminal_sessions()
{
    for (int i = 0; i < 4; ++i) {
        TerminalSession& s = terminal_sessions_[i];
        if (s.backend)
            s.backend->stop();
        s.started = false;
        s.exited = false;
        s.error.clear();
    }
    terminal_cols_ = 0;
    terminal_rows_ = 0;
}

void ExplorerApp::close_terminal_pane()
{
    // The close X ends every embedded shell (active and hidden, normal and elevated).
    stop_all_terminal_sessions();
    for (int i = 0; i < 4; ++i)
        terminal_sessions_[i].vt.reset(80, 24);
    terminal_pane_ = false;
    terminal_focus_ = false;
    relayout();
    invalidate();
}

void ExplorerApp::toggle_terminal_pane()
{
    if (terminal_visible()) {
        terminal_pane_ = false;
        terminal_focus_ = false;
        relayout();
        invalidate();
        return;
    }
    const bool prev_preview = preview_pane_;
    const bool prev_details = details_pane_;
    const bool prev_pane = terminal_pane_;
    const bool prev_focus = terminal_focus_;
    const TerminalMode mode = terminal_mode_;
    const bool is_admin = terminal_mode_is_admin(mode);
    if (preview_pane_ || details_pane_) {
        preview_pane_ = false;
        details_pane_ = false;
        preview_focus_ = false;
        disable_preview_state();
    }
    terminal_pane_ = true;
    terminal_focus_ = true;
    relayout();
    TerminalSession& s = active_terminal_session();
    const bool live = s.started && !s.exited && s.backend && !s.backend->exited();
    if (!live) {
        const bool ok = start_terminal_session(mode, !is_admin);
        if (!ok && is_admin) {
            preview_pane_ = prev_preview;
            details_pane_ = prev_details;
            terminal_pane_ = prev_pane;
            terminal_focus_ = prev_focus;
            relayout();
            set_notice(s.error.empty() ? L"Unable to start the elevated terminal." : s.error, true);
            invalidate();
            return;
        }
    } else if (!s.backend->set_active(true)) {
        const bool ok = start_terminal_session(mode, !is_admin);
        if (!ok && is_admin) {
            preview_pane_ = prev_preview;
            details_pane_ = prev_details;
            terminal_pane_ = prev_pane;
            terminal_focus_ = prev_focus;
            relayout();
            set_notice(s.error.empty() ? L"Unable to start the elevated terminal." : s.error, true);
            invalidate();
            return;
        }
    }
    invalidate();
}

void ExplorerApp::select_terminal_mode(TerminalMode mode)
{
    const bool is_admin = terminal_mode_is_admin(mode);
    if (is_admin && platform_.is_dev()) {
        set_notice(L"Elevated terminals are disabled in DEV mode.", true);
        invalidate();
        return;
    }
    const bool prev_preview = preview_pane_;
    const bool prev_details = details_pane_;
    const bool prev_pane = terminal_pane_;
    const bool prev_focus = terminal_focus_;
    const TerminalMode prev_mode = terminal_mode_;

    // Layout the pane slot so a new session gets the right cols/rows. The previous backend is
    // NOT touched until an admin helper connects successfully (UAC cancel keeps it running).
    if (preview_pane_ || details_pane_) {
        preview_pane_ = false;
        details_pane_ = false;
        preview_focus_ = false;
        disable_preview_state();
    }
    terminal_pane_ = true;
    terminal_focus_ = true;
    relayout();

    auto restore_previous = [&]() {
        preview_pane_ = prev_preview;
        details_pane_ = prev_details;
        terminal_pane_ = prev_pane;
        terminal_focus_ = prev_focus;
        terminal_mode_ = prev_mode;
        relayout();
    };

    TerminalSession& target = terminal_session(mode);
    bool target_live = target.started && !target.exited && target.backend && !target.backend->exited();
    const bool switching = mode != prev_mode;

    if (!switching) {
        if (!target_live) {
            const bool ok = start_terminal_session(mode, !is_admin);
            if (!ok && is_admin) {
                restore_previous();
                set_notice(target.error.empty() ? L"Unable to start the elevated terminal." : target.error, true);
                invalidate();
                return;
            }
        } else if (!target.backend->set_active(true)) {
            const bool ok = start_terminal_session(mode, !is_admin);
            if (!ok && is_admin) {
                restore_previous();
                set_notice(target.error.empty() ? L"Unable to start the elevated terminal." : target.error, true);
                invalidate();
                return;
            }
        }
        relayout();
        invalidate();
        return;
    }

    // Switching to a different mode.
    if (target_live) {
        // Reuse the persistent session (same process/history). For non-admin sessions only one
        // hidden console can be attached at a time, so detach the previous session first.
        TerminalSession& prev = terminal_session(prev_mode);
        if (!is_admin) {
            if (prev.backend && prev.started)
                prev.backend->set_active(false);
            if (target.backend->set_active(true)) {
                terminal_mode_ = mode;
                relayout();
                invalidate();
                return;
            }
            // Attach failed (console gone): replace with a fresh session.
            const bool ok = start_terminal_session(mode, true);
            if (!ok && is_admin) {
                restore_previous();
                set_notice(target.error.empty() ? L"Unable to start the elevated terminal." : target.error, true);
                invalidate();
                return;
            }
            terminal_mode_ = mode;
            relayout();
            invalidate();
            return;
        }
        // Admin backend does not touch the host console; resume it first, then detach prev.
        if (target.backend->set_active(true)) {
            if (prev.backend && prev.started)
                prev.backend->set_active(false);
            terminal_mode_ = mode;
            relayout();
            invalidate();
            return;
        }
        // Helper pipe gone: fall through to a fresh admin start while prev stays active.
    }

    if (is_admin) {
        const bool ok = start_terminal_session(mode, false);
        if (!ok) {
            restore_previous();
            set_notice(target.error.empty() ? L"Unable to start the elevated terminal." : target.error, true);
            invalidate();
            return;
        }
        TerminalSession& prev = terminal_session(prev_mode);
        if (prev.backend && prev.started)
            prev.backend->set_active(false);
        terminal_mode_ = mode;
        relayout();
        invalidate();
        return;
    }

    // Non-admin fresh start: start_terminal_session deactivates the previous session.
    start_terminal_session(mode, true);
    terminal_mode_ = mode;
    relayout();
    invalidate();
}

void ExplorerApp::terminal_sync_size()
{
    const int cols = std::max(1, layout_.terminal_cols);
    const int rows = std::max(1, layout_.terminal_rows);
    if (cols == terminal_cols_ && rows == terminal_rows_)
        return;
    terminal_cols_ = cols;
    terminal_rows_ = rows;
    for (int i = 0; i < 4; ++i) {
        TerminalSession& s = terminal_sessions_[i];
        if (!s.started)
            continue;
        s.vt.resize(cols, rows);
        if (s.backend)
            s.backend->resize(cols, rows);
    }
}

// ---- input forwarding ----

void ExplorerApp::terminal_write(const std::string& bytes)
{
    TerminalSession& s = active_terminal_session();
    if (!s.backend || !s.started || s.exited || bytes.empty())
        return;
    s.backend->write(bytes);
}

void ExplorerApp::terminal_char(wchar_t ch)
{
    TerminalSession& s = active_terminal_session();
    if (!s.started || s.exited)
        return;
    reset_terminal_caret_clock();
    terminal_write(utf8_encode(std::wstring(1, ch)));
    invalidate_caret();
}

void ExplorerApp::terminal_paste_clipboard()
{
    TerminalSession& s = active_terminal_session();
    if (!s.started || s.exited)
        return;
    std::wstring text;
    if (platform_.get_clipboard_text(text) && !text.empty()) {
        reset_terminal_caret_clock();
        terminal_write(utf8_encode(text));
        invalidate_caret();
    }
}

bool ExplorerApp::terminal_key(int vk, bool ctrl, bool shift, bool alt)
{
    if (!terminal_visible() || !terminal_focus_)
        return false;
    TerminalSession& s = active_terminal_session();
    if (!s.started || s.exited)
        return true;  // consume: list shortcuts must not fire behind the terminal pane
    reset_terminal_caret_clock();

    // Ctrl+V (or Ctrl+Shift+V) pastes clipboard text; Ctrl+Shift+letter keeps its control code.
    if (ctrl && !alt && vk == 'V') {
        terminal_paste_clipboard();
        return true;
    }
    if (ctrl && !alt && vk >= 'A' && vk <= 'Z') {
        const char byte = static_cast<char>(vk - 'A' + 1);
        terminal_write(std::string(1, byte));
        return true;
    }
    if (alt && !ctrl && vk >= 'A' && vk <= 'Z') {
        std::string seq = "\x1b";
        seq.push_back(static_cast<char>('a' + (vk - 'A')));
        terminal_write(seq);
        return true;
    }
    const int mod = 1 + (shift ? 1 : 0) + (alt ? 2 : 0) + (ctrl ? 4 : 0);
    auto csi_final = [&](char final_ch) {
        std::string seq = "\x1b[";
        if (mod > 1)
            seq += "1;" + std::to_string(mod);
        seq.push_back(final_ch);
        terminal_write(seq);
    };
    auto csi_tilde = [&](int code) {
        std::string seq = "\x1b[" + std::to_string(code);
        if (mod > 1)
            seq += ";" + std::to_string(mod);
        seq += "~";
        terminal_write(seq);
    };
    switch (vk) {
    case VK_RETURN: terminal_write("\r"); return true;
    case VK_BACK: terminal_write("\x7f"); return true;
    case VK_TAB:
        terminal_write(shift ? "\x1b[Z" : "\t");
        return true;
    case VK_ESCAPE: terminal_write("\x1b"); return true;
    case VK_UP: csi_final('A'); return true;
    case VK_DOWN: csi_final('B'); return true;
    case VK_RIGHT: csi_final('C'); return true;
    case VK_LEFT: csi_final('D'); return true;
    case VK_HOME: csi_final('H'); return true;
    case VK_END: csi_final('F'); return true;
    case VK_INSERT: csi_tilde(2); return true;
    case VK_DELETE: csi_tilde(3); return true;
    case VK_PRIOR: csi_tilde(5); return true;
    case VK_NEXT: csi_tilde(6); return true;
    case VK_F1: csi_final('P'); return true;
    case VK_F2: csi_final('Q'); return true;
    case VK_F3: csi_final('R'); return true;
    case VK_F4: csi_final('S'); return true;
    case VK_F5: csi_tilde(15); return true;
    case VK_F6: csi_tilde(17); return true;
    case VK_F7: csi_tilde(18); return true;
    case VK_F8: csi_tilde(19); return true;
    case VK_F9: csi_tilde(20); return true;
    case VK_F10: csi_tilde(21); return true;
    case VK_F11: csi_tilde(23); return true;
    case VK_F12: csi_tilde(24); return true;
    default:
        break;
    }
    // Printable characters arrive through char_input (WM_CHAR); the caller still consumes
    // the keydown so list shortcuts never run while the terminal has focus.
    return false;
}

}  // namespace ui
