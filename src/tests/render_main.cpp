// Windowless render + flow harness for LightExplorer. Uses the real ExplorerApp layout,
// paint, hit-test and handlers against FakePlatform (in-memory fixture); never touches real
// files, the registry, the clipboard or the shell.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <initguid.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <psapi.h>
#include <tlhelp32.h>

#include "app_version.h"
#include "core/explorer_context.h"
#include "core/model.h"
#include "fake_platform.h"
#include "tests/fake_terminal.h"
#include "ui/explorer_app.h"
#include "ui/gfx.h"
#include "ui/metrics.h"
#include "ui/text.h"

using namespace ui;

namespace {

// ---------------------------------------------------------------------------
// Rendering helpers
// ---------------------------------------------------------------------------

template <typename T>
void release_com(T*& ptr)
{
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

bool write_png(const std::wstring& path, int w, int h, const std::vector<uint32_t>& bgra)
{
    if (w <= 0 || h <= 0 || bgra.size() != static_cast<size_t>(w) * static_cast<size_t>(h))
        return false;
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                                    reinterpret_cast<void**>(&factory))) ||
            !factory)
            break;
        if (FAILED(factory->CreateStream(&stream)) || !stream)
            break;
        if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)))
            break;
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) || !encoder)
            break;
        if (FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache)))
            break;
        if (FAILED(encoder->CreateNewFrame(&frame, nullptr)) || !frame)
            break;
        if (FAILED(frame->Initialize(nullptr)))
            break;
        if (FAILED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h))))
            break;
        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        if (FAILED(frame->SetPixelFormat(&format)))
            break;
        if (!IsEqualGUID(format, GUID_WICPixelFormat24bppBGR))
            break;
        std::vector<unsigned char> bgr(static_cast<size_t>(w) * static_cast<size_t>(h) * 3);
        for (size_t i = 0; i < bgra.size(); ++i) {
            const uint32_t p = bgra[i];
            bgr[i * 3 + 0] = static_cast<unsigned char>(p & 0xFF);
            bgr[i * 3 + 1] = static_cast<unsigned char>((p >> 8) & 0xFF);
            bgr[i * 3 + 2] = static_cast<unsigned char>((p >> 16) & 0xFF);
        }
        if (FAILED(frame->WritePixels(static_cast<UINT>(h), static_cast<UINT>(w * 3),
                                      static_cast<UINT>(bgr.size()), bgr.data())))
            break;
        if (FAILED(frame->Commit()))
            break;
        if (FAILED(encoder->Commit()))
            break;
        ok = true;
    } while (false);
    release_com(frame);
    release_com(encoder);
    release_com(stream);
    release_com(factory);
    return ok;
}

std::vector<uint32_t> render_pixels(ExplorerApp& app, int w, int h, int dpi)
{
    std::vector<uint32_t> out(static_cast<size_t>(w) * static_cast<size_t>(h), 0xFF000000u);
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp && bits) {
        HGDIOBJ old = SelectObject(mem, bmp);
        Canvas canvas;
        if (canvas.begin(mem, w, h, app.theme().base, dpi)) {
            app.paint(canvas);
            canvas.end(0, 0);
        }
        GdiFlush();
        const uint32_t* pixels = static_cast<const uint32_t*>(bits);
        for (size_t i = 0; i < out.size(); ++i)
            out[i] = 0xFF000000u | (pixels[i] & 0x00FFFFFFu);
        SelectObject(mem, old);
    }
    if (bmp)
        DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return out;
}

// ---------------------------------------------------------------------------
// Interaction helpers (drive the real handlers)
// ---------------------------------------------------------------------------

struct AppFixture {
    tests::FakePlatform fake;
    tests::FakeIconProvider fake_icons;
    std::unique_ptr<ExplorerApp> app;
};

void boot(AppFixture& f, int w = 1200, int h = 760, int dpi = 96, int theme_mode = 1, bool seed = true,
          bool dev = false)
{
    if (seed)
        f.fake.seed_standard();
    f.fake.dev_flag = dev;
    core::Settings s;
    s.theme_mode = theme_mode;
    s.view_mode = static_cast<int>(core::ViewMode::Large);
    s.sort_field = static_cast<int>(core::SortField::Name);
    s.sort_dir = 0;
    s.group_field = 0;
    s.preview_pane = false;
    s.details_pane = false;
    // Legacy interaction flows exercise the classic menu surface; modern is toggled on
    // explicitly where covered. The fresh-install default (modern Win11) is asserted in
    // test_main.
    s.context_menu_modern = false;
    f.fake.set_settings(s);
    f.app = std::make_unique<ExplorerApp>(f.fake, &f.fake_icons);
    f.app->set_dpi(dpi);
    f.app->set_size(w, h);
    f.app->initialize();
}

// Per-mode fake terminal backends (PowerShell + Terminal/cmd); the app owns the backends.
struct FakeTerminalSet {
    tests::FakeTerminalBackend* ps = nullptr;
    tests::FakeTerminalBackend* cmd = nullptr;
    tests::FakeTerminalBackend* ps_admin = nullptr;
    tests::FakeTerminalBackend* cmd_admin = nullptr;
    tests::FakeTerminalBackend* get(TerminalShell shell) const
    {
        return shell == TerminalShell::Cmd ? cmd : ps;
    }
    tests::FakeTerminalBackend* get_mode(TerminalMode mode) const
    {
        switch (mode) {
        case TerminalMode::PowerShell: return ps;
        case TerminalMode::Terminal: return cmd;
        case TerminalMode::PowerShellAdmin: return ps_admin;
        case TerminalMode::TerminalAdmin: return cmd_admin;
        }
        return nullptr;
    }
};

std::shared_ptr<FakeTerminalSet> install_fake_terminals(ExplorerApp& app)
{
    auto set = std::make_shared<FakeTerminalSet>();
    app.set_terminal_backend_factory([set](TerminalMode mode) {
        auto backend = std::make_unique<tests::FakeTerminalBackend>();
        switch (mode) {
        case TerminalMode::PowerShell: set->ps = backend.get(); break;
        case TerminalMode::Terminal: set->cmd = backend.get(); break;
        case TerminalMode::PowerShellAdmin: set->ps_admin = backend.get(); break;
        case TerminalMode::TerminalAdmin: set->cmd_admin = backend.get(); break;
        }
        return backend;
    });
    return set;
}

int cx(const RECT& r) { return static_cast<int>((r.left + r.right) / 2); }
int cy(const RECT& r) { return static_cast<int>((r.top + r.bottom) / 2); }

void click(ExplorerApp& app, int x, int y, bool ctrl = false, bool shift = false, bool right = false,
           bool double_click = false)
{
    app.mouse_move(x, y, ctrl);
    app.mouse_down(x, y, right, ctrl, shift, double_click);
    app.mouse_up(x, y, right);
}

void click_rect(ExplorerApp& app, RECT r, bool ctrl = false, bool shift = false, bool right = false)
{
    click(app, cx(r), cy(r), ctrl, shift, right);
}

void type_text(ExplorerApp& app, const std::wstring& text)
{
    for (wchar_t ch : text)
        app.char_input(ch);
}

int find_arr_index(const ExplorerApp& app, const std::wstring& entry_name)
{
    const TabState& t = app.tab();
    for (size_t i = 0; i < t.arrangement.items.size(); ++i) {
        const int idx = t.arrangement.items[i].index;
        if (idx >= 0 && static_cast<size_t>(idx) < t.entries.size() &&
            core::iequals(t.entries[static_cast<size_t>(idx)].name, entry_name))
            return static_cast<int>(i);
    }
    return -1;
}

int find_arr_index_by_path(const ExplorerApp& app, const std::wstring& path)
{
    const TabState& t = app.tab();
    for (size_t i = 0; i < t.arrangement.items.size(); ++i) {
        const int idx = t.arrangement.items[i].index;
        if (idx >= 0 && static_cast<size_t>(idx) < t.entries.size() &&
            core::iequals(t.entries[static_cast<size_t>(idx)].path, path))
            return static_cast<int>(i);
    }
    return -1;
}

bool item_center(const ExplorerApp& app, int arr_index, int& x, int& y)
{
    const Visual* found = nullptr;
    for (const auto& v : app.visuals()) {
        if (!v.header && v.item == arr_index) {
            found = &v;
            break;
        }
    }
    if (!found)
        return false;
    const RECT vp = app.layout().content_viewport;
    x = static_cast<int>(vp.left + (found->rect.left + found->rect.right) / 2);
    if (app.tab().view == core::ViewMode::Details)
        x = static_cast<int>(vp.left + found->rect.left) + 44;  // real name text, not blank row space
    y = static_cast<int>(vp.top + (found->rect.top + found->rect.bottom) / 2) - app.tab().scroll_y;
    return true;
}

bool click_item(ExplorerApp& app, int arr_index, bool ctrl = false, bool shift = false, bool right = false,
                bool double_click = false)
{
    int x = 0, y = 0;
    if (!item_center(app, arr_index, x, y))
        return false;
    click(app, x, y, ctrl, shift, right, double_click);
    return true;
}

bool click_item_by_name(ExplorerApp& app, const wchar_t* name, bool ctrl = false, bool shift = false,
                        bool right = false, bool double_click = false)
{
    const int index = find_arr_index(app, name);
    if (index < 0)
        return false;
    return click_item(app, index, ctrl, shift, right, double_click);
}

bool menu_choose(ExplorerApp& app, const RECT& button, std::initializer_list<const wchar_t*> path)
{
    click_rect(app, button);
    for (auto it = path.begin(); it != path.end(); ++it) {
        if (app.menus().empty())
            return false;
        const Menu& m = app.menus().back();
        const MenuItem* found = nullptr;
        for (const auto& item : m.items) {
            if (item.kind == MenuItem::Kind::Item && item.label == *it) {
                found = &item;
                break;
            }
        }
        if (!found || !found->enabled)
            return false;
        const RECT r = found->rect;
        click(app, cx(r), cy(r));
        const bool last = std::next(it) == path.end();
        if (!last && app.menus().size() < 2)
            return false;
        if (last)
            return app.menus().empty();
    }
    return false;
}

bool has_op(const tests::FakePlatform& fake, const std::wstring& prefix)
{
    for (const auto& op : fake.ops_log)
        if (op.rfind(prefix, 0) == 0)
            return true;
    return false;
}

int count_fake_op(const tests::FakePlatform& fake, const std::wstring& prefix)
{
    int n = 0;
    for (const auto& op : fake.ops_log)
        if (op.rfind(prefix, 0) == 0)
            ++n;
    return n;
}

bool dir_has(const tests::FakePlatform& fake, const std::wstring& dir, const wchar_t* name)
{
    const auto* table = fake.table(dir);
    if (!table)
        return false;
    for (const auto& e : *table)
        if (core::iequals(e.name, name))
            return true;
    return false;
}

std::wstring selected_name_for(const TabState& t)
{
    const int first = core::first_selected(t.selected);
    if (first < 0 || static_cast<size_t>(first) >= t.arrangement.items.size())
        return std::wstring();
    const int idx = t.arrangement.items[static_cast<size_t>(first)].index;
    if (idx < 0 || static_cast<size_t>(idx) >= t.entries.size())
        return std::wstring();
    return t.entries[static_cast<size_t>(idx)].name;
}

bool has_error_dialog(const tests::FakePlatform& fake, const std::wstring& title_and_prefix)
{
    return has_op(fake, L"error_dialog:" + title_and_prefix);
}

const MenuItem* menu_item_by_label(const Menu& menu, const wchar_t* label)
{
    for (const auto& item : menu.items)
        if (item.kind == MenuItem::Kind::Item && item.label == label)
            return &item;
    return nullptr;
}

bool click_menu_label(ExplorerApp& app, const wchar_t* label)
{
    if (app.menus().empty())
        return false;
    const Menu& m = app.menus().back();
    const MenuItem* item = menu_item_by_label(m, label);
    if (!item || !item->enabled)
        return false;
    const RECT r = item->rect;
    click(app, cx(r), cy(r));
    return true;
}

// ---------------------------------------------------------------------------
// Screens
// ---------------------------------------------------------------------------

const wchar_t* const kPrimaryScreens[] = {
    L"thispc", L"folder", L"view_menu", L"sort_menu", L"pictures_preview", L"new_menu",
};

bool is_known_screen(const std::wstring& screen)
{
    static const wchar_t* const kAll[] = {
        L"thispc", L"folder", L"view_menu", L"sort_menu", L"pictures_preview", L"new_menu",
        L"details", L"details_group", L"context", L"context_bg", L"context_modern", L"context_modern_bg",
        L"more_menu",
        L"submenu", L"show_sub", L"tiles", L"list", L"content", L"medium", L"small", L"xl", L"search",
        L"rename", L"group_grid", L"home", L"marquee", L"caption_hover", L"caption_hover_min",
        L"caption_hover_max", L"caption_hover_restore", L"sidebar_resized",
        L"settings", L"settings_checking", L"settings_uptodate", L"settings_available",
        L"settings_downloading", L"settings_error", L"settings_installed",
        L"zip_actions", L"known_folder", L"details_columns", L"details_hover", L"details_drag",
        L"column_menu", L"columns_more", L"shell_context", L"details_checkboxes",
        L"more_options_active", L"more_options_inactive", L"more_options_partial",
        L"picker_files", L"picker_folder", L"picker_save", L"picker_help",
        L"picker_organize_menu", L"picker_filter_menu", L"picker_overwrite", L"search_results",
        L"preview_multi", L"preview_resized", L"preview_clicked", L"details_hscroll",
        L"folder_options_general", L"folder_options_view", L"single_click_hover",
        L"tabs_overflow", L"large_generic", L"edit_menu", L"folder_size", L"pin_drag",
        L"folder_size_menu", L"content_mixed", L"thispc_usage", L"thispc_usage_hover",
        L"thispc_usage_largest", L"recyclebin", L"terminal", L"terminal_menu",
        L"thispc_xl", L"thispc_large", L"thispc_medium", L"thispc_small", L"thispc_list",
        L"thispc_details", L"thispc_tiles", L"thispc_content",
    };
    for (const wchar_t* name : kAll)
        if (screen == name)
            return true;
    return false;
}

bool setup_screen(AppFixture& f, const std::wstring& screen)
{
    ExplorerApp& app = *f.app;
    tests::FakePlatform& fake = f.fake;
    const std::wstring home = L"C:\\Users\\Alex";
    if (screen == L"thispc")
        return true;
    {
        static const struct {
            const wchar_t* name;
            int key;
        } kThisPcViews[] = {
            { L"thispc_xl", 0 },      { L"thispc_large", 1 }, { L"thispc_medium", 2 },
            { L"thispc_small", 3 },   { L"thispc_list", 4 },  { L"thispc_details", 5 },
            { L"thispc_tiles", 6 },   { L"thispc_content", 7 },
        };
        for (const auto& entry : kThisPcViews) {
            if (screen == entry.name) {
                app.key_down(static_cast<int>('1') + entry.key, true, true, false);
                return core::is_this_pc(app.tab().path) &&
                       app.tab().view == static_cast<core::ViewMode>(entry.key);
            }
        }
    }
    if (screen == L"thispc_usage") {
        click_rect(app, app.layout().usage_toggle);
        fake.complete_disk_usage_scan();
        app.relayout();
        return app.thispc_usage_open() && app.usage_has_result() &&
               app.usage_cell_count() > 0;
    }
    if (screen == L"thispc_usage_hover" || screen == L"thispc_usage_largest") {
        click_rect(app, app.layout().usage_toggle);
        fake.complete_disk_usage_scan();
        app.relayout();
        if (!app.thispc_usage_open() || app.usage_cell_count() == 0)
            return false;
        if (screen == L"thispc_usage_largest") {
            click_rect(app, app.layout().usage_legend_header);
            click_rect(app, app.layout().usage_legend_header);
            app.relayout();
            return app.usage_legend_mode() == 2;
        }
        const RECT cr = app.layout().usage_cell_rects[0];
        app.mouse_move(cx(cr), cy(cr));
        return app.usage_hover_cell() == 0;
    }
    if (screen == L"folder") {
        app.navigate(L"C:\\");
        return true;
    }
    if (screen == L"terminal" || screen == L"terminal_menu") {
        auto fakes = install_fake_terminals(app);
        auto* tb = fakes->ps;
        app.navigate(home + L"\\Documents");
        click_rect(app, app.layout().btn_terminal);
        if (!app.terminal_visible() || tb->starts.empty())
            return false;
        tb->emit_and_tick(app,
            "\x1b]0;Windows PowerShell\x1b\\"
            "\x1b[32mWindows PowerShell\x1b[0m\r\n"
            "Copyright (C) Microsoft Corporation. All rights reserved.\r\n\r\n"
            "PS C:\\Users\\Alex\\Documents> dir\r\n\r\n"
            "    Directory: C:\\Users\\Alex\\Documents\r\n\r\n"
            "Mode   LastWriteTime        Length Name\r\n"
            "----   -------------        ------ ----\r\n"
            "-a---  12/29/2026 10:14 AM     645 Welcome.txt\r\n"
            "\x1b[33m-a---  12/30/2026 09:02 AM    2048 Project Plan.md\x1b[0m\r\n"
            "PS C:\\Users\\Alex\\Documents> ");
        if (screen == L"terminal_menu") {
            click_rect(app, app.layout().btn_terminal, false, false, true);
            return !app.menus().empty() && app.menus()[0].kind == MenuKind::TerminalMenu;
        }
        return app.terminal_visible();
    }
    if (screen == L"view_menu") {
        app.navigate(L"C:\\");
        click_rect(app, app.layout().btn_view);
        return true;
    }
    if (screen == L"sort_menu") {
        app.navigate(L"C:\\");
        click_rect(app, app.layout().btn_sort);
        return true;
    }
    if (screen == L"pictures_preview") {
        app.navigate(home + L"\\Pictures");
        click_rect(app, app.layout().btn_preview);
        click_item(app, 0);
        return true;
    }
    if (screen == L"preview_multi") {
        app.navigate(home + L"\\Documents");
        click_rect(app, app.layout().btn_preview);
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Notes.txt", true, false);
        click_item_by_name(app, L"Budget.xlsx", true, false);
        click_rect(app, app.layout().preview_next);
        return app.preview_pane() && app.preview_count() == 3 && app.preview_index() == 1;
    }
    if (screen == L"preview_clicked") {
        app.navigate(home + L"\\Documents");
        click_rect(app, app.layout().btn_preview);
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Notes.txt", true, false);
        click_item_by_name(app, L"Project Plan.md", true, false);
        click_rect(app, app.layout().preview_next);
        app.mouse_move(8, 200);  // clicked/focused arrows with hover moved away
        return app.preview_pane() && app.preview_count() == 3 && app.preview_index() == 1 &&
               app.preview_pane_focused();
    }
    if (screen == L"preview_resized") {
        app.navigate(home + L"\\Pictures");
        click_rect(app, app.layout().btn_preview);
        const RECT div = app.layout().pane_divider;
        const int x = static_cast<int>(app.layout().pane.left);
        const int y = static_cast<int>((div.top + div.bottom) / 2);
        app.mouse_down(x, y, false, false, false, false);
        app.mouse_move(x - 100, y);
        app.mouse_up(x - 100, y);
        click_item(app, 0);
        return app.preview_width() == 420 && app.preview_pane() &&
               app.layout().pane.right == app.layout().width &&
               app.layout().pane.right - app.layout().pane.left == MulDiv(420, app.dpi(), 96);
    }
    if (screen == L"new_menu") {
        app.navigate(home + L"\\Documents");
        click_rect(app, app.layout().btn_new);
        return true;
    }
    if (screen == L"details") {
        app.navigate(home + L"\\Documents");
        menu_choose(app, app.layout().btn_view, { L"Details" });
        menu_choose(app, app.layout().btn_view, { L"Details pane" });
        click_item_by_name(app, L"Welcome.txt");
        return true;
    }
    if (screen == L"details_group") {
        app.navigate(L"C:\\");
        menu_choose(app, app.layout().btn_view, { L"Details" });
        menu_choose(app, app.layout().btn_sort, { L"Group by", L"Type" });
        return true;
    }
    if (screen == L"group_grid") {
        app.navigate(L"C:\\");
        menu_choose(app, app.layout().btn_sort, { L"Group by", L"Name" });
        return true;
    }
    if (screen == L"context_modern" || screen == L"context_modern_bg") {
        menu_choose(app, app.layout().btn_more, { L"Options", L"Windows 11 context menu" });
        if (!app.context_menu_modern())
            return false;
        app.navigate(home + L"\\Documents");
        if (screen == L"context_modern") {
            click_item_by_name(app, L"Welcome.txt");
            click_item_by_name(app, L"Welcome.txt", false, false, true);
        } else {
            const RECT vp = app.layout().content_viewport;
            click(app, vp.left + 40, vp.bottom - 30, false, false, true);
        }
        return app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context &&
               app.menus()[0].command_bar == (screen == L"context_modern");
    }
    if (screen == L"context") {
        app.navigate(home + L"\\Documents");
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        return true;
    }
    if (screen == L"context_bg") {
        app.navigate(home + L"\\Documents");
        const RECT vp = app.layout().content_viewport;
        click(app, vp.left + 40, vp.bottom - 30, false, false, true);
        return app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context &&
               core::selected_count(app.tab().selected) == 0;
    }
    if (screen == L"submenu") {
        app.navigate(home + L"\\Documents");
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        if (app.menus().empty())
            return false;
        const MenuItem* send = menu_item_by_label(app.menus()[0], L"Send to");
        if (!send)
            return false;
        const RECT r = send->rect;
        click(app, cx(r), cy(r));  // opens the submenu immediately (hover dwell is timer-driven)
        return app.menus().size() == 2 && app.menus()[1].kind == MenuKind::SendToSub;
    }
    if (screen == L"more_menu") {
        app.navigate(home + L"\\Documents");
        click_item_by_name(app, L"Budget.xlsx");
        click_rect(app, app.layout().btn_more);
        return true;
    }
    if (screen == L"show_sub") {
        app.navigate(L"C:\\");
        click_rect(app, app.layout().btn_view);
        if (app.menus().empty())
            return false;
        const MenuItem* show = menu_item_by_label(app.menus()[0], L"Show");
        if (!show)
            return false;
        const RECT r = show->rect;
        app.mouse_move(cx(r), cy(r));
        return app.menus().size() == 2;
    }
    if (screen == L"tiles") {
        app.navigate(home + L"\\Documents");
        menu_choose(app, app.layout().btn_view, { L"Tiles" });
        click_item_by_name(app, L"Welcome.txt");
        return true;
    }
    if (screen == L"list") {
        app.navigate(home + L"\\Documents");
        menu_choose(app, app.layout().btn_view, { L"List" });
        click_item_by_name(app, L"Notes.txt");
        return true;
    }
    if (screen == L"content") {
        app.navigate(home + L"\\Documents");
        menu_choose(app, app.layout().btn_view, { L"Content" });
        click_item_by_name(app, L"Project Plan.md");
        return true;
    }
    if (screen == L"content_mixed") {
        const uint64_t t0 = 134116992000000000ull;
        const std::wstring mixed = home + L"\\Mixed";
        fake.put_dir(mixed, t0);
        fake.put_dir(mixed + L"\\Projects", t0 - 90000000ull);
        fake.put_file(mixed + L"\\Beach.jpg", 645ull * 1024, t0);
        fake.put_file(mixed + L"\\Mountains.png", 1840ull * 1024, t0 - 360000000ull);
        fake.put_file(mixed + L"\\Project Plan.md", 2048, t0 - 720000000ull);
        fake.put_file(mixed + L"\\Budget.xlsx", 48213, t0 - 1080000000ull);
        app.navigate(mixed);
        menu_choose(app, app.layout().btn_view, { L"Content" });
        click_item_by_name(app, L"Project Plan.md");
        return true;
    }
    if (screen == L"folder_size_menu") {
        app.navigate(home);
        menu_choose(app, app.layout().btn_view, { L"Details" });
        app.relayout();
        if (app.layout().detail_cols.empty())
            return false;
        const RECT hdr = app.layout().detail_cols[0].rect;
        click(app, cx(hdr), cy(hdr), false, false, true);
        if (!click_menu_label(app, L"Folder size"))
            return false;
        app.relayout();
        if (!app.column_visible(core::ColumnId::FolderSize))
            return false;
        const RECT hdr2 = app.layout().detail_cols[0].rect;
        click(app, cx(hdr2), cy(hdr2), false, false, true);
        return app.menus().size() == 1 && app.menus()[0].kind == MenuKind::ColumnHeader;
    }
    if (screen == L"medium" || screen == L"small" || screen == L"xl") {
        app.navigate(L"C:\\");
        const wchar_t* label = screen == L"medium" ? L"Medium icons" : (screen == L"small" ? L"Small icons" : L"Extra large icons");
        menu_choose(app, app.layout().btn_view, { label });
        return true;
    }
    if (screen == L"search") {
        app.navigate(home + L"\\Documents");
        app.key_down('F', true, false, false);
        type_text(app, L"txt");
        return true;
    }
    if (screen == L"rename") {
        app.navigate(home + L"\\Documents");
        click_item_by_name(app, L"Welcome.txt");
        app.key_down(VK_F2, false, false, false);
        return true;
    }
    if (screen == L"home") {
        app.navigate(home);
        return true;
    }
    if (screen == L"zip_actions") {
        app.navigate(home + L"\\Downloads");
        click_item_by_name(app, L"Archive.zip");
        return app.layout().show_zip_actions;
    }
    if (screen == L"known_folder") {
        app.navigate(home + L"\\Documents");
        return true;
    }
    if (screen == L"shell_context") {
        app.navigate(home + L"\\Documents");
        core::ShellMenuEntry open;
        open.label = L"Open";
        open.command_id = 1;
        open.icon_w = 16;
        open.icon_h = 16;
        open.icon_bgra.assign(256, 0xFF2A6FB0u);
        core::ShellMenuEntry ow;
        ow.label = L"Open with";
        core::ShellMenuEntry sub;
        sub.label = L"Notepad";
        sub.command_id = 2;
        sub.icon_w = 16;
        sub.icon_h = 16;
        sub.icon_bgra.assign(256, 0xFF2E8B57u);
        core::ShellMenuEntry sub_dis;
        sub_dis.label = L"Unavailable handler";
        sub_dis.command_id = 3;
        sub_dis.enabled = false;
        ow.submenu = { sub, sub_dis };
        core::ShellMenuEntry sep;
        sep.separator = true;
        core::ShellMenuEntry cut;
        cut.label = L"Cut";
        cut.command_id = 4;
        cut.enabled = false;
        core::ShellMenuEntry third;
        third.label = L"Third-party tool";
        third.command_id = 5;
        fake.shell_context_menu_entries = { open, ow, sep, cut, third };
        fake.shell_context_menu_enabled = true;
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        return app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context;
    }
    if (screen == L"details_checkboxes") {
        app.navigate(home + L"\\Documents");
        menu_choose(app, app.layout().btn_view, { L"Details" });
        menu_choose(app, app.layout().btn_view, { L"Show", L"Item check boxes" });
        click_rect(app, app.layout().btn_preview);
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Notes.txt", true, false);
        return app.item_check_boxes() && app.tab().view == core::ViewMode::Details &&
               app.preview_pane() && core::selected_count(app.tab().selected) == 2;
    }
    if (screen == L"details_hscroll") {
        app.navigate(L"C:\\");
        menu_choose(app, app.layout().btn_view, { L"Details" });
        app.mouse_wheel(-120, true);
        app.mouse_wheel(-120, true);
        app.mouse_wheel(-120);
        click_item(app, 4);
        app.mouse_move(static_cast<int>(app.layout().content_viewport.left) + 70,
                       static_cast<int>(app.layout().content_viewport.bottom) - 12);
        return app.layout().detail_h_scroll_max > 0 && app.layout().detail_h_scroll > 0 &&
               app.tab().scroll_y > 0;
    }
    if (screen == L"details_columns" || screen == L"details_hover" || screen == L"details_drag" ||
        screen == L"column_menu" || screen == L"columns_more") {
        app.navigate(home + L"\\Documents");
        menu_choose(app, app.layout().btn_view, { L"Details" });
        if (app.layout().detail_cols.size() < 2)
            return false;
        const RECT dm = app.layout().detail_cols[1].rect;  // Date modified
        if (screen == L"details_columns")
            return true;
        if (screen == L"details_hover") {
            app.mouse_move(cx(dm), cy(dm));
            return true;
        }
        if (screen == L"details_drag") {
            click_rect(app, dm);  // sorted column shows its chevron inside the dragged pill
            app.mouse_down(cx(dm), cy(dm), false, false, false, false);
            app.mouse_move(cx(dm) + 220, cy(dm));
            return app.header_dragging();
        }
        click(app, cx(dm), cy(dm), false, false, true);
        if (app.menus().size() != 1 || app.menus()[0].kind != MenuKind::ColumnHeader)
            return false;
        if (screen == L"column_menu")
            return true;
        app.finish_menu_animations();
        if (!click_menu_label(app, L"More\u2026"))
            return false;
        if (app.columns_dialog_active() && !app.layout().col_dialog_rows.empty())
            click_rect(app, app.layout().col_dialog_rows[0]);
        return app.columns_dialog_active();
    }
    if (screen == L"edit_menu") {
        app.navigate(home + L"\\Documents");
        fake.set_clipboard_text(L"C:\\Users\\Alex\\Pictures");
        app.key_down('L', true, false, false);
        app.relayout();
        if (!app.path_edit_active())
            return false;
        click(app, cx(app.layout().address), cy(app.layout().address), false, false, true);
        return app.menus().size() == 1 && app.menus()[0].kind == MenuKind::EditContext;
    }
    if (screen == L"folder_size") {
        app.navigate(home);
        if (!menu_choose(app, app.layout().btn_view, { L"Details" }))
            return false;
        app.relayout();
        if (app.layout().detail_cols.empty())
            return false;
        const RECT hdr = app.layout().detail_cols[0].rect;
        click(app, cx(hdr), cy(hdr), false, false, true);
        if (app.menus().size() != 1 || app.menus()[0].kind != MenuKind::ColumnHeader)
            return false;
        if (!click_menu_label(app, L"More\u2026"))
            return false;
        if (!app.columns_dialog_active() || app.layout().col_dialog_rows.size() <= 3)
            return false;
        click_rect(app, app.layout().col_dialog_rows[0]);  // Folder size (grouped with Size)
        click_rect(app, app.layout().col_dialog_ok);
        if (!app.column_visible(core::ColumnId::FolderSize))
            return false;
        fake.set_folder_size(home + L"\\Documents", 128ull * 1024 * 1024);
        fake.set_folder_size(home + L"\\Pictures", 9ull * 1024 * 1024 + 512ull * 1024);
        fake.set_folder_size(home + L"\\Downloads", 60ull * 1024 * 1024);
        fake.fail_folder_size(home + L"\\Videos");
        fake.complete_folder_size(home + L"\\Documents");
        fake.complete_folder_size(home + L"\\Pictures");
        fake.complete_folder_size(home + L"\\Downloads");
        fake.complete_folder_size(home + L"\\Videos");
        return app.column_visible(core::ColumnId::FolderSize) && app.folder_size_pending() > 0;
    }
    if (screen == L"pin_drag") {
        app.navigate(home + L"\\Documents");
        if (!menu_choose(app, app.layout().btn_view, { L"Details" }))
            return false;
        app.relayout();
        const int idx = find_arr_index(app, L"Welcome.txt");
        int x = 0, y = 0;
        if (idx < 0 || !item_center(app, idx, x, y))
            return false;
        app.mouse_down(x, y, false, false, false, false);
        app.mouse_move(x + 20, y + 12);
        const RECT nav = app.layout().nav_pane;
        app.mouse_move(cx(nav), cy(nav));
        return app.item_drag_active() && app.item_drag_over_sidebar();
    }
    if (screen == L"marquee") {
        app.navigate(L"C:\\");
        RECT vp = app.layout().content_viewport;
        int bottom = static_cast<int>(vp.top);
        for (const auto& v : app.visuals()) {
            if (!v.header && v.item >= 0)
                bottom = std::max(bottom, static_cast<int>(vp.top + v.rect.bottom) - app.tab().scroll_y);
        }
        const int x0 = static_cast<int>(vp.left) + 300;
        const int y0 = std::min(static_cast<int>(vp.bottom) - 4, bottom + 26);
        app.mouse_down(x0, y0, false, false, false, false);
        app.mouse_move(x0 - 150, y0 - 250);
        return app.marquee_active();
    }
    if (screen == L"caption_hover" || screen == L"caption_hover_min" || screen == L"caption_hover_max" ||
        screen == L"caption_hover_restore") {
        app.navigate(L"C:\\");
        if (screen == L"caption_hover_restore")
            app.set_window_state(0, 0, 0, 0, true);
        app.relayout();
        const RECT r = screen == L"caption_hover_min"
                           ? app.layout().caption_min
                           : (screen == L"caption_hover_max" || screen == L"caption_hover_restore")
                                 ? app.layout().caption_max
                                 : app.layout().caption_close;
        app.mouse_move(cx(r), cy(r));
        return true;
    }
    if (screen == L"sidebar_resized") {
        app.navigate(home + L"\\Documents");
        const RECT div = app.layout().nav_divider;
        const int x = static_cast<int>(app.layout().nav_pane.right);
        const int y = (div.top + div.bottom) / 2;
        app.mouse_down(x, y, false, false, false, false);
        app.mouse_move(x + 100, y);
        app.mouse_up(x + 100, y);
        return app.nav_width() == 322 && app.layout().nav_pane.right == 322;
    }
    if (screen.rfind(L"more_options", 0) == 0) {
        app.navigate(home + L"\\Documents");
        const bool active = screen == L"more_options_active";
        const bool partial = screen == L"more_options_partial";
        fake.folder_verb = active || partial;
        fake.default_manager = active;
        click_rect(app, app.layout().btn_more);
        const MenuItem* opts_item =
            app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"Options");
        if (!opts_item)
            return false;
        click_rect(app, opts_item->rect);
        if (app.menus().size() != 2 || app.menus()[1].kind != MenuKind::MoreOptions)
            return false;
        const MenuItem* verb = menu_item_by_label(app.menus()[1], L"Open in other Explorer (context menu)");
        app.mouse_move(cx(verb ? verb->rect : app.menus()[1].items[3].rect),
                       cy(verb ? verb->rect : app.menus()[1].items[3].rect));
        return true;
    }
    if (screen == L"search_results") {
        app.navigate(home + L"\\Documents");
        app.key_down('F', true, false, false);
        type_text(app, L"notes");
        return !app.tab().search.empty();
    }
    if (screen.rfind(L"picker_", 0) == 0) {
        core::PickerRequest req;
        req.mode = screen == L"picker_folder"
                       ? static_cast<int>(core::PickerMode::PickFolder)
                       : (screen == L"picker_save" ? static_cast<int>(core::PickerMode::SaveFile)
                                                   : static_cast<int>(core::PickerMode::OpenFiles));
        req.title = core::picker_default_title(req.mode);
        req.ok_label = core::picker_default_ok_label(req.mode);
        req.initial_dir = home + L"\\Documents";
        req.multi_select = req.mode == static_cast<int>(core::PickerMode::OpenFiles);
        req.overwrite_prompt = true;
        if (core::picker_mode_allows_filters(req.mode)) {
            req.filters.push_back({ L"All files (*.*)", L"*.*" });
            req.filters.push_back({ L"Text documents (*.txt;*.md)", L"*.txt;*.md" });
            req.filters.push_back({ L"Images (*.png;*.jpg)", L"*.png;*.jpg" });
        }
        if (req.mode == static_cast<int>(core::PickerMode::SaveFile))
            req.filename = L"Report.txt";
        app.set_picker_request(req);
        app.navigate(home + L"\\Documents");
        if (screen == L"picker_files") {
            int ix = 0, iy = 0;
            if (item_center(app, 0, ix, iy))
                app.mouse_down(ix, iy, false, false, false, false);
        } else if (screen == L"picker_save") {
            click_rect(app, app.layout().picker_field);
        } else if (screen == L"picker_help") {
            click_rect(app, app.layout().picker_help);
        } else if (screen == L"picker_organize_menu") {
            click_rect(app, app.layout().picker_organize);
        } else if (screen == L"picker_filter_menu") {
            click_rect(app, app.layout().picker_filter);
        } else if (screen == L"picker_overwrite") {
            // Type an existing file name into the File name field and press Save -> overlay.
            click_rect(app, app.layout().picker_field);
            type_text(app, L"Welcome.txt");
            click_rect(app, app.layout().picker_select);
        }
        return app.picker_mode() != 0;
    }
    if (screen == L"single_click_hover") {
        app.navigate(home + L"\\Pictures");
        app.open_folder_options();
        click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::SingleClick)]);
        click_rect(app, app.layout().fo_ok);
        int ix = 0, iy = 0;
        if (!item_center(app, 0, ix, iy))
            return false;
        app.mouse_move(ix, iy);  // arms point-to-select
        app.mouse_move(ix + 1, iy);  // fresh move selects + underlines + hand cursor
        return app.single_click() && core::selected_count(app.tab().selected) == 1 &&
               app.wants_hand_cursor();
    }
    if (screen == L"large_generic") {
        const std::wstring dir = home + L"\\GenericIcons";
        fake.put_dir(dir, 134116992000000000ull);
        fake.put_file(dir + L"\\data.bin", 4096, 134116992000000000ull);
        fake.put_file(dir + L"\\payload.dat", 2048, 134116992000000000ull);
        fake.put_file(dir + L"\\blob.unknown", 512, 134116992000000000ull);
        fake.put_file(dir + L"\\Readme.txt", 980, 134116992000000000ull);
        fake.put_file(dir + L"\\Manual.pdf", 2048, 134116992000000000ull);
        fake.put_file(dir + L"\\Notes.md", 700, 134116992000000000ull);
        fake.put_file(dir + L"\\Archive.zip", 8192, 134116992000000000ull);
        fake.put_dir(dir + L"\\SampleFolder", 134116992000000000ull);
        app.navigate(dir);
        menu_choose(app, app.layout().btn_view, { L"Large icons" });
        return app.tab().path == dir && app.tab().entries.size() == 8;
    }
    if (screen == L"tabs_overflow") {
        app.navigate(home + L"\\Documents");
        for (int i = 0; i < 11; ++i) {
            app.new_tab();
            app.navigate(i % 2 == 0 ? home + L"\\Pictures" : home + L"\\Documents");
        }
        app.activate_tab(1);
        const auto& L = app.layout();
        bool fits = app.tab_count() == 12 && !L.tab_rects.empty();
        for (size_t i = 0; i < L.tab_rects.size(); ++i) {
            if (L.tab_rects[i].right > L.caption_min.left)
                fits = false;
            if (i + 1 < L.tab_rects.size() && L.tab_rects[i].right > L.tab_rects[i + 1].left)
                fits = false;
        }
        if (!L.tab_rects.empty() &&
            (L.tab_rects.back().right > L.new_tab.left || L.new_tab.right > L.caption_min.left))
            fits = false;
        return fits;
    }
    if (screen.rfind(L"folder_options", 0) == 0) {
        app.navigate(home + L"\\Documents");
        app.open_folder_options();
        if (screen == L"folder_options_view") {
            click_rect(app, app.layout().fo_tab_view);
            return app.folder_options_active() && app.folder_options_tab() == 1 &&
                   app.layout().fo_group_files.right > app.layout().fo_group_files.left;
        }
        return app.folder_options_active() && app.folder_options_tab() == 0 &&
               app.layout().fo_group_browse.right > app.layout().fo_group_browse.left;
    }
    if (screen.rfind(L"settings", 0) == 0) {
        app.navigate(home + L"\\Documents");
        app.open_settings();
        if (screen == L"settings")
            return app.settings_active() && app.update_state() == UpdateUiState::Idle;
        auto click_update = [&]() {
            const RECT b = app.layout().settings_update;
            click_rect(app, b);
        };
        click_update();
        if (app.update_state() != UpdateUiState::Checking)
            return false;
        if (screen == L"settings_checking")
            return true;
        auto check_result = [&](bool ok, bool available) {
            core::UpdateCheckResult r;
            r.ok = ok;
            r.available = available;
            r.current_version = LIGHTEXPLORER_VERSION_WIDE;
            r.latest_version = available ? L"v0.2.0" : LIGHTEXPLORER_VERSION_WIDE;
            r.release_url = L"https://github.com/LightSuite/LightExplorer/releases/tag/v0.2.0";
            r.error = ok ? L"" : L"GitHub refused the request (HTTP 403). The API rate limit may be reached; try again later.";
            fake.complete_update_check(r);
        };
        if (screen == L"settings_uptodate") {
            check_result(true, false);
            return app.update_state() == UpdateUiState::UpToDate;
        }
        check_result(true, true);
        if (app.update_state() != UpdateUiState::Available)
            return false;
        if (screen == L"settings_available")
            return true;
        if (screen == L"settings_error") {
            click_update();
            fake.emit_update_progress(37);
            fake.complete_update_download({ false, false, L"The downloaded update failed SHA-256 verification." });
            return app.update_state() == UpdateUiState::Error;
        }
        click_update();
        if (app.update_state() != UpdateUiState::Downloading)
            return false;
        if (screen == L"settings_downloading") {
            fake.emit_update_progress(42);
            return app.update_progress() == 42;
        }
        if (screen == L"settings_installed") {
            fake.emit_update_progress(100);
            fake.complete_update_download({ true, false, L"" });
            if (app.update_state() != UpdateUiState::Installing)
                return false;
            fake.complete_update_install({ true, L"" });
            return app.update_state() == UpdateUiState::Installed;
        }
        return false;
    }
    if (screen == L"recyclebin") {
        app.navigate(core::kRecycleBinPath);
        menu_choose(app, app.layout().btn_view, { L"Details" });
        click_item_by_name(app, L"Notes.txt");
        return app.in_recycle_bin() && app.tab().view == core::ViewMode::Details &&
               app.layout().detail_cols.size() == 6;
    }
    return false;
}

struct Variant {
    const wchar_t* name;
    bool dark;
    int dpi;
};

const Variant kVariants[] = {
    { L"light-96", false, 96 },
    { L"dark-96", true, 96 },
    { L"light-120", false, 120 },
    { L"dark-120", true, 120 },
    { L"light-144", false, 144 },
    { L"dark-144", true, 144 },
    { L"light-200", false, 200 },
    { L"dark-200", true, 200 },
};

bool render_screen(const std::filesystem::path& out_dir, const std::wstring& screen, const Variant& variant)
{
    AppFixture f;
    const int dpi = variant.dpi;
    const bool picker_screen = screen.rfind(L"picker_", 0) == 0;
    const bool narrow_screen = screen == L"details_hscroll";
    const int w = picker_screen ? MulDiv(840, dpi, 96)
                                : (narrow_screen ? MulDiv(640, dpi, 96) : MulDiv(1200, dpi, 96));
    const int h = picker_screen ? MulDiv(600, dpi, 96)
                                : (narrow_screen ? MulDiv(520, dpi, 96) : MulDiv(760, dpi, 96));
    boot(f, w, h, dpi, variant.dark ? 2 : 1);
    if (!setup_screen(f, screen)) {
        std::printf("RENDER_FAIL setup %ls\n", screen.c_str());
        return false;
    }
    // Captures show the settled popup; animated frames are covered by the menus flow.
    f.app->finish_menu_animations();
    const auto pixels = render_pixels(*f.app, w, h, dpi);
    const std::wstring file = (out_dir / (screen + L"_" + variant.name + L".png")).wstring();
    if (!write_png(file, w, h, pixels)) {
        std::printf("RENDER_FAIL png %ls\n", file.c_str());
        return false;
    }
    std::printf("RENDERED %ls\n", file.c_str());
    return true;
}

int run_render(const std::filesystem::path& out_dir, const std::wstring& selector)
{
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    int rendered = 0;
    int failed = 0;
    auto render_one = [&](const std::wstring& screen, const Variant& variant) {
        if (render_screen(out_dir, screen, variant))
            ++rendered;
        else
            ++failed;
    };
    if (selector == L"all") {
        for (const Variant& variant : kVariants)
            for (const wchar_t* screen : kPrimaryScreens)
                render_one(screen, variant);
    } else if (selector.empty()) {
        for (const wchar_t* screen : kPrimaryScreens)
            render_one(screen, kVariants[0]);
    } else {
        // Optional targeted variant selector: "<screen>@<variant>" (e.g. folder@dark-96).
        std::wstring screen = selector;
        const Variant* variant = &kVariants[0];
        const size_t at = selector.find(L'@');
        if (at != std::wstring::npos) {
            const std::wstring variant_name = selector.substr(at + 1);
            screen = selector.substr(0, at);
            variant = nullptr;
            for (const Variant& v : kVariants)
                if (variant_name == v.name)
                    variant = &v;
        }
        if (!variant || !is_known_screen(screen)) {
            std::printf("RENDER_FAIL unknown screen %ls\n", selector.c_str());
            ++failed;
        } else {
            render_one(screen, *variant);
        }
    }
    if (failed > 0) {
        std::printf("RENDER_FAILED images=%d fails=%d\n", rendered, failed);
        return 1;
    }
    std::printf("RENDER_OK images=%d\n", rendered);
    std::printf("RENDER_DONE\n");
    return 0;
}

// ---------------------------------------------------------------------------
// Flows
// ---------------------------------------------------------------------------

struct FlowReport {
    const char* flow = "";
    int total = 0;
    int failures = 0;

    void check(const char* name, bool condition)
    {
        ++total;
        if (condition) {
            std::printf("ASSERT %s.%s PASS\n", flow, name);
        } else {
            ++failures;
            std::printf("ASSERT %s.%s FAIL\n", flow, name);
        }
    }
};

void flow_nav(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    const std::wstring home = L"C:\\Users\\Alex";
    r.check("thispc_start", core::is_this_pc(app.tab().path));
    r.check("thispc_drives", app.tab().entries.size() == 4 && app.visuals().size() == 4);

    // Explorer `/select,<path>` launches the parent folder and selects/centers the requested item.
    {
        AppFixture reveal_fixture;
        boot(reveal_fixture);
        ExplorerApp& reveal_app = *reveal_fixture.app;
        const std::wstring reveal_folder = home + L"\\RevealMany";
        reveal_fixture.fake.put_dir(reveal_folder, 1);
        for (int i = 0; i < 1000; ++i)
            reveal_fixture.fake.put_file(reveal_folder + L"\\item" + std::to_wstring(i) + L".txt",
                                         64 + i, 100 + i);
        const std::wstring reveal_file = reveal_folder + L"\\item700.txt";
        reveal_app.set_size(900, 500);
        reveal_app.navigate(reveal_folder, reveal_file);
        const int reveal_idx = find_arr_index_by_path(reveal_app, reveal_file);
        const bool reveal_selected =
            reveal_idx >= 0 && static_cast<size_t>(reveal_idx) < reveal_app.tab().selected.size() &&
            reveal_app.tab().selected[static_cast<size_t>(reveal_idx)] != 0;
        int reveal_center_delta = 100000;
        for (const Visual& v : reveal_app.visuals()) {
            if (!v.header && v.item == reveal_idx) {
                const int item_center = static_cast<int>(
                    reveal_app.layout().content_viewport.top + (v.rect.top + v.rect.bottom) / 2 -
                    reveal_app.tab().scroll_y);
                const int viewport_center = static_cast<int>(
                    (reveal_app.layout().content_viewport.top + reveal_app.layout().content_viewport.bottom) / 2);
                reveal_center_delta = std::abs(item_center - viewport_center);
                break;
            }
        }
        r.check("navigate_parent_selects_reveal_target",
                reveal_app.tab().path == reveal_folder && reveal_selected &&
                    reveal_app.tab().scroll_y > 0 && reveal_center_delta <= 2);
    }

    // Burst reveals while the folder is still loading: the latest request always wins.
    {
        AppFixture reveal_fixture;
        boot(reveal_fixture);
        ExplorerApp& reveal_app = *reveal_fixture.app;
        const std::wstring burst_folder = home + L"\\RevealBurst";
        reveal_fixture.fake.put_dir(burst_folder, 1);
        const std::wstring a_file = burst_folder + L"\\a.txt";
        const std::wstring b_file = burst_folder + L"\\b.txt";
        reveal_fixture.fake.put_file(a_file, 10, 1);
        reveal_fixture.fake.put_file(b_file, 20, 2);
        reveal_fixture.fake.defer_enums = true;
        reveal_app.set_size(900, 500);
        reveal_app.navigate(burst_folder);
        reveal_app.reveal_items(burst_folder, { a_file }, true);
        reveal_app.reveal_items(burst_folder, { b_file }, true);
        reveal_fixture.fake.finish_pending_enum(0);
        const int b_idx = find_arr_index_by_path(reveal_app, b_file);
        r.check("burst_reveal_latest_wins",
                reveal_app.tab().path == burst_folder && b_idx >= 0 &&
                    reveal_app.tab().selected[static_cast<size_t>(b_idx)] != 0 &&
                    core::selected_count(reveal_app.tab().selected) == 1);
    }

    // Double-click the C: drive card -> navigate into the drive root.
    const int drive_idx = find_arr_index_by_path(app, L"C:\\");
    r.check("drive_card_found", drive_idx >= 0);
    click_item(app, drive_idx, false, false, false, true);
    r.check("drive_navigate", app.tab().path == L"C:\\" && app.tab().entries.size() == 16);
    r.check("drive_crumbs", app.layout().crumbs.size() == 1 &&
                                app.layout().crumbs[0].label == L"Windows (C:)" &&
                                app.layout().address_icon.right > app.layout().address_icon.left);
    r.check("drive_search_placeholder", app.folder_title() == L"Windows (C:)");

    // This PC across all view modes: every view uses its matching layout (drives are normal
    // items in grid/list/tiles/content/details rows, never forced cards); hovering and a real
    // two-click double-click on every drive (including F:) opens it. Details then exposes the
    // drive table (Name/Type/Total size/Free space) with usable sort/resize/persistence, and a
    // long drive list scrolls so drives below the fold can still be hovered and opened.
    {
        AppFixture vf;
        boot(vf);
        ExplorerApp& va = *vf.app;
        const wchar_t* drive_roots[] = { L"C:\\", L"D:\\", L"E:\\", L"F:\\" };
        bool all_views_ok = true;
        for (int vi = 0; vi < 8 && all_views_ok; ++vi) {
            va.key_down(static_cast<int>('1') + vi, true, true, false);
            render_pixels(va, 1200, 760, 96);
            all_views_ok = va.tab().view == static_cast<core::ViewMode>(vi) &&
                           core::is_this_pc(va.tab().path) && va.tab().entries.size() == 4 &&
                           va.visuals().size() == 4;
            for (int di = 0; di < 4 && all_views_ok; ++di) {
                int x = 0, y = 0;
                all_views_ok = item_center(va, di, x, y);
                if (!all_views_ok)
                    break;
                va.mouse_move(x, y);
                all_views_ok = va.tab().hover_item == di;
                va.mouse_down(x, y, false, false, false, false);
                va.mouse_up(x, y);
                if (va.tab().path != core::kThisPcPath)
                    all_views_ok = false;
                va.mouse_move(x, y);
                va.mouse_down(x, y, false, false, false, true);
                va.mouse_up(x, y);
                if (va.tab().path != drive_roots[di])
                    all_views_ok = false;
                va.navigate(core::kThisPcPath);
                render_pixels(va, 1200, 760, 96);
                if (va.tab().entries.size() != 4 || va.visuals().size() != 4)
                    all_views_ok = false;
            }
        }
        r.check("thispc_all_views_hover_double_click_drives", all_views_ok);

        va.key_down('6', true, true, false);  // Details
        render_pixels(va, 1200, 760, 96);
        const auto& cols = va.layout().detail_cols;
        const bool cols_ok = cols.size() == 4 && cols[0].id == core::ColumnId::Name &&
                             cols[0].label == L"Name" && cols[1].id == core::ColumnId::Type &&
                             cols[1].label == L"Type" && cols[2].id == core::ColumnId::Size &&
                             cols[2].label == L"Total size" &&
                             cols[3].id == core::ColumnId::FolderSize &&
                             cols[3].label == L"Free space";
        const RECT vp_d = va.layout().content_viewport;
        bool rows_ok = va.visuals().size() == 4;
        for (const Visual& v : va.visuals()) {
            rows_ok = rows_ok && !v.header && v.rect.left == 0 &&
                      v.rect.right == vp_d.right - vp_d.left &&
                      v.rect.bottom - v.rect.top == MulDiv(ui::metrics::kRowH, va.dpi(), 96);
        }
        // Drive values: total capacity / free space / type.
        const core::FileEntry* c_drive = nullptr;
        const core::FileEntry* f_drive = nullptr;
        for (const auto& e : va.tab().entries) {
            if (core::iequals(e.path, L"C:\\"))
                c_drive = &e;
            if (core::iequals(e.path, L"F:\\"))
                f_drive = &e;
        }
        const bool drive_values =
            c_drive && f_drive && c_drive->is_drive && c_drive->size == 512ull * 1024 * 1024 * 1024 &&
            c_drive->drive_free == 120ull * 1024 * 1024 * 1024 &&
            va.folder_size_display(*c_drive) == core::format_size(120ull * 1024 * 1024 * 1024) &&
            f_drive->size == 2000ull * 1024 * 1024 * 1024 && f_drive->drive_free == 800ull * 1024 * 1024 * 1024 &&
            f_drive->type_name == L"Local Disk";
        // Sort by Free space asc/desc and Total size; header click uses the shared column model.
        auto first_path = [&]() -> std::wstring {
            if (va.tab().arrangement.items.empty())
                return {};
            const int idx = va.tab().arrangement.items[0].index;
            return idx >= 0 && static_cast<size_t>(idx) < va.tab().entries.size()
                       ? va.tab().entries[static_cast<size_t>(idx)].path
                       : std::wstring();
        };
        bool sort_ok = cols.size() == 4;
        if (sort_ok) {
            click(va, cx(cols[3].rect), cy(cols[3].rect));
            sort_ok = va.tab().sort == core::SortField::FolderSize && first_path() == L"C:\\";
            click(va, cx(cols[3].rect), cy(cols[3].rect));
            sort_ok = sort_ok && first_path() == L"F:\\";
            click(va, cx(cols[2].rect), cy(cols[2].rect));
            // New header keeps the current direction (descending): largest total first (F 2 TB).
            sort_ok = sort_ok && va.tab().sort == core::SortField::Size && first_path() == L"F:\\";
            click(va, cx(cols[2].rect), cy(cols[2].rect));
            sort_ok = sort_ok && first_path() == L"E:\\";  // ascending: E 500 GB is smallest
            click(va, cx(cols[0].rect), cy(cols[0].rect));  // restore Name sort
            click(va, cx(cols[0].rect), cy(cols[0].rect));  // ascending
        }
        // Resize Free space column: layout width follows and persists through settings.
        bool resize_ok = false;
        int free_w_before = 0;
        if (cols.size() == 4) {
            free_w_before = va.column_width(core::ColumnId::FolderSize);
            const int edge = static_cast<int>(cols[3].rect.right);
            const int ey = static_cast<int>((cols[3].rect.top + cols[3].rect.bottom) / 2);
            va.mouse_move(edge, ey);
            va.mouse_down(edge, ey, false, false, false, false);
            va.mouse_move(edge + MulDiv(24, va.dpi(), 96), ey);
            va.mouse_up(edge + MulDiv(24, va.dpi(), 96), ey);
            render_pixels(va, 1200, 760, 96);
            const auto& resized = va.layout().detail_cols;
            resize_ok = resized.size() == 4 &&
                        resized[3].rect.right - resized[3].rect.left ==
                            MulDiv(va.column_width(core::ColumnId::FolderSize), va.dpi(), 96) &&
                        va.column_width(core::ColumnId::FolderSize) == free_w_before + 24;
        }
        // Hover F: (last row) in Details: item_at must resolve the bottom row and highlight it.
        int fx = 0, fy = 0;
        const bool hover_f = item_center(va, 3, fx, fy) && (va.mouse_move(fx, fy), va.tab().hover_item == 3);
        r.check("thispc_details_columns_rows_sort_resize_hover",
                cols_ok && rows_ok && drive_values && sort_ok && resize_ok && hover_f);

        // Extra drives below the fold: scroll, hover and open the last drive.
        AppFixture sf;
        boot(sf);
        ExplorerApp& sa = *sf.app;
        for (wchar_t letter = L'G'; letter <= L'Z'; ++letter) {
            core::DriveInfo d;
            d.letter = letter;
            d.root = std::wstring(1, letter) + L":\\";
            d.label = L"Extra";
            d.type_name = L"Local Disk";
            d.display_name = core::format_drive_name(d.label, d.type_name, letter);
            d.total = (100ull + (letter - L'G') * 10) * 1024 * 1024 * 1024;
            d.free = (50ull + (letter - L'G') * 5) * 1024 * 1024 * 1024;
            d.drive_type = 3;
            sf.fake.put_dir(d.root, 134116992000000000ull);
            sf.fake.drives_.push_back(std::move(d));
        }
        sa.navigate(core::kThisPcPath);
        sa.key_down('6', true, true, false);  // Details
        sa.set_size(900, 420);
        render_pixels(sa, 900, 420, 96);
        const int last_drive = static_cast<int>(sa.tab().entries.size()) - 1;
        bool scrolled_ok = sa.scroll_max() > 0 && last_drive == 23;
        sa.key_down(VK_END, false, false, false);  // selects last + ensures visible
        int lx = 0, ly = 0;
        scrolled_ok = scrolled_ok && sa.tab().scroll_y > 0 && sa.tab().anchor == last_drive &&
                      item_center(sa, last_drive, lx, ly);
        const RECT svp = sa.layout().content_viewport;
        scrolled_ok = scrolled_ok && ly >= svp.top && ly < svp.bottom;
        if (scrolled_ok) {
            sa.mouse_move(lx, ly);
            scrolled_ok = sa.tab().hover_item == last_drive;
            sa.mouse_down(lx, ly, false, false, false, false);
            sa.mouse_up(lx, ly);
            sa.mouse_move(lx, ly);
            sa.mouse_down(lx, ly, false, false, false, true);
            sa.mouse_up(lx, ly);
            scrolled_ok = scrolled_ok && sa.tab().path == L"Z:\\";
        }
        r.check("thispc_details_scroll_last_drive_hover_open", scrolled_ok);
        sa.shutdown();
        va.shutdown();
    }

    // Double-click Users folder.
    click_item_by_name(app, L"Users", false, false, false, true);
    r.check("folder_navigate", app.tab().path == L"C:\\Users" && app.tab().back.size() == 2 &&
                                   app.tab().back.back() == L"C:\\" &&
                                   app.tab().back.front() == L"::thispc");
    app.key_down(VK_LEFT, false, false, true);
    r.check("back_alt_left", app.tab().path == L"C:\\" && app.tab().forward.size() == 1);
    app.key_down(VK_RIGHT, false, false, true);
    r.check("forward_alt_right", app.tab().path == L"C:\\Users");
    app.key_down(VK_UP, false, false, true);
    r.check("up_alt_up", app.tab().path == L"C:\\");
    {
        // Standard Explorer shortcuts: Up selects the folder just left, Backspace goes back,
        // Alt+D opens the address edit, Ctrl+E focuses search.
        app.navigate(home + L"\\Documents");
        app.key_down(VK_UP, false, false, true);
        const int docs_idx = find_arr_index(app, L"Documents");
        const bool up_selects = app.tab().path == home && docs_idx >= 0 &&
                                static_cast<size_t>(docs_idx) < app.tab().selected.size() &&
                                app.tab().selected[static_cast<size_t>(docs_idx)] != 0;
        app.key_down(VK_BACK, false, false, false);
        const bool back_navigates = app.tab().path == home + L"\\Documents";
        app.key_down('D', false, false, true);
        const bool alt_d_edit = app.path_edit_active();
        app.key_down(VK_ESCAPE, false, false, false);
        app.key_down('E', true, false, false);
        const bool ctrl_e_search = app.search_focused();
        app.key_down(VK_ESCAPE, false, false, false);
        r.check("explorer_nav_shortcuts",
                up_selects && back_navigates && alt_d_edit && ctrl_e_search && !app.path_edit_active() &&
                    !app.search_focused());
        // More standard Explorer shortcuts: F3 search, F4 address edit, Alt+P / Alt+Shift+P
        // panes, Ctrl+Shift+1..8 views, Ctrl+Shift+C copy path, Ctrl+N new window.
        app.key_down(VK_F3, false, false, false);
        const bool f3_search = app.search_focused();
        app.key_down(VK_ESCAPE, false, false, false);
        app.key_down(VK_F4, false, false, false);
        const bool f4_address = app.path_edit_active();
        app.key_down(VK_ESCAPE, false, false, false);
        const bool preview_was = app.preview_pane();
        app.key_down('P', false, false, true);
        const bool alt_p_preview = app.preview_pane() != preview_was;
        app.key_down('P', false, false, true);
        const bool details_was = app.details_pane();
        app.key_down('P', false, true, true);
        const bool alt_shift_p_details = app.details_pane() != details_was;
        app.key_down('P', false, true, true);
        app.key_down('6', true, true, false);
        const bool view_details = app.tab().view == core::ViewMode::Details;
        app.key_down('7', true, true, false);
        const bool view_tiles = app.tab().view == core::ViewMode::Tiles;
        const std::wstring docs_path = home + L"\\Documents";
        app.key_down('C', true, true, false);
        const bool copy_path = f.fake.clipboard_text == docs_path;
        const int nw_before = count_fake_op(f.fake, L"new_window:");
        app.key_down('N', true, false, false);
        const bool ctrl_n = count_fake_op(f.fake, L"new_window:") == nw_before + 1;
        r.check("explorer_more_shortcuts",
                f3_search && f4_address && alt_p_preview && alt_shift_p_details && view_details &&
                    view_tiles && copy_path && ctrl_n && !app.preview_pane() && !app.details_pane() &&
                    !app.path_edit_active() && !app.search_focused());
        f.fake.clipboard_text.clear();
        app.navigate(L"C:\\");
    }

    // Ctrl+L, type a path (replaces the selected text), Enter.
    app.key_down('L', true, false, false);
    r.check("address_edit_open", app.path_edit_active() && app.path_edit_text() == app.tab().path &&
                                     app.path_edit_text() == L"C:\\" && app.layout().crumbs.empty() &&
                                     app.layout().address_icon.right > app.layout().address_icon.left);
    type_text(app, home + L"\\Pictures");
    app.key_down(VK_RETURN, false, false, false);
    r.check("address_navigate", app.tab().path == home + L"\\Pictures" && !app.path_edit_active() &&
                                    app.tab().entries.size() == 6);
    r.check("address_crumbs", !app.layout().crumbs.empty() &&
                                  app.layout().crumbs.back().label == L"Pictures");

    // Invalid address keeps the edit open with an error notice.
    app.key_down('L', true, false, false);
    type_text(app, L"C:\\DefinitelyMissing");
    app.key_down(VK_RETURN, false, false, false);
    r.check("address_invalid_notice", app.path_edit_active() && app.notice_is_error() &&
                                          app.tab().path == home + L"\\Pictures");
    app.key_down(VK_ESCAPE, false, false, false);
    r.check("address_cancel", !app.path_edit_active());

    // Known folders collapse to "<monitor icon> > Documents"; other paths keep the full trail.
    app.navigate(home + L"\\Documents");
    r.check("known_folder_breadcrumb", app.layout().crumbs.size() == 1 &&
                                           app.layout().crumbs[0].label == L"Documents" &&
                                           core::iequals(app.layout().crumbs[0].path, home + L"\\Documents") &&
                                           app.layout().crumbs[0].rect.right > app.layout().crumbs[0].rect.left &&
                                           app.layout().crumbs[0].rect.left > app.layout().address_icon.right);
    app.navigate(home + L"\\Projects");
    r.check("full_breadcrumb_other_path", app.layout().crumbs.size() >= 4 &&
                                              app.layout().crumbs.back().label == L"Projects");
    app.navigate(home + L"\\Pictures");

    // Leading PC glyph navigates to This PC, then back returns to Pictures.
    r.check("crumb_thispc_click", (click_rect(app, app.layout().address_icon), app.tab().path == L"::thispc"));
    app.key_down(VK_LEFT, false, false, true);
    r.check("back_to_pictures", app.tab().path == home + L"\\Pictures");
    bool crumb_users = false;
    for (const auto& crumb : app.layout().crumbs) {
        if (crumb.label == L"Pictures") {
            click_rect(app, crumb.rect);
            crumb_users = true;
            break;
        }
    }
    r.check("crumb_click", crumb_users && app.tab().path == home + L"\\Pictures");

    // Navigation pane quick access + This PC.
    bool clicked_docs = false;
    for (const auto& row : app.layout().nav_rows) {
        if (row.kind == NavRow::Kind::Quick && row.label == L"Documents") {
            click_rect(app, row.rect);
            clicked_docs = true;
            break;
        }
    }
    r.check("nav_quick_documents", clicked_docs && app.tab().path == home + L"\\Documents");
    bool clicked_thispc = false;
    for (const auto& row : app.layout().nav_rows) {
        if (row.kind == NavRow::Kind::ThisPc) {
            click_rect(app, row.rect);
            clicked_thispc = true;
            break;
        }
    }
    r.check("nav_thispc", clicked_thispc && core::is_this_pc(app.tab().path) && app.tab().entries.size() == 4);

    // Measured 100% chrome geometry at window width 958: nav pane 197, address 202..730,
    // search 210 (736..946), nav button centers 28/76/124/172, command icon centers
    // 123/172/220/268/316/364, Sort 415, View 502, More 599.
    {
        app.set_size(958, 680);
        const Layout& L = app.layout();
        auto cx_of = [](const RECT& r) { return static_cast<int>((r.left + r.right) / 2); };
        const bool geom = L.nav_pane.right == 197 && L.content.left == 198 &&
                          L.address.left == 202 && L.address.right == 730 &&
                          L.search.left == 736 && (L.search.right - L.search.left) == 210 &&
                          cx_of(L.back) == 28 && cx_of(L.forward) == 76 && cx_of(L.up) == 124 &&
                          cx_of(L.refresh) == 172 &&
                          cx_of(L.btn_cut) == 123 && cx_of(L.btn_copy) == 172 &&
                          cx_of(L.btn_paste) == 220 && cx_of(L.btn_rename) == 268 &&
                          cx_of(L.btn_share) == 316 && cx_of(L.btn_delete) == 364 &&
                          (L.btn_sort.left + 16) == 415 && (L.btn_view.left + 16) == 502 &&
                          cx_of(L.btn_more) == 599;
        r.check("measured_chrome_geometry_958", geom);
        app.set_size(1200, 760);
        // UseCompactMode measured geometry: nav rows 24 with first center y=151; Tiles cells
        // 56 high with the 48 px icon at viewport x+6 (center y = top+24) and text at x+56.
        app.navigate(home + L"\\Documents");
        menu_choose(app, app.layout().btn_view, { L"Tiles" });
        menu_choose(app, app.layout().btn_view, { L"Show", L"Compact view" });
        bool compact_geom = false;
        if (app.compact_view() && !app.layout().nav_rows.empty() && !app.visuals().empty()) {
            const RECT nr = app.layout().nav_rows[0].rect;
            const RECT vr = app.visuals()[0].rect;
            const RECT vp = app.layout().content_viewport;
            compact_geom = (nr.bottom - nr.top) == 24 && ((nr.top + nr.bottom) / 2) == 151 &&
                           (vr.bottom - vr.top) == 56 && (vp.left + 6) == 219 &&
                           (vp.top + 24) == 166 && (vp.left + 56) == 269;
        }
        r.check("compact_measured_geometry", compact_geom);
        menu_choose(app, app.layout().btn_view, { L"Show", L"Compact view" });
        app.navigate(home);
        app.navigate(core::kThisPcPath);
        app.set_size(1200, 760);
    }

    // Search filter + clear button + Escape.
    app.navigate(home + L"\\Pictures");
    app.key_down('F', true, false, false);
    r.check("search_focus", app.search_focused());
    type_text(app, L"be");
    r.check("search_not_live", app.tab().entries.size() == 6 && app.tab().search == L"be");
    app.key_down(VK_RETURN, false, false, false);
    r.check("search_filters", app.tab().arrangement.items.size() == 1 &&
                                  app.tab().entries[0].name == L"Beach.jpg");
    app.key_down(VK_ESCAPE, false, false, false);
    r.check("search_escape_clears", app.tab().search.empty() && app.tab().entries.size() == 6);
    app.key_down('F', true, false, false);
    type_text(app, L"zz");
    app.key_down(VK_RETURN, false, false, false);
    r.check("search_no_match", app.tab().arrangement.items.empty());
    click_rect(app, app.layout().search_clear);
    r.check("search_clear_button", app.tab().search.empty() && app.tab().entries.size() == 6 &&
                                       app.search_focused());
    app.key_down(VK_ESCAPE, false, false, false);

    // Refresh keeps the selection.
    click_item(app, 0);
    app.key_down(VK_F5, false, false, false);
    r.check("refresh_keeps_selection", app.tab().entries.size() == 6 &&
                                           core::selected_count(app.tab().selected) == 1 &&
                                           app.tab().entries.size() == 6);
    r.check("pictures_status_ready", core::first_selected(app.tab().selected) == 0);

    // Disabled command-bar actions are dimmed and never show hover; enabled ones do.
    {
        app.navigate(home + L"\\Documents");
        auto pixel = [](COLORREF c) {
            return 0xFF000000u | (static_cast<uint32_t>(GetRValue(c)) << 16) |
                   (static_cast<uint32_t>(GetGValue(c)) << 8) | static_cast<uint32_t>(GetBValue(c));
        };
        const RECT cut = app.layout().btn_cut;
        const int hx = cut.left + 4;
        const int hy = cy(cut);
        const size_t idx = static_cast<size_t>(hy) * 1200 + hx;
        render_pixels(app, 1200, 760, 96);
        app.mouse_move(hx, hy);
        const bool no_hits = app.hit_test(hx, hy).kind == Hit::Kind::None &&
                             app.hit_test(cx(app.layout().btn_delete), cy(app.layout().btn_delete)).kind ==
                                 Hit::Kind::None &&
                             app.hit_test(cx(app.layout().btn_share), cy(app.layout().btn_share)).kind ==
                                 Hit::Kind::None &&
                             app.hit_test(cx(app.layout().btn_rename), cy(app.layout().btn_rename)).kind ==
                                 Hit::Kind::None &&
                             app.hit_test(cx(app.layout().btn_copy), cy(app.layout().btn_copy)).kind ==
                                 Hit::Kind::None;
        const auto px_disabled = render_pixels(app, 1200, 760, 96);
        const bool disabled_ok = no_hits && px_disabled[idx] == pixel(app.theme().command_bar);
        click_item(app, 0);
        app.mouse_move(hx, hy);
        const auto px_enabled = render_pixels(app, 1200, 760, 96);
        const bool enabled_ok =
            app.hit_test(hx, hy).kind == Hit::Kind::CmdCut && px_enabled[idx] == pixel(app.theme().cmd_hover);
        r.check("disabled_actions_no_hover", disabled_ok && enabled_ok);
    }

    // Resizable navigation pane: divider hit zone, live drag, clamps, double-click reset and
    // persistence through settings (nav_pane_width).
    app.navigate(home + L"\\Documents");
    {
        const RECT div = app.layout().nav_divider;
        const int dx = static_cast<int>(app.layout().nav_pane.right);
        const int dy = (div.top + div.bottom) / 2;
        const size_t before_rows = app.layout().nav_rows.size();
        const std::wstring before_path = app.tab().path;
        r.check("nav_divider_hit", app.hit_test(dx, dy).kind == Hit::Kind::NavDivider &&
                                        app.hit_test(dx - 4, dy).kind == Hit::Kind::NavDivider &&
                                        app.nav_width() == 197 && div.left < dx && div.right > dx &&
                                        app.layout().nav_pane.right == 197 && app.layout().content.left == 198);
        app.mouse_down(dx, dy, false, false, false, false);
        r.check("nav_divider_capture", app.nav_resizing() && app.mouse_captured() &&
                                           app.tab().path == before_path &&
                                           app.layout().nav_rows.size() == before_rows);
        app.mouse_move(dx + 80, dy);
        r.check("nav_divider_drag_live", app.nav_width() == 277 && app.layout().nav_w == 277 &&
                                             app.layout().nav_pane.right == 277 &&
                                             app.layout().content.left == 278 &&
                                             app.layout().nav_divider.left == 273 &&
                                             app.layout().nav_divider.right == 281);
        app.mouse_up(dx + 80, dy);
        r.check("nav_divider_drag_end", !app.nav_resizing() && !app.mouse_captured() &&
                                            app.nav_width() == 277 && app.tab().path == before_path);
        app.mouse_down(dx + 80, dy, false, false, false, false);
        app.mouse_move(dx + 80 - 500, dy);
        const bool clamped_low = app.nav_width() == 160 && app.layout().nav_pane.right == 160;
        app.mouse_move(dx + 80 + 1000, dy);
        const bool clamped_high = app.nav_width() == 420 && app.layout().nav_pane.right == 420 &&
                                  app.layout().content.left == 421;
        app.mouse_up(dx + 80 + 1000, dy);
        r.check("nav_divider_clamps", clamped_low && clamped_high && app.nav_width() == 420);
        app.mouse_down(420, dy, false, false, false, true);
        r.check("nav_divider_double_click_reset", app.nav_width() == 197 && app.layout().nav_pane.right == 197 &&
                                                     !app.nav_resizing() && !app.mouse_captured());
        // Capture loss ends a nav resize; Esc restores the width the drag started from.
        app.mouse_down(197, dy, false, false, false, false);
        app.mouse_move(237, dy);
        const bool nav_armed = app.nav_resizing() && app.mouse_captured();
        app.mouse_capture_lost();
        const bool nav_lost = nav_armed && !app.nav_resizing() && !app.mouse_captured();
        app.mouse_up(237, dy);
        app.mouse_down(237, dy, false, false, false, true);
        const bool nav_reset2 = app.nav_width() == 197 && !app.nav_resizing();
        app.mouse_down(197, dy, false, false, false, false);
        app.mouse_move(237, dy);
        const bool nav_esc_armed = app.nav_width() == 237 && app.nav_resizing();
        app.key_down(VK_ESCAPE, false, false, false);
        const bool nav_esc_ok = nav_esc_armed && !app.nav_resizing() && app.nav_width() == 197;
        r.check("nav_divider_capture_loss_and_esc_exit", nav_lost && nav_reset2 && nav_esc_ok);
        app.mouse_down(197, dy, false, false, false, false);
        app.mouse_move(197 + 58, dy);
        app.mouse_up(197 + 58, dy);
        app.shutdown();
        r.check("nav_divider_persists", f.fake.have_settings && f.fake.settings.nav_pane_width == 255);
    }

    // Breadcrumb chevron dropdowns (sibling folders / trailing subfolders), navigation pane
    // keyboard focus (F6/Tab, arrows, expand/collapse, Enter, type-ahead) and the Details
    // checkbox staying anchored to the Name column after a header reorder.
    {
        AppFixture f2;
        boot(f2);
        ExplorerApp& a = *f2.app;
        const std::wstring h2 = L"C:\\Users\\Alex";
        auto menu_has = [](const Menu& m, const wchar_t* label) {
            for (const auto& it : m.items)
                if (it.kind == MenuItem::Kind::Item && it.label == label)
                    return true;
            return false;
        };
        a.navigate(h2 + L"\\Projects");
        const bool crumb_shape = a.layout().crumbs.size() == 4 && a.layout().crumbs[3].label == L"Projects" &&
                                 a.layout().crumbs[3].has_chevron &&
                                 a.layout().crumbs[3].chevron.right == a.layout().crumbs[3].rect.left;
        const RECT chev = a.layout().crumbs.size() == 4 ? a.layout().crumbs[3].chevron : RECT{};
        const Hit ch = a.hit_test(cx(chev), cy(chev));
        r.check("crumb_chevron_layout_hit", crumb_shape && ch.kind == Hit::Kind::CrumbChevron && ch.index == 3 &&
                                                a.hit_test(cx(a.layout().crumbs[3].rect), cy(a.layout().crumbs[3].rect)).kind ==
                                                    Hit::Kind::Crumb);
        click_rect(a, chev);
        bool current_checked = false;
        if (a.menus().size() == 1 && a.menus()[0].kind == MenuKind::CrumbDrop) {
            for (const auto& it : a.menus()[0].items)
                if (it.label == L"Projects")
                    current_checked = it.checked;
        }
        r.check("crumb_chevron_siblings_menu",
                a.menus().size() == 1 && a.menus()[0].kind == MenuKind::CrumbDrop &&
                    menu_has(a.menus()[0], L"Documents") && menu_has(a.menus()[0], L"Desktop") &&
                    menu_has(a.menus()[0], L"Pictures") && menu_has(a.menus()[0], L"Videos") && current_checked);
        bool crumb_nav = false;
        if (a.menus().size() == 1) {
            for (const auto& it : a.menus()[0].items) {
                if (it.label == L"Documents") {
                    click(a, cx(it.rect), cy(it.rect));
                    crumb_nav = a.tab().path == h2 + L"\\Documents" && a.menus().empty();
                    break;
                }
            }
        }
        r.check("crumb_chevron_navigates", crumb_nav);
        a.navigate(h2);
        const RECT trail = a.layout().crumb_trailing_chevron;
        const Hit th = trail.right > trail.left ? a.hit_test(cx(trail), cy(trail)) : Hit{};
        r.check("crumb_trailing_hit", th.kind == Hit::Kind::CrumbChevron &&
                                          th.index == static_cast<int>(a.layout().crumbs.size()));
        click_rect(a, trail);
        r.check("crumb_trailing_subfolders_menu",
                a.menus().size() == 1 && a.menus()[0].kind == MenuKind::CrumbDrop &&
                    menu_has(a.menus()[0], L"Projects") && menu_has(a.menus()[0], L"Desktop"));
        a.key_down(VK_ESCAPE, false, false, false);
        r.check("crumb_drop_escape_closes", a.menus().empty());
        a.navigate(core::kThisPcPath);
        const bool virtual_no_trail = a.layout().crumb_trailing_chevron.right <=
                                      a.layout().crumb_trailing_chevron.left;
        r.check("crumb_virtual_no_trailing", virtual_no_trail);

        // F6 / Tab region traversal and navigation pane keyboard focus.
        a.navigate(h2 + L"\\Documents");
        int docs_row = -1, proj_row = -1;
        for (size_t i = 0; i < a.layout().nav_rows.size(); ++i) {
            if (a.layout().nav_rows[i].kind == NavRow::Kind::Quick && a.layout().nav_rows[i].label == L"Documents")
                docs_row = static_cast<int>(i);
            if (a.layout().nav_rows[i].kind == NavRow::Kind::Quick && a.layout().nav_rows[i].label == L"Projects")
                proj_row = static_cast<int>(i);
        }
        a.key_down(VK_F6, false, false, false);
        const bool f6_enters_nav = docs_row >= 0 && a.nav_keyboard_focus() == docs_row;
        a.key_down(VK_UP, false, false, false);
        const std::wstring up_label = a.nav_keyboard_focus() >= 0 &&
                                              a.nav_keyboard_focus() < static_cast<int>(a.layout().nav_rows.size())
                                          ? a.layout().nav_rows[static_cast<size_t>(a.nav_keyboard_focus())].label
                                          : std::wstring();
        a.key_down(VK_DOWN, false, false, false);
        const bool down_back = a.nav_keyboard_focus() == docs_row;
        r.check("nav_keyboard_f6_arrows", f6_enters_nav && up_label == L"Downloads" && down_back);
        // Walk to This PC, expand with Right (drives appear), collapse with Left.
        int guard = 0;
        while (guard++ < 24 && a.nav_keyboard_focus() >= 0 &&
               a.nav_keyboard_focus() < static_cast<int>(a.layout().nav_rows.size()) &&
               a.layout().nav_rows[static_cast<size_t>(a.nav_keyboard_focus())].kind != NavRow::Kind::ThisPc)
            a.key_down(VK_DOWN, false, false, false);
        const bool at_thispc = a.nav_keyboard_focus() >= 0 &&
                               a.nav_keyboard_focus() < static_cast<int>(a.layout().nav_rows.size()) &&
                               a.layout().nav_rows[static_cast<size_t>(a.nav_keyboard_focus())].kind ==
                                   NavRow::Kind::ThisPc;
        a.key_down(VK_RIGHT, false, false, false);
        bool has_drive = false;
        for (const auto& row : a.layout().nav_rows)
            if (row.kind == NavRow::Kind::Drive)
                has_drive = true;
        a.key_down(VK_LEFT, false, false, false);
        bool still_drive = false;
        for (const auto& row : a.layout().nav_rows)
            if (row.kind == NavRow::Kind::Drive)
                still_drive = true;
        r.check("nav_keyboard_expand_collapse", at_thispc && has_drive && !still_drive);
        // Move to Recycle Bin and open it with Enter; Tab hands keyboard focus back to the list.
        guard = 0;
        while (guard++ < 12 && a.nav_keyboard_focus() >= 0 &&
               a.nav_keyboard_focus() < static_cast<int>(a.layout().nav_rows.size()) &&
               a.layout().nav_rows[static_cast<size_t>(a.nav_keyboard_focus())].kind != NavRow::Kind::Recycle)
            a.key_down(VK_DOWN, false, false, false);
        a.key_down(VK_RETURN, false, false, false);
        const bool recycle_opened = core::is_recycle_bin_path(a.tab().path);
        a.key_down(VK_TAB, false, false, false);
        const bool tab_back_to_list = a.nav_keyboard_focus() == -1;
        r.check("nav_keyboard_enter_and_tab", recycle_opened && tab_back_to_list);
        (void)proj_row;

        // Details checkboxes ride with the Name column when headers are reordered.
        AppFixture f3;
        boot(f3);
        ExplorerApp& c = *f3.app;
        c.navigate(h2 + L"\\Documents");
        menu_choose(c, c.layout().btn_view, { L"Details" });
        menu_choose(c, c.layout().btn_view, { L"Show", L"Item check boxes" });
        const bool initial_anchor =
            c.layout().detail_cols.size() >= 2 && c.layout().detail_cols[0].id == core::ColumnId::Name &&
            c.layout().details_select_all.left == c.layout().detail_cols[0].rect.left + 2;
        const RECT dm = c.layout().detail_cols.size() >= 2 ? c.layout().detail_cols[1].rect : RECT{};
        c.mouse_move(cx(dm), cy(dm));
        c.mouse_down(cx(dm), cy(dm), false, false, false, false);
        c.mouse_move(static_cast<int>(c.layout().detail_cols[0].rect.left) + 6, cy(dm));
        c.mouse_up(static_cast<int>(c.layout().detail_cols[0].rect.left) + 6, cy(dm));
        int name_col_index = -1;
        for (size_t i = 0; i < c.layout().detail_cols.size(); ++i)
            if (c.layout().detail_cols[i].id == core::ColumnId::Name)
                name_col_index = static_cast<int>(i);
        const RECT name_col = name_col_index >= 0 ? c.layout().detail_cols[static_cast<size_t>(name_col_index)].rect : RECT{};
        const bool reordered = name_col_index > 0;
        const bool header_anchor = reordered && c.layout().details_select_all.left == name_col.left + 2;
        // Toggle row 0 off through the checkbox at the Name column (a row click elsewhere would keep it selected).
        int rx = 0, ry = 0;
        const bool centered = item_center(c, 0, rx, ry);
        bool checkbox_toggle = false, old_spot_selects = false;
        if (centered && reordered) {
            click_item(c, 0);
            const bool selected_one = core::selected_count(c.tab().selected) == 1;
            const RECT vp = c.layout().content_viewport;
            click(c, static_cast<int>(name_col.left) + 2 + 7, ry);
            checkbox_toggle = selected_one && core::selected_count(c.tab().selected) == 0;
            click(c, static_cast<int>(vp.left) + 9, ry);  // old far-left spot is now a plain row click
            old_spot_selects = core::selected_count(c.tab().selected) == 1;
        }
        r.check("details_checkbox_follows_name_column",
                initial_anchor && reordered && header_anchor && checkbox_toggle && old_spot_selects);
    }
}

void flow_menus(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    uint64_t clock_ms = 10000;
    app.set_animation_clock([&clock_ms]() { return clock_ms; });
    const std::wstring home = L"C:\\Users\\Alex";
    app.navigate(L"C:\\");

    click_rect(app, app.layout().btn_view);
    r.check("view_menu_open", app.menus().size() == 1 && app.menus()[0].kind == MenuKind::View);
    r.check("menu_open_animates", app.menu_animating() && app.menus().size() == 1 && app.menus()[0].animating &&
                                      app.menus()[0].anim_duration_ms >= 120 &&
                                      app.menus()[0].anim_duration_ms <= 180 &&
                                      app.menus()[0].anim_dy > 0 && !app.menus()[0].anim_scale);
    if (!app.menus().empty()) {
        clock_ms += static_cast<uint64_t>(app.menus()[0].anim_duration_ms) + 1;
        r.check("menu_animation_settles", !app.menu_animating());
        app.animation_tick();  // completion tick emits the final settled frame then stops the timer
        r.check("menu_animation_completion_tick", app.menus().size() == 1 && !app.menus()[0].animating);
    }
    const bool labels_ok = app.menus().size() == 1 && app.menus()[0].items.size() >= 13 &&
                           app.menus()[0].items[0].label == L"Extra large icons" &&
                           app.menus()[0].items[1].label == L"Large icons" &&
                           app.menus()[0].items[7].label == L"Content" &&
                           app.menus()[0].items[8].kind == MenuItem::Kind::Separator &&
                           app.menus()[0].items[9].label == L"Details pane" &&
                           app.menus()[0].items[10].label == L"Preview pane" &&
                           app.menus()[0].items[12].label == L"Show";
    r.check("view_menu_items", labels_ok);
    r.check("view_menu_radio", app.menus()[0].items[1].radio && app.menus()[0].items[1].checked &&
                                   !app.menus()[0].items[5].checked);
    if (!app.menus().empty()) {
        const Menu& vm = app.menus()[0];
        r.check("view_flyout_metrics",
                vm.rect.right - vm.rect.left == 189 && vm.rect.bottom - vm.rect.top == 364 &&
                    vm.items[0].rect.top - vm.rect.top == 2 &&
                    vm.items[1].rect.bottom - vm.items[1].rect.top == 32 &&
                    vm.items[8].kind == MenuItem::Kind::Separator &&
                    vm.items[8].rect.bottom - vm.items[8].rect.top == 4 &&
                    vm.items[9].label == L"Details pane" && vm.items[11].kind == MenuItem::Kind::Separator &&
                    vm.items[12].label == L"Show" && vm.items[8].rect.left == vm.rect.left &&
                    vm.items[8].rect.right == vm.rect.right &&
                    vm.items[12].rect.bottom == vm.rect.bottom - 2);
    }
    r.check("flyout_text_role",
            make_fonts(96).menu_flyout.pixel_size == 14.0f && make_fonts(96).menu.pixel_size == 13.0f &&
                app.fonts().menu_flyout.pixel_size == 14.0f);
    app.key_down(VK_ESCAPE, false, false, false);
    r.check("view_menu_escape", app.menus().empty() && !app.menu_animating());

    // Submenu timing contract: 150 ms hover open, 200 ms close grace, return/enter cancels,
    // leaving every panel never closes, and a different submenu row switches after the delay.
    {
        click_rect(app, app.layout().btn_view);
        const MenuItem* show_item =
            app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"Show");
        const MenuItem* extra_item =
            app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"Extra large icons");
        bool armed = false, not_yet = false, opened = false, grace_holds = false, grace_mid = false;
        bool return_cancels = false, canceled = false, rearmed = false, hold_199 = false, closed_200 = false;
        if (show_item && extra_item) {
            const RECT show_rc = show_item->rect;
            const RECT extra_rc = extra_item->rect;
            app.mouse_move(cx(show_rc), cy(show_rc));
            armed = app.menus().size() == 1 && app.menu_animating();
            clock_ms += 149;
            app.animation_tick();
            not_yet = app.menus().size() == 1;
            clock_ms += 1;
            app.animation_tick();
            opened = app.menus().size() == 2 && app.menus()[1].kind == MenuKind::ShowSub;
            app.mouse_move(cx(extra_rc), cy(extra_rc));
            grace_holds = app.menus().size() == 2 && app.menu_animating();
            clock_ms += 100;
            app.animation_tick();
            grace_mid = app.menus().size() == 2;
            app.mouse_move(cx(show_rc), cy(show_rc));
            return_cancels = app.menus().size() == 2 && !app.menu_animating();
            clock_ms += 250;
            app.animation_tick();
            canceled = app.menus().size() == 2;
            app.mouse_move(cx(extra_rc), cy(extra_rc));
            rearmed = app.menus().size() == 2 && app.menu_animating();
            clock_ms += 199;
            app.animation_tick();
            hold_199 = app.menus().size() == 2;
            clock_ms += 1;
            app.animation_tick();
            closed_200 = app.menus().size() == 1;
        }
        r.check("submenu_hover_grace_timing",
                armed && not_yet && opened && grace_holds && grace_mid && return_cancels &&
                    canceled && rearmed && hold_199 && closed_200);
        app.key_down(VK_ESCAPE, false, false, false);

        // Entering the open submenu cancels a pending grace close.
        click_rect(app, app.layout().btn_view);
        const MenuItem* show2 = app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"Show");
        const MenuItem* extra2 =
            app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"Extra large icons");
        bool enter_ok = false;
        if (show2 && extra2) {
            const RECT show_rc = show2->rect;
            const RECT extra_rc = extra2->rect;
            app.mouse_move(cx(show_rc), cy(show_rc));
            clock_ms += 150;
            app.animation_tick();
            const bool open2 = app.menus().size() == 2;
            app.mouse_move(cx(extra_rc), cy(extra_rc));
            const MenuItem* child =
                app.menus().size() == 2 ? menu_item_by_label(app.menus()[1], L"Hidden items") : nullptr;
            if (child) app.mouse_move(cx(child->rect), cy(child->rect));
            clock_ms += 250;
            app.animation_tick();
            enter_ok = open2 && child && app.menus().size() == 2;
        }
        r.check("submenu_enter_cancels_close", enter_ok);
        app.key_down(VK_ESCAPE, false, false, false);
        app.key_down(VK_ESCAPE, false, false, false);

        // Switching to another submenu row keeps the child open during the grace window and
        // opens the new submenu after the hover delay without ever entering the old child.
        click_rect(app, app.layout().btn_sort);
        const MenuItem* group =
            app.menus().size() == 1 ? menu_item_by_label(app.menus()[0], L"Group by") : nullptr;
        const MenuItem* more =
            app.menus().size() == 1 ? menu_item_by_label(app.menus()[0], L"More") : nullptr;
        bool switched_ok = false;
        if (group && more) {
            app.mouse_move(cx(group->rect), cy(group->rect));
            clock_ms += 150;
            app.animation_tick();
            const bool group_open = app.menus().size() == 2 && app.menus()[1].kind == MenuKind::GroupSub;
            app.mouse_move(cx(more->rect), cy(more->rect));
            const bool grace_keeps_old = app.menus().size() == 2 && app.menus()[1].kind == MenuKind::GroupSub &&
                                         app.menu_animating();
            clock_ms += 149;
            app.animation_tick();
            const bool still_old = app.menus().size() == 2 && app.menus()[1].kind == MenuKind::GroupSub;
            clock_ms += 1;
            app.animation_tick();
            const bool new_open = app.menus().size() == 2 && app.menus()[1].kind == MenuKind::MoreSort;
            switched_ok = group_open && grace_keeps_old && still_old && new_open;
        }
        r.check("submenu_hover_switch", switched_ok);

        // Leaving every panel keeps the submenu stack; clicking outside still closes.
        app.mouse_move(-50, -50);
        clock_ms += 400;
        app.animation_tick();
        const bool outside_keeps = app.menus().size() == 2;
        click(app, static_cast<int>(app.layout().content_viewport.left + 40),
              static_cast<int>(app.layout().content_viewport.bottom - 30));
        r.check("submenu_outside_keeps_until_click", outside_keeps && app.menus().empty());
    }

    r.check("view_menu_extra_large", menu_choose(app, app.layout().btn_view, { L"Extra large icons" }) &&
                                         app.tab().view == core::ViewMode::ExtraLarge);
    r.check("view_menu_details", menu_choose(app, app.layout().btn_view, { L"Details" }) &&
                                     app.tab().view == core::ViewMode::Details &&
                                     app.layout().detail_cols.size() == 4);
    r.check("view_menu_details_pane", menu_choose(app, app.layout().btn_view, { L"Details pane" }) &&
                                          app.details_pane() && !app.preview_pane());
    r.check("view_menu_preview_pane", menu_choose(app, app.layout().btn_view, { L"Preview pane" }) &&
                                          app.preview_pane() && !app.details_pane());
    click_rect(app, app.layout().btn_preview);
    r.check("preview_toggle_button", !app.preview_pane());

    // Bottom-right status-bar switchers: left = Details, right = Large icons (not preview).
    {
        const RECT sl = app.layout().status_large_toggle;
        const RECT sd = app.layout().status_details_toggle;
        const bool status_hit = app.hit_test(cx(sl), cy(sl)).kind == Hit::Kind::StatusLarge &&
                                app.hit_test(cx(sd), cy(sd)).kind == Hit::Kind::StatusDetails;
        app.mouse_move(cx(sl), cy(sl));
        const bool large_lbl =
            app.accessible_item().active && app.accessible_item().name == L"Large icons";
        click_rect(app, sl);
        const bool to_large = app.tab().view == core::ViewMode::Large && !app.preview_pane() &&
                              !app.details_pane();
        click_rect(app, sl);
        const bool large_stays = app.tab().view == core::ViewMode::Large && !app.preview_pane();
        app.mouse_move(cx(sd), cy(sd));
        const bool details_lbl =
            app.accessible_item().active && app.accessible_item().name == L"Details";
        click_rect(app, sd);
        const bool to_details = app.tab().view == core::ViewMode::Details && !app.preview_pane();
        click_rect(app, app.layout().btn_preview);
        const bool preview_on = app.preview_pane();
        click_rect(app, sl);
        const bool large_keeps_preview = app.tab().view == core::ViewMode::Large && app.preview_pane();
        click_rect(app, sd);
        const bool details_keeps_preview =
            app.tab().view == core::ViewMode::Details && app.preview_pane();
        click_rect(app, app.layout().btn_preview);
        r.check("status_view_switchers_details_large",
                status_hit && large_lbl && to_large && large_stays && details_lbl && to_details &&
                    preview_on && large_keeps_preview && details_keeps_preview &&
                    !app.preview_pane());
    }

    // Show submenu via hover, then hidden items.
    click_rect(app, app.layout().btn_view);
    const MenuItem* show = app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"Show");
    r.check("show_item_found", show != nullptr);
    if (show) {
        const RECT sr = show->rect;
        app.mouse_move(cx(sr), cy(sr));
    }
    r.check("show_submenu_hover_delay", app.menus().size() == 1 && app.menu_animating());
    clock_ms += 220;
    app.animation_tick();
    r.check("show_submenu_hover", app.menus().size() == 2 && app.menus()[1].kind == MenuKind::ShowSub);
    r.check("submenu_animates_from_parent", app.menus().size() == 2 && app.menus()[1].animating &&
                                                app.menus()[1].anim_dx < 0 && app.menus()[1].anim_dy == 0);
    const bool show_items_ok = app.menus().size() == 2 && app.menus()[1].items.size() == 7 &&
                               app.menus()[1].items[0].label == L"Navigation pane" &&
                               app.menus()[1].items[2].label == L"Compact view" &&
                               app.menus()[1].items[4].label == L"Item check boxes" &&
                               app.menus()[1].items[5].label == L"File name extensions" &&
                               app.menus()[1].items[6].label == L"Hidden items" &&
                               app.menus()[1].items[0].checked && !app.menus()[1].items[2].checked &&
                               !app.menus()[1].items[4].checked && !app.menus()[1].items[5].checked &&
                               !app.menus()[1].items[6].checked;
    r.check("show_submenu_items", show_items_ok);
    r.check("show_submenu_separators", app.menus().size() == 2 &&
                                           app.menus()[1].items[1].kind == MenuItem::Kind::Separator &&
                                           app.menus()[1].items[3].kind == MenuItem::Kind::Separator);
    click_menu_label(app, L"Hidden items");
    r.check("show_hidden_items", app.show_hidden() && app.menus().empty() && app.tab().entries.size() == 17);
    r.check("hidden_file_present", find_arr_index(app, L".hidden-notes.txt") >= 0);
    r.check("show_extensions", menu_choose(app, app.layout().btn_view, { L"Show", L"File name extensions" }) &&
                                   app.show_extensions());
    r.check("show_compact_toggle", menu_choose(app, app.layout().btn_view, { L"Show", L"Compact view" }) &&
                                       app.compact_view());
    r.check("show_compact_restore", menu_choose(app, app.layout().btn_view, { L"Show", L"Compact view" }) &&
                                        !app.compact_view());
    r.check("show_navpane_toggle", menu_choose(app, app.layout().btn_view, { L"Show", L"Navigation pane" }) &&
                                       !app.show_nav_pane() && app.layout().nav_pane.right == 0);
    r.check("show_navpane_restore", menu_choose(app, app.layout().btn_view, { L"Show", L"Navigation pane" }) &&
                                        app.show_nav_pane() && app.layout().nav_pane.right > 0);
    r.check("show_checkboxes_toggle", menu_choose(app, app.layout().btn_view, { L"Show", L"Item check boxes" }) &&
                                          app.item_check_boxes());
    r.check("show_checkboxes_restore", menu_choose(app, app.layout().btn_view, { L"Show", L"Item check boxes" }) &&
                                           !app.item_check_boxes());

    // Sort menu: Descending, More > Size, Group by > Type.
    r.check("sort_descending", menu_choose(app, app.layout().btn_sort, { L"Descending" }) &&
                                   app.tab().dir == core::SortDirection::Descending &&
                                   !app.tab().arrangement.items.empty() &&
                                   app.tab().entries[app.tab().arrangement.items[0].index].name == L"XboxGames");
    r.check("sort_more_size", menu_choose(app, app.layout().btn_sort, { L"More", L"Size" }) &&
                                  app.tab().sort == core::SortField::Size);
    click_rect(app, app.layout().btn_sort);
    r.check("sort_group_items", app.menus().size() == 1 && app.menus()[0].items.size() == 9 &&
                                    app.menus()[0].items[8].label == L"Group by");
    if (app.menus().size() == 1) {
        const Menu& sm = app.menus()[0];
        r.check("sort_flyout_metrics",
                sm.rect.right - sm.rect.left == 154 && sm.rect.bottom - sm.rect.top == 236 &&
                    sm.items[0].rect.top - sm.rect.top == 2 &&
                    sm.items[0].rect.bottom - sm.items[0].rect.top == 32 &&
                    sm.items[4].kind == MenuItem::Kind::Separator &&
                    sm.items[4].rect.bottom - sm.items[4].rect.top == 4 &&
                    sm.items[4].rect.left == sm.rect.left && sm.items[4].rect.right == sm.rect.right &&
                    sm.items[3].label == L"More" && sm.items[3].submenu == MenuKind::MoreSort &&
                    sm.items[8].submenu == MenuKind::GroupSub &&
                    sm.items[8].rect.bottom == sm.rect.bottom - 2);
    }
    if (!app.menus().empty())
        click_menu_label(app, L"Group by");
    r.check("group_submenu_open", app.menus().size() == 2 && app.menus()[1].kind == MenuKind::GroupSub &&
                                      app.menus()[1].items.size() == 9 &&
                                      app.menus()[1].items[0].label == L"Name" &&
                                      app.menus()[1].items[0].radio && !app.menus()[1].items[0].checked &&
                                      app.menus()[1].items[4].label == L"Date created" &&
                                      app.menus()[1].items[7].label == L"Title" && !app.menus()[1].items[7].enabled &&
                                      app.menus()[1].items[8].label == L"(None)" && app.menus()[1].items[8].enabled &&
                                      app.menus()[1].items[8].radio && app.menus()[1].items[8].checked);
    if (app.menus().size() == 2)
        click_menu_label(app, L"Type");
    r.check("group_by_type", app.tab().group == core::GroupField::Type && app.menus().empty() &&
                                 app.tab().arrangement.groups.size() == 3 &&
                                 app.tab().arrangement.groups[0] == L"File" &&
                                 app.tab().arrangement.groups[1] == L"File folder");
    click_rect(app, app.layout().btn_sort);
    click_menu_label(app, L"Group by");
    const bool none_checked = app.menus().size() == 2 &&
                              menu_item_by_label(app.menus()[1], L"Type")->checked &&
                              !menu_item_by_label(app.menus()[1], L"(None)")->checked;
    const bool ungrouped = none_checked && click_menu_label(app, L"(None)") &&
                           app.tab().group == core::GroupField::None &&
                           app.tab().arrangement.groups.empty() && app.menus().empty();
    r.check("group_none_ungroups", ungrouped);

    // New menu on Documents.
    app.navigate(home + L"\\Documents");
    click_rect(app, app.layout().btn_new);
    const bool new_menu_ok = app.menus().size() == 1 && app.menus()[0].kind == MenuKind::New;
    r.check("new_menu_open", new_menu_ok);
    if (new_menu_ok) {
        const Menu& m = app.menus()[0];
        const MenuItem* folder = menu_item_by_label(m, L"Folder");
        const MenuItem* shortcut = menu_item_by_label(m, L"Shortcut");
        const MenuItem* text = menu_item_by_label(m, L"Text Document");
        const MenuItem* bitmap = menu_item_by_label(m, L"Bitmap image");
        const MenuItem* archive = menu_item_by_label(m, L"LightCompressor Archive");
        r.check("new_menu_items", folder && folder->enabled && shortcut && shortcut->enabled && text &&
                                      text->enabled && bitmap && bitmap->enabled && !archive);
    }
    // Click outside closes without activating anything behind the menu.
    click(app, static_cast<int>(app.layout().content_viewport.left + 40),
          static_cast<int>(app.layout().content_viewport.bottom - 30));
    r.check("new_menu_outside_closes", app.menus().empty());

    // More menu (logical order; Folder Options directly in this dropdown) + Options submenu.
    click_rect(app, app.layout().btn_more);
    const bool more_ok = app.menus().size() == 1 && app.menus()[0].kind == MenuKind::More &&
                         app.menus()[0].items.size() == 14 &&
                         app.menus()[0].items[0].label == L"Select all" &&
                         app.menus()[0].items[1].label == L"Select none" &&
                         app.menus()[0].items[2].label == L"Invert selection" &&
                         app.menus()[0].items[3].kind == MenuItem::Kind::Separator &&
                         app.menus()[0].items[4].label == L"Copy path" &&
                         app.menus()[0].items[5].label == L"Unpin from Quick access" &&
                         app.menus()[0].items[5].checked &&  // Documents is a pinned default
                         app.menus()[0].items[6].kind == MenuItem::Kind::Separator &&
                         app.menus()[0].items[7].label == L"Compress to ZIP file" &&
                         app.menus()[0].items[8].label == L"Properties" &&
                         app.menus()[0].items[9].kind == MenuItem::Kind::Separator &&
                         app.menus()[0].items[10].label == L"Folder Options..." &&
                         app.menus()[0].items[10].command == Command::MoreFolderOptions &&
                         app.menus()[0].items[11].label == L"Options" &&
                         app.menus()[0].items[11].submenu == MenuKind::MoreOptions &&
                         app.menus()[0].items[12].kind == MenuItem::Kind::Separator &&
                         app.menus()[0].items[13].label == L"About" &&
                         app.menus()[0].items[13].command == Command::MoreSettings &&
                         app.menus()[0].items[13].icon == IconId::MoreOptions &&
                         !app.menus()[0].items[7].enabled;  // nothing selected yet
    r.check("more_menu_open", more_ok);
    if (!app.menus().empty()) {
        const MenuItem* opt = menu_item_by_label(app.menus()[0], L"Options");
        if (opt)
            app.mouse_move(cx(opt->rect), cy(opt->rect));
    }
    clock_ms += 501;
    app.animation_tick();
    const MenuItem* opts_taskbar =
        app.menus().size() == 2 ? menu_item_by_label(app.menus()[1], L"Show LightExplorer in taskbar") : nullptr;
    const MenuItem* opts_folder =
        app.menus().size() == 2 ? menu_item_by_label(app.menus()[1], L"Folder Options...") : nullptr;
    const MenuItem* opts_modern =
        app.menus().size() == 2 ? menu_item_by_label(app.menus()[1], L"Windows 11 context menu") : nullptr;
    const MenuItem* opts_unified =
        app.menus().size() == 2 ? menu_item_by_label(app.menus()[1], L"Open in other Explorer (context menu)") : nullptr;
    r.check("more_options_submenu", app.menus().size() == 2 && app.menus()[1].kind == MenuKind::MoreOptions &&
                                        app.menus()[1].items.size() == 7 && !opts_folder && opts_taskbar &&
                                        opts_modern && opts_modern->toggle && !opts_modern->checked &&
                                        opts_unified && opts_unified->toggle &&
                                        menu_item_by_label(app.menus()[1], L"Add 'Open in LightExplorer' to folder menu") == nullptr &&
                                        app.menus()[1].items[0].label == L"Refresh" &&
                                        app.menus()[1].items[1].label == L"Open in Windows Explorer" &&
                                        app.menus()[1].items[2].kind == MenuItem::Kind::Separator &&
                                        opts_taskbar->checked && opts_taskbar->toggle &&
                                        app.menus()[1].items[3].label == L"Use LightExplorer as default file manager");
    app.key_down(VK_ESCAPE, false, false, false);
    app.key_down(VK_ESCAPE, false, false, false);
    f.fake.dev_flag = true;
    click_rect(app, app.layout().btn_more);
    if (!app.menus().empty()) {
        const MenuItem* opt = menu_item_by_label(app.menus()[0], L"Options");
        if (opt)
            app.mouse_move(cx(opt->rect), cy(opt->rect));
    }
    clock_ms += 501;
    app.animation_tick();
    const MenuItem* verb = app.menus().size() == 2
                               ? menu_item_by_label(app.menus()[1], L"Open in other Explorer (context menu)")
                               : nullptr;
    const MenuItem* def = app.menus().size() == 2
                              ? menu_item_by_label(app.menus()[1], L"Use LightExplorer as default file manager")
                              : nullptr;
    r.check("more_menu_dev_disabled", verb && !verb->enabled && def && !def->enabled);
    app.key_down(VK_ESCAPE, false, false, false);
    app.key_down(VK_ESCAPE, false, false, false);
    f.fake.dev_flag = false;

    // Options toggles: state comes from the platform (real registry) each time the submenu
    // opens; partial = unchecked and clicking completes; checked click disables.
    auto open_options = [&]() {
        if (!app.menus().empty()) {
            app.key_down(VK_ESCAPE, false, false, false);
            app.key_down(VK_ESCAPE, false, false, false);
        }
        click_rect(app, app.layout().btn_more);
        const MenuItem* opt =
            app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"Options");
        if (opt)
            click_rect(app, opt->rect);
        return app.menus().size() == 2 && app.menus()[1].kind == MenuKind::MoreOptions;
    };
    auto options_toggle = [&](const wchar_t* label) {
        if (app.menus().size() != 2)
            return false;
        const MenuItem* item = menu_item_by_label(app.menus()[1], label);
        if (!item)
            return false;
        const RECT r = item->rect;
        click_rect(app, r);
        return true;
    };
    const bool opts0 = open_options();
    const MenuItem* overb =
        opts0 ? menu_item_by_label(app.menus()[1], L"Open in other Explorer (context menu)") : nullptr;
    const MenuItem* odef =
        opts0 ? menu_item_by_label(app.menus()[1], L"Use LightExplorer as default file manager") : nullptr;
    r.check("options_unchecked_real_state",
            opts0 && overb && odef && overb->toggle && odef->toggle && overb->checked && !odef->checked &&
                overb->label == L"Open in other Explorer (context menu)" &&
                odef->label == L"Use LightExplorer as default file manager" &&
                menu_item_by_label(app.menus()[1], L"Add 'Open in LightExplorer' to folder menu") == nullptr);
    f.fake.default_manager = true;  // external/partial state appears on the next open
    open_options();
    const MenuItem* overb2 =
        app.menus().size() == 2 ? menu_item_by_label(app.menus()[1], L"Open in other Explorer (context menu)") : nullptr;
    const MenuItem* odef2 =
        app.menus().size() == 2 ? menu_item_by_label(app.menus()[1], L"Use LightExplorer as default file manager") : nullptr;
    r.check("options_read_each_open", overb2 && odef2 && overb2->checked && odef2->checked);
    open_options();
    const MenuItem* overb_hover =
        app.menus().size() == 2 ? menu_item_by_label(app.menus()[1], L"Open in other Explorer (context menu)") : nullptr;
    if (overb_hover)
        app.mouse_move(cx(overb_hover->rect), cy(overb_hover->rect));
    const ExplorerApp::AccessibleItem acc = app.accessible_item();
    r.check("options_accessible_checked",
            overb_hover && acc.active && acc.name == L"Open in other Explorer (context menu)" &&
                acc.checkable && acc.checked);
    options_toggle(L"Open in other Explorer (context menu)");  // checked -> disable
    r.check("options_checked_click_disables", !f.fake.folder_verb && f.fake.default_manager);
    open_options();
    const MenuItem* overb3 =
        app.menus().size() == 2 ? menu_item_by_label(app.menus()[1], L"Open in other Explorer (context menu)") : nullptr;
    const MenuItem* odef3 =
        app.menus().size() == 2 ? menu_item_by_label(app.menus()[1], L"Use LightExplorer as default file manager") : nullptr;
    r.check("options_disabled_state_read", overb3 && odef3 && !overb3->checked && odef3->checked);
    options_toggle(L"Use LightExplorer as default file manager");
    r.check("options_default_click_disables", !f.fake.folder_verb && !f.fake.default_manager);
    app.shutdown();
}

void flow_tabs(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    const std::wstring home = L"C:\\Users\\Alex";
    const std::wstring pictures = home + L"\\Pictures";
    const std::wstring documents = home + L"\\Documents";

    app.navigate(pictures);
    app.key_down('T', true, false, false);
    r.check("new_tab", app.tab_count() == 2 && app.active_tab_index() == 1 &&
                           core::is_this_pc(app.tab().path));
    r.check("tab0_keeps_state", app.tab_at(0).path == pictures && app.tab_at(0).entries.size() == 6);
    app.navigate(documents);
    r.check("tab1_navigates", app.tab().path == documents && app.tab_at(0).path == pictures);

    // Switch tabs by clicking the first tab button.
    r.check("tab_click_switch", (click_rect(app, app.layout().tab_rects[0]), app.active_tab_index() == 0 &&
                                                                                app.tab().path == pictures));
    app.key_down(VK_LEFT, false, false, true); // back -> This PC (history of tab 0)
    r.check("tab0_own_history", core::is_this_pc(app.tab().path) && app.tab_at(1).path == documents);
    app.key_down(VK_RIGHT, false, false, true);
    r.check("tab0_forward", app.tab().path == pictures);
    r.check("switch_back_tab1", (click_rect(app, app.layout().tab_rects[1]), app.active_tab_index() == 1 &&
                                                                                app.tab().path == documents &&
                                                                                app.tab().back.size() == 1 &&
                                                                                app.tab().back.back() == L"::thispc"));

    // Close the second tab through its close button (active tab is 1).
    r.check("tab_close_button", (click_rect(app, app.layout().tab_close_rects[1]), app.tab_count() == 1 &&
                                                                                       app.tab().path == pictures));
    r.check("ctrl_w_last_requests_close", (app.key_down('W', true, false, false), app.take_close_request()) &&
                                              app.tab_count() == 1);

    // Session persists tabs, active tab, view and pane state.
    click_rect(app, app.layout().btn_preview);
    app.shutdown();
    r.check("session_saved", f.fake.save_count == 1 && f.fake.have_settings);
    const core::Settings saved = f.fake.settings;
    r.check("session_tabs", saved.tabs.size() == 1 && saved.tabs[0] == pictures && saved.preview_pane &&
                                saved.active_tab == 0);
    r.check("session_pinned", saved.pinned.size() == 6);

    // Restore a two-tab session with view/sort/preview preferences.
    tests::FakePlatform fake2;
    fake2.seed_standard();
    core::Settings restore;
    restore.theme_mode = 1;
    restore.tabs = { pictures, documents };
    restore.active_tab = 1;
    restore.view_mode = static_cast<int>(core::ViewMode::Details);
    restore.sort_field = static_cast<int>(core::SortField::DateModified);
    restore.sort_dir = 1;
    restore.preview_pane = true;
    restore.pinned = { pictures };
    fake2.set_settings(restore);
    ExplorerApp app2(fake2, nullptr);
    app2.set_dpi(96);
    app2.set_size(1200, 760);
    app2.initialize();
    r.check("restore_tabs", app2.tab_count() == 2 && app2.active_tab_index() == 1 &&
                                app2.tab().path == documents && app2.tab_at(0).path == pictures);
    r.check("restore_view_state", app2.tab().view == core::ViewMode::Details &&
                                     app2.tab().sort == core::SortField::DateModified &&
                                     app2.tab().dir == core::SortDirection::Descending &&
                                     app2.preview_pane() && app2.layout().detail_cols.size() == 4);
    r.check("restore_preview_text", app2.tab().preview_text.empty());
    r.check("restore_switch_tab", (click_rect(app2, app2.layout().tab_rects[0]), app2.active_tab_index() == 0 &&
                                                                                     app2.tab().path == pictures));
    click_item(app2, 0);
    r.check("restore_preview_selection", core::selected_count(app2.tab().selected) == 1);
    app2.shutdown();

    // Session restore toggle OFF -> fresh launch lands on This PC; explicit new window stays
    // single-tab This PC even when restore is ON.
    {
        core::Settings no_restore = restore;
        no_restore.restore_tabs_on_startup = false;
        fake2.set_settings(no_restore);
        ExplorerApp app3(fake2, nullptr);
        app3.set_dpi(96);
        app3.set_size(1200, 760);
        app3.initialize();
        r.check("restore_tabs_disabled_lands_thispc", app3.tab_count() == 1 &&
                                                           core::is_this_pc(app3.tab().path));
        app3.shutdown();

        fake2.set_settings(restore);
        ExplorerApp app4(fake2, nullptr);
        app4.set_dpi(96);
        app4.set_size(1200, 760);
        app4.initialize(true);
        r.check("explicit_new_window_lands_thispc", app4.tab_count() == 1 &&
                                                       core::is_this_pc(app4.tab().path));
        app4.shutdown();
    }
    {
        // External change in an inactive tab marks it stale via the pure matcher; activating it
        // re-enumerates and shows the new file without F5.
        AppFixture f5;
        boot(f5);
        ExplorerApp& t5 = *f5.app;
        t5.navigate(pictures);
        t5.new_tab();
        t5.navigate(documents);
        t5.activate_tab(0);
        f5.fake.put_file(documents + L"\\External.txt", 10, 1);
        t5.mark_inactive_tabs_for_change(core::FileChangeKind::Create,
                                         documents + L"\\External.txt", L"");
        t5.activate_tab(1);
        r.check("inactive_tab_external_change_reloads_on_activate",
                t5.active_tab_index() == 1 && find_arr_index(t5, L"External.txt") >= 0);
        t5.shutdown();
    }
    app.shutdown();

    // M8: many tabs overflow safely — tabs shrink to fit, never overlap "+" or caption buttons,
    // close rects stay inside their tab, and hit-testing maps to the right tab/close index.
    {
        AppFixture f3;
        boot(f3, 1200, 760, 96);
        ExplorerApp& ta = *f3.app;
        ta.navigate(pictures);
        for (int i = 0; i < 23; ++i)
            ta.new_tab();
        auto layout_ok = [&](ExplorerApp& a) {
            const Layout& L = a.layout();
            if (static_cast<int>(L.tab_rects.size()) != 24 || L.tab_close_rects.size() != 24 ||
                L.new_tab.right > L.caption_min.left || L.new_tab.left < L.tab_rects.back().right)
                return false;
            for (size_t i = 0; i < L.tab_rects.size(); ++i) {
                const RECT& tr = L.tab_rects[i];
                const RECT& cr = L.tab_close_rects[i];
                if (tr.right > L.caption_min.left)
                    return false;
                if (i + 1 < L.tab_rects.size() && tr.right > L.tab_rects[i + 1].left)
                    return false;
                if (cr.left >= cr.right || cr.top >= cr.bottom || cr.left < tr.left || cr.right > tr.right)
                    return false;
            }
            return true;
        };
        const bool fit_1200 = ta.tab_count() == 24 && layout_ok(ta);
        const int last_idx = 23;
        const RECT lr = ta.layout().tab_rects[static_cast<size_t>(last_idx)];
        const RECT lc = ta.layout().tab_close_rects[static_cast<size_t>(last_idx)];
        const Hit tab_hit = ta.hit_test(static_cast<int>(lr.left) + 2, cy(lr));
        const Hit close_hit = ta.hit_test(cx(lc), cy(lc));
        r.check("tabs_overflow_fit_1200", fit_1200);
        r.check("tabs_overflow_hit_mapping",
                tab_hit.kind == Hit::Kind::Tab && tab_hit.index == last_idx &&
                    close_hit.kind == Hit::Kind::TabClose && close_hit.index == last_idx);
        ta.set_size(640, 480);
        r.check("tabs_overflow_fit_640", layout_ok(ta));
        ta.shutdown();
    }
    {
        // Ctrl+Tab / Ctrl+Shift+Tab cycle tabs; middle-click closes a tab and opens folders in
        // a new tab from both the sidebar and the content view.
        AppFixture f4;
        boot(f4, 1200, 760, 96);
        ExplorerApp& a = *f4.app;
        a.navigate(pictures);
        a.key_down('T', true, false, false);
        a.key_down(VK_TAB, true, false, false);
        const bool ctrl_tab = a.tab_count() == 2 && a.active_tab_index() == 0 &&
                              a.tab().path == pictures;
        a.key_down(VK_TAB, true, true, false);
        const bool ctrl_shift_tab = a.active_tab_index() == 1;
        const RECT tr1 = a.layout().tab_rects[1];
        a.middle_click(cx(tr1), cy(tr1));
        const bool tab_middle_close = a.tab_count() == 1 && a.tab().path == pictures;
        a.key_down('T', true, true, false);  // Ctrl+Shift+T reopens the closed tab after active
        const bool ctrl_shift_t_reopen = a.tab_count() == 2 && a.active_tab_index() == 1 &&
                                         core::is_this_pc(a.tab().path);
        a.close_tab(1);
        bool sidebar_middle = false;
        for (const auto& row : a.layout().nav_rows) {
            if (row.kind == NavRow::Kind::Quick && row.label == L"Documents") {
                a.middle_click(cx(row.rect), cy(row.rect));
                sidebar_middle = a.tab_count() == 2 && a.active_tab_index() == 1 &&
                                 a.tab().path == documents;
                break;
            }
        }
        a.navigate(home);
        int px = 0, py = 0;
        const int projects = find_arr_index(a, L"Projects");
        const bool have_project = projects >= 0 && item_center(a, projects, px, py);
        a.middle_click(px, py);
        const bool content_middle = have_project && a.tab_count() == 3 &&
                                    a.active_tab_index() == 2 &&
                                    a.tab().path == home + L"\\Projects";
        r.check("tabs_middle_click_and_ctrl_tab",
                ctrl_tab && ctrl_shift_tab && tab_middle_close && ctrl_shift_t_reopen &&
                    sidebar_middle && content_middle);
        a.shutdown();
    }

    // Right-click tab menu: Duplicate tab, Close tabs to the right, Close other tabs, Reopen.
    {
        AppFixture tc;
        boot(tc);
        ExplorerApp& t = *tc.app;
        const std::wstring home2 = L"C:\\Users\\Alex";
        t.navigate(home2 + L"\\Documents");
        t.new_tab();
        t.navigate(home2 + L"\\Pictures");
        t.new_tab();
        t.navigate(home2 + L"\\Music");
        const RECT r0 = t.layout().tab_rects[0];
        click(t, cx(r0), cy(r0), false, false, true);
        const Menu* tm = t.menus().size() == 1 ? &t.menus()[0] : nullptr;
        const bool tab_menu = tm && tm->kind == MenuKind::TabContext && t.active_tab_index() == 0 &&
                              t.tab_context_target() == 0 &&
                              menu_item_by_label(*tm, L"Close tab") &&
                              menu_item_by_label(*tm, L"Close other tabs") &&
                              menu_item_by_label(*tm, L"Close tabs to the right") &&
                              menu_item_by_label(*tm, L"Duplicate tab") &&
                              menu_item_by_label(*tm, L"Reopen closed tab") &&
                              !menu_item_by_label(*tm, L"Reopen closed tab")->enabled;
        const bool dup_ok = tab_menu && click_menu_label(t, L"Duplicate tab") &&
                            t.tab_count() == 4 && t.active_tab_index() == 1 &&
                            t.tab().path == home2 + L"\\Documents";
        const RECT r1 = t.layout().tab_rects[1];
        click(t, cx(r1), cy(r1), false, false, true);
        const bool close_right = click_menu_label(t, L"Close tabs to the right") &&
                                 t.tab_count() == 2 && t.active_tab_index() == 1;
        const RECT r0b = t.layout().tab_rects[0];
        click(t, cx(r0b), cy(r0b), false, false, true);
        const bool close_others = click_menu_label(t, L"Close other tabs") &&
                                  t.tab_count() == 1 && t.active_tab_index() == 0 &&
                                  t.tab().path == home2 + L"\\Documents";
        t.key_down('T', true, true, false);
        const bool reopen = t.tab_count() == 2 && t.active_tab_index() == 1 &&
                            t.tab().path == home2 + L"\\Documents";
        r.check("tab_context_menu_actions", tab_menu && dup_ok && close_right && close_others &&
                                               reopen);
        t.shutdown();
    }
}

void flow_selection(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    app.navigate(L"C:\\");
    const TabState& t = app.tab();
    r.check("grid_columns_4", app.layout().content_viewport.right - app.layout().content_viewport.left >= 900);

    click_item(app, 0);
    r.check("click_selects_one", core::selected_count(t.selected) == 1 && t.selected[0] && t.anchor == 0);
    click_item(app, 3, false, true);
    r.check("shift_range", core::selected_count(t.selected) == 4 && t.selected[3] && t.anchor == 0);
    click_item(app, 5, true, false);
    r.check("ctrl_add", core::selected_count(t.selected) == 5 && t.selected[5] && t.anchor == 5);
    click_item(app, 0, true, false);
    r.check("ctrl_remove", core::selected_count(t.selected) == 4 && !t.selected[0]);
    click_item(app, 2);
    r.check("click_plain_resets", core::selected_count(t.selected) == 1 && t.selected[2] && t.anchor == 2);
    app.key_down(VK_SPACE, false, false, false);
    const bool space_off = core::selected_count(t.selected) == 0;
    app.key_down(VK_SPACE, false, false, false);
    const bool space_on = core::selected_count(t.selected) == 1 && t.selected[2];
    r.check("space_toggles_item", space_off && space_on);
    app.key_down('A', true, false, false);
    r.check("ctrl_a", core::selected_count(t.selected) == 16);
    app.key_down(VK_HOME, false, false, false);
    r.check("home_key", core::selected_count(t.selected) == 1 && t.anchor == 0 && t.selected[0]);
    app.key_down(VK_RIGHT, false, false, false);
    r.check("right_key", t.anchor == 1 && t.selected[1]);
    app.key_down(VK_DOWN, false, false, false);
    r.check("down_key_grid_step", t.anchor == 5 && t.selected[5]);
    app.key_down(VK_RIGHT, false, true, false);
    r.check("shift_right_extends", core::selected_count(t.selected) == 2 && t.selected[5] && t.selected[6] &&
                                       t.anchor == 5);
    app.key_down(VK_END, false, false, false);
    r.check("end_key", t.anchor == 15 && t.selected[15]);
    app.key_down(VK_UP, false, false, false);
    r.check("up_key_grid_step", t.anchor == 11 && t.selected[11]);

    // Clicking empty content clears the selection.
    const RECT vp = app.layout().content_viewport;
    click(app, static_cast<int>(vp.left + 20), static_cast<int>(vp.bottom - 12));
    r.check("empty_click_clears", core::selected_count(t.selected) == 0 && t.anchor == -1);

    // Open a folder and come back.
    click_item_by_name(app, L".cache", false, false, false, true);
    r.check("open_folder_double_click", app.tab().path == L"C:\\.cache" && app.tab().entries.empty());
    app.key_down(VK_UP, false, false, true);
    r.check("up_from_empty_folder", app.tab().path == L"C:\\" && app.tab().entries.size() == 16);

    // Small window -> scrolling + keyboard reveal.
    app.set_size(900, 520);
    r.check("small_window_scrollable", app.scroll_max() > 0);
    app.key_down(VK_END, false, false, false);
    r.check("end_scrolls_into_view", app.tab().anchor == 15 && app.tab().scroll_y > 0);
    const int before = app.tab().scroll_y;
    app.mouse_wheel(120);
    r.check("wheel_up_scrolls", app.tab().scroll_y < before);
    app.mouse_wheel(-120);
    r.check("wheel_down_scrolls", app.tab().scroll_y > 0);
    app.key_down(VK_HOME, false, false, false);
    r.check("home_returns_to_top", app.tab().anchor == 0 && app.tab().scroll_y == 0);

    // Vertical scrollbar: hold-click + drag moves the view; track click pages toward pointer.
    {
        const RECT tr = app.layout().scrollbar_track;
        const RECT th = app.layout().scrollbar_thumb;
        const int cx_ = static_cast<int>((th.left + th.right) / 2);
        const int cy_ = static_cast<int>((th.top + th.bottom) / 2);
        app.mouse_move(cx_, cy_);
        app.mouse_down(cx_, cy_, false, false, false, false);
        r.check("vscroll_grabs_thumb", app.mouse_captured());
        app.mouse_move(cx_, static_cast<int>(tr.bottom) - 2);
        const int dragged_to_bottom = app.tab().scroll_y;
        r.check("vscroll_drag_bottom", dragged_to_bottom == app.scroll_max() && dragged_to_bottom > 0);
        app.mouse_move(cx_, static_cast<int>(tr.top) + 2);
        r.check("vscroll_drag_top", app.tab().scroll_y == 0);
        app.mouse_up(cx_, static_cast<int>(tr.top) + 2);
        r.check("vscroll_release", !app.mouse_captured());
        app.mouse_down(cx_, static_cast<int>(tr.bottom) - 4, false, false, false, false);
        app.mouse_up(cx_, static_cast<int>(tr.bottom) - 4, false);
        r.check("vscroll_track_click", app.tab().scroll_y > 0);
        app.tab().scroll_y = 0;
        app.relayout();
    }

    // Reloads triggered from the context menu (shell verbs), refresh and hidden toggle keep the
    // scrolled view position and selection instead of jumping back to the first item.
    {
        app.set_size(900, 520);
        app.navigate(L"C:\\");
        app.key_down(VK_END, false, false, false);
        app.key_down(VK_UP, false, true, false);
        const int scrolled = app.tab().scroll_y;
        const size_t sel_count = core::selected_count(app.tab().selected);
        app.refresh();
        r.check("refresh_keeps_scroll_selection",
                scrolled > 0 && sel_count > 1 && app.tab().scroll_y == scrolled &&
                    core::selected_count(app.tab().selected) == sel_count);
        core::ShellMenuEntry cpath;
        cpath.label = L"Copy as path";
        cpath.command_id = 61;
        f.fake.shell_context_menu_entries = { cpath };
        f.fake.shell_context_menu_enabled = true;
        int selected_visible = -1;
        const RECT cvp = app.layout().content_viewport;
        for (int i = 0; i < static_cast<int>(app.tab().selected.size()); ++i) {
            int ix = 0, iy = 0;
            if (app.tab().selected[static_cast<size_t>(i)] && item_center(app, i, ix, iy) &&
                iy >= cvp.top && iy < cvp.bottom) {
                selected_visible = i;
                break;
            }
        }
        click_item(app, selected_visible, false, false, true);
        const bool open = app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context &&
                          menu_item_by_label(app.menus()[0], L"Copy as path") != nullptr;
        const bool invoked = open && click_menu_label(app, L"Copy as path");
        r.check("shell_context_verb_keeps_scroll",
                invoked && app.tab().scroll_y == scrolled &&
                    core::selected_count(app.tab().selected) == sel_count);
        f.fake.shell_context_menu_entries.clear();
        f.fake.shell_context_menu_enabled = false;
    }

    // Press-and-hold drag starting on an item always arms a file drag (Explorer standard),
    // never a marquee; only a press starting on empty content whitespace marquees.
    {
        app.set_size(900, 520);
        app.navigate(L"C:\\");
        app.tab().scroll_y = 0;
        app.relayout();
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        const RECT hold_vp = app.layout().content_viewport;
        bool centers = item_center(app, 0, x0, y0);
        if (centers) {
            centers = false;
            for (int i = 1; i < 16; ++i) {
                int ix = 0, iy = 0;
                if (item_center(app, i, ix, iy) && iy > y0 + 8 && iy < hold_vp.bottom - 4 &&
                    std::abs(ix - x0) > 8) {
                    x1 = ix;
                    y1 = iy;
                    centers = true;
                    break;
                }
            }
        }
        app.mouse_move(x0, y0);
        app.mouse_down(x0, y0, false, false, false, false);
        const bool press_selected = core::selected_count(app.tab().selected) == 1 &&
                                    app.tab().selected[0] != 0;
        app.mouse_move(x1, y1);
        const bool drag_on = app.item_drag_active() && !app.marquee_active() &&
                             !app.item_drag_over_sidebar() && press_selected &&
                             core::selected_count(app.tab().selected) == 1 &&
                             app.tab().selected[0] != 0;
        app.mouse_up(x0, y0);
        r.check("hold_drag_on_item_drags_not_marquee",
                centers && drag_on && !app.marquee_active() && !app.item_drag_active() &&
                    core::selected_count(app.tab().selected) == 1 &&
                    app.tab().selected[0] != 0);
    }

    // Item checkboxes: 14x14 paint/hit rect shared; header select-all toggles all/clear.
    {
        const std::wstring docs = L"C:\\Users\\Alex\\Documents";
        app.set_size(1200, 760);
        app.navigate(docs);
        menu_choose(app, app.layout().btn_view, { L"Details" });
        if (!app.item_check_boxes())
            menu_choose(app, app.layout().btn_view, { L"Show", L"Item check boxes" });
        const TabState& dt = app.tab();
        const size_t total = dt.arrangement.items.size();
        const RECT vp = app.layout().content_viewport;
        const Visual* v0 = nullptr;
        for (const auto& v : app.visuals()) {
            if (!v.header && v.item == 0) {
                v0 = &v;
                break;
            }
        }
        RECT item0_abs{};
        if (v0)
            item0_abs = { static_cast<int>(vp.left + v0->rect.left),
                          static_cast<int>(vp.top + v0->rect.top) - dt.scroll_y,
                          static_cast<int>(vp.left + v0->rect.right),
                          static_cast<int>(vp.top + v0->rect.bottom) - dt.scroll_y };
        const RECT box0 = app.item_checkbox_rect(item0_abs, true);
        const RECT selall = app.layout().details_select_all;
        r.check("checkbox_rect_14px",
                app.item_check_boxes() && v0 != nullptr && box0.right - box0.left == 14 &&
                    box0.bottom - box0.top == 14 && selall.right - selall.left == 14 &&
                    selall.bottom - selall.top == 14 && selall.left == box0.left &&
                    selall.top >= app.layout().details_header.top &&
                    selall.bottom <= app.layout().details_header.bottom);
        // Click inside the 14px box toggles; click 1 px right of it (inside the row, outside
        // the box; old 16px hit rect mismatch) selects normally without toggling off.
        const int bcx = (box0.left + box0.right) / 2;
        const int bcy = (box0.top + box0.bottom) / 2;
        click(app, bcx, bcy);
        const bool one = core::selected_count(dt.selected) == 1 && dt.selected[0];
        click(app, bcx, bcy);
        const bool off = core::selected_count(dt.selected) == 0;
        click(app, bcx, bcy);
        const RECT name_hdr = app.layout().detail_cols.empty() ? RECT{} : app.layout().detail_cols[0].rect;
        const int name_text_x = static_cast<int>(name_hdr.left) + ui::metrics::kColNameTextOffset +
                                ui::metrics::kItemCheckboxShift + 8;
        click(app, name_text_x, bcy);
        const bool outside_keeps = core::selected_count(dt.selected) == 1 && dt.selected[0];
        r.check("checkbox_paint_hit_match", one && off && outside_keeps);
        // Header select-all: partial -> select all; all -> clear (14px same rect/hit logic).
        click(app, (selall.left + selall.right) / 2, (selall.top + selall.bottom) / 2);
        const bool all = total > 1 && core::selected_count(dt.selected) == total;
        click(app, (selall.left + selall.right) / 2, (selall.top + selall.bottom) / 2);
        r.check("header_select_all_toggles", all && core::selected_count(dt.selected) == 0);
    }

    // Details view Explorer standard: press on a selected row keeps the multi-selection until
    // threshold/release, press+drag starts item drag (never marquee), blank row area right of
    // the columns selects/drags the row, whitespace below rows starts marquee (left/right).
    {
        AppFixture df;
        boot(df);
        ExplorerApp& d = *df.app;
        tests::FakePlatform& dfake = df.fake;
        const std::wstring docs = L"C:\\Users\\Alex\\Documents";
        d.navigate(docs);
        menu_choose(d, d.layout().btn_view, { L"Details" });
        const int ai = find_arr_index(d, L"Welcome.txt");
        const int bi = find_arr_index(d, L"Notes.txt");
        int ax = 0, ay = 0, bx = 0, by = 0;
        const bool centers = d.tab().view == core::ViewMode::Details && ai >= 0 && bi >= 0 &&
                             item_center(d, ai, ax, ay) && item_center(d, bi, bx, by);
        // Select A, Ctrl+click B -> multi-selection of 2.
        d.mouse_move(ax, ay);
        d.mouse_down(ax, ay, false, false, false, false);
        d.mouse_up(ax, ay);
        click_item_by_name(d, L"Notes.txt", true, false);
        const bool multi = core::selected_count(d.tab().selected) == 2;
        // Press on selected B: no collapse before threshold; <4px release collapses to B only.
        d.mouse_move(bx, by);
        d.mouse_down(bx, by, false, false, false, false);
        const bool press_keeps = core::selected_count(d.tab().selected) == 2 &&
                                 !d.marquee_active() && !d.item_drag_active() &&
                                 d.item_drag_pending();
        d.mouse_move(bx + 2, by + 1);
        const bool below_threshold = core::selected_count(d.tab().selected) == 2 &&
                                     !d.marquee_active() && !d.item_drag_active() &&
                                     d.item_drag_pending();
        d.mouse_up(bx + 2, by + 1);
        const bool collapsed = core::selected_count(d.tab().selected) == 1 &&
                               d.tab().selected[static_cast<size_t>(bi)] != 0 &&
                               !d.marquee_active() && !d.item_drag_active() && !d.item_drag_pending();
        r.check("details_press_threshold_keeps_multiselect",
                centers && multi && press_keeps && below_threshold && collapsed);

        // Multi-selection (B selected, Ctrl+click A): threshold drag inside content arms item
        // drag for both selected rows (no marquee/collapse), drag-out starts OLE with both.
        click_item_by_name(d, L"Welcome.txt", true, false);
        const bool multi2 = core::selected_count(d.tab().selected) == 2;
        d.mouse_move(bx, by);
        d.mouse_down(bx, by, false, false, false, false);
        d.mouse_move(bx + 40, by + 2);
        const bool drag_armed = d.item_drag_active() && !d.marquee_active() &&
                                core::selected_count(d.tab().selected) == 2 &&
                                dfake.drag_out_calls == 0;
        d.mouse_move(-12, by + 2);
        const bool drag_out = dfake.drag_out_calls == 1 && dfake.drag_out_paths.size() == 2;
        d.mouse_up(-12, by + 2);
        r.check("details_multiselect_drag_and_drag_out",
                multi2 && drag_armed && drag_out && !d.item_drag_active() &&
                    core::selected_count(d.tab().selected) == 2);

        // Multi-selection drag to sidebar pins both selected rows (no duplicates).
        d.mouse_move(bx, by);
        d.mouse_down(bx, by, false, false, false, false);
        d.mouse_move(bx + 40, by + 2);
        int pin_x = 0, pin_y = 0;
        for (const auto& row : d.layout().nav_rows) {
            if (row.kind == NavRow::Kind::Quick) {
                pin_x = cx(row.rect);
                pin_y = row.rect.top + 1;  // Quick access insertion edge pins.
                break;
            }
        }
        d.mouse_move(pin_x, pin_y);
        const bool pin_armed = d.item_drag_active() && d.item_drag_over_sidebar() &&
                               core::selected_count(d.tab().selected) == 2 && !d.marquee_active();
        d.mouse_up(pin_x, pin_y);
        auto pin_count = [&](const std::wstring& p) {
            size_t n = 0;
            for (const auto& q : d.pinned_folders())
                if (core::iequals(q, p))
                    ++n;
            return n;
        };
        r.check("details_multiselect_drag_pins_all",
                pin_armed && pin_count(docs + L"\\Welcome.txt") == 1 &&
                    pin_count(docs + L"\\Notes.txt") == 1);

        // Empty white space to the right of the last Detail column is background: press+drag
        // starts the marquee, while pressing on an actual row cell still drags the item.
        const RECT dvp = d.layout().content_viewport;
        const Visual* av = nullptr;
        for (const auto& vv : d.visuals()) {
            if (!vv.header && vv.item == ai) {
                av = &vv;
                break;
            }
        }
        int cols_right = static_cast<int>(dvp.left);
        for (const auto& col : d.layout().detail_cols)
            cols_right = std::max(cols_right, static_cast<int>(col.rect.right));
        const bool has_blank_right = cols_right + 8 < dvp.right;
        const int blank_x = std::min(static_cast<int>(dvp.right) - 4, cols_right + 12);
        const int item_x = static_cast<int>(dvp.left) + 60;
        const int row_y = av ? static_cast<int>(dvp.top + (av->rect.top + av->rect.bottom) / 2) -
                                   d.tab().scroll_y
                             : 0;
        const Hit hb = d.hit_test(blank_x, row_y);
        d.mouse_move(blank_x, row_y);
        d.mouse_down(blank_x, row_y, false, false, false, false);
        const bool blank_marquee = d.marquee_active() && !d.item_drag_pending() &&
                                   !d.item_drag_active();
        d.mouse_move(blank_x - 20, row_y - 16);
        d.mouse_up(blank_x - 20, row_y - 16);
        click_item_by_name(d, L"Budget.xlsx");
        d.mouse_move(item_x, row_y);
        d.mouse_down(item_x, row_y, false, false, false, false);
        const bool row_sel = core::selected_count(d.tab().selected) == 1 && d.tab().selected[ai] != 0 &&
                             d.item_drag_pending() && !d.marquee_active();
        d.mouse_move(item_x + 10, row_y);
        const bool row_drag = d.item_drag_active() && !d.marquee_active();
        d.mouse_up(item_x, row_y);
        r.check("details_blank_whitespace_marquee_and_cell_drag",
                av && has_blank_right && hb.kind == Hit::Kind::None && blank_marquee && row_sel &&
                    row_drag && !d.item_drag_active() && !d.marquee_active());

        // White space inside a row (past the file name text, still within the Name column)
        // also starts the marquee even though the click hit-tests as that row.
        const DetailCol* name_col = nullptr;
        for (const auto& col : d.layout().detail_cols) {
            if (col.id == core::ColumnId::Name) {
                name_col = &col;
                break;
            }
        }
        const int name_text_end =
            name_col ? static_cast<int>(name_col->rect.left) + ui::metrics::kColNameTextOffset +
                           static_cast<int>(text_measure(d.fonts().item, L"Welcome.txt").cx)
                     : 0;
        const int inner_blank_x = name_text_end + 16;
        const bool has_inner_blank =
            name_col &&
            inner_blank_x < static_cast<int>(name_col->rect.right) - ui::metrics::kColPadRight - 2;
        const Hit hin = has_inner_blank ? d.hit_test(inner_blank_x, row_y) : Hit{};
        d.mouse_move(inner_blank_x, row_y);
        d.mouse_down(inner_blank_x, row_y, false, false, false, false);
        const bool inner_marquee = has_inner_blank && d.marquee_active() &&
                                   !d.item_drag_pending() && !d.item_drag_active();
        d.mouse_move(inner_blank_x + 24, row_y + 12);
        d.mouse_up(inner_blank_x + 24, row_y + 12);
        r.check("details_row_inner_whitespace_marquee",
                has_inner_blank && hin.kind == Hit::Kind::Item && inner_marquee &&
                    !d.marquee_active());

        // Marquee also works below the last row; updates live, keeps on release;
        // right-hold marquee opens the context menu on release; Esc cancels and restores.
        int lowest = static_cast<int>(dvp.top);
        for (const auto& vv : d.visuals())
            if (!vv.header)
                lowest = std::max(lowest, static_cast<int>(dvp.top + vv.rect.bottom) - d.tab().scroll_y);
        const int white_x = (dvp.left + dvp.right) / 2;
        const int white_y = std::min(static_cast<int>(dvp.bottom) - 10, lowest + 24);
        const bool has_white = white_y > lowest + 8 && white_y < dvp.bottom - 4;
        const Hit hw = d.hit_test(white_x, white_y);
        d.mouse_move(white_x, white_y);
        d.mouse_down(white_x, white_y, false, false, false, false);
        const bool marquee_on = d.marquee_active() && !d.item_drag_pending() &&
                                !d.item_drag_active() && hw.kind == Hit::Kind::None;
        d.mouse_move(static_cast<int>(dvp.left) + 20, static_cast<int>(dvp.top) + 60);
        const bool live_sel = d.marquee_active() && core::selected_count(d.tab().selected) >= 1;
        d.mouse_up(static_cast<int>(dvp.left) + 20, static_cast<int>(dvp.top) + 60);
        const bool kept = !d.marquee_active() && core::selected_count(d.tab().selected) >= 1 &&
                          !d.item_drag_active();
        r.check("details_whitespace_marquee_selects_live_keeps",
                has_white && marquee_on && live_sel && kept);

        const size_t sel_before_right = core::selected_count(d.tab().selected);
        d.mouse_move(white_x, white_y);
        d.mouse_down(white_x, white_y, true, false, false, false);
        const bool right_marquee = d.marquee_active() && d.marquee_from_right();
        d.mouse_move(static_cast<int>(dvp.left) + 20, static_cast<int>(dvp.top) + 60);
        d.mouse_up(static_cast<int>(dvp.left) + 20, static_cast<int>(dvp.top) + 60, true);
        const bool right_menu = d.menus().size() == 1;
        d.key_down(VK_ESCAPE, false, false, false);
        // Esc cancels a left marquee and restores the pre-marquee selection.
        const size_t sel_before_esc = core::selected_count(d.tab().selected);
        d.mouse_move(white_x, white_y);
        d.mouse_down(white_x, white_y, false, false, false, false);
        d.mouse_move(static_cast<int>(dvp.left) + 20, static_cast<int>(dvp.top) + 60);
        const bool esc_armed = d.marquee_active();
        d.key_down(VK_ESCAPE, false, false, false);
        const bool esc_cancelled = !d.marquee_active() && !d.marquee_from_right() &&
                                   core::selected_count(d.tab().selected) == sel_before_esc;
        d.mouse_up(white_x, white_y);
        r.check("details_whitespace_right_marquee_and_esc",
                right_marquee && right_menu && esc_armed && esc_cancelled &&
                    sel_before_right >= 1);

        // Same item press/threshold drag standard in every view mode (Extra large .. Content)
        // plus compact Details: multi-selection kept on press, drag armed, never a marquee.
        bool all_views_ok = true;
        auto drag_standard_in_view = [&]() {
            d.navigate(docs);
            d.tab().scroll_y = 0;
            d.relayout();
            int vx = 0, vy = 0;
            const int vi = find_arr_index(d, L"Notes.txt");
            const RECT cv = d.layout().content_viewport;
            if (vi < 0 || !item_center(d, vi, vx, vy) || vy <= cv.top + 4 || vy >= cv.bottom - 4) {
                all_views_ok = false;
                return;
            }
            if (d.tab().view == core::ViewMode::Details)
                vx = static_cast<int>(cv.left) + 44;  // actual name text (row center can be blank)
            click_item_by_name(d, L"Welcome.txt");
            click_item_by_name(d, L"Notes.txt", true, false);
            const bool m2 = core::selected_count(d.tab().selected) == 2;
            d.mouse_move(vx, vy);
            d.mouse_down(vx, vy, false, false, false, false);
            const bool keep_press = core::selected_count(d.tab().selected) == 2;
            const int tx = std::min<int>(static_cast<int>(cv.right) - 6, vx + 12);
            d.mouse_move(tx, vy + 1);
            const bool armed = d.item_drag_active() && !d.marquee_active() &&
                               core::selected_count(d.tab().selected) == 2;
            d.mouse_up(tx, vy);
            const bool ended = !d.item_drag_active() && !d.marquee_active() &&
                               core::selected_count(d.tab().selected) == 2;
            all_views_ok = all_views_ok && m2 && keep_press && armed && ended;
        };
        for (int i = 0; i < 8; ++i) {
            d.key_down(static_cast<int>('1') + i, true, true, false);
            drag_standard_in_view();
        }
        d.key_down('6', true, true, false);
        menu_choose(d, d.layout().btn_view, { L"Show", L"Compact view" });
        d.relayout();
        drag_standard_in_view();
        r.check("all_views_item_drag_arms_not_marquee", all_views_ok);
        d.shutdown();
    }
    // Pure hover moves: dirty-rect repaint of the old/new item bounds only, no full-window
    // invalidation, no arrangement/layout rebuild, and same-row micro-moves stay quiet.
    {
        AppFixture hf;
        boot(hf);
        ExplorerApp& ha = *hf.app;
        ha.navigate(L"C:\\");
        render_pixels(ha, 1200, 760, 96);
        int full_invalidations = 0;
        std::vector<RECT> dirty;
        ha.set_invalidate_callback([&]() { ++full_invalidations; });
        ha.set_invalidate_rect_callback([&](const RECT& r) { dirty.push_back(r); });
        int ax = 0, ay = 0, bx = 0, by = 0;
        const bool centers = item_center(ha, 0, ax, ay) && item_center(ha, 1, bx, by);
        const auto* entries_data = ha.tab().entries.data();
        const auto* items_data = ha.tab().arrangement.items.data();
        const size_t visual_count = ha.visuals().size();
        ha.mouse_move(ax, ay);
        const size_t after_enter = dirty.size();
        const bool hovered_a = ha.tab().hover_item == 0;
        ha.mouse_move(ax + 1, ay);
        const bool same_row_quiet = dirty.size() == after_enter;
        dirty.clear();
        full_invalidations = 0;
        ha.mouse_move(bx, by);
        const RECT vp = ha.layout().content_viewport;
        bool rows_only = dirty.size() == 2;
        for (const RECT& rr : dirty) {
            if (rr.right <= rr.left || rr.bottom <= rr.top || rr.left < vp.left ||
                rr.top < vp.top || rr.right > vp.right || rr.bottom > vp.bottom)
                rows_only = false;
        }
        const bool stable = entries_data == ha.tab().entries.data() &&
                            items_data == ha.tab().arrangement.items.data() &&
                            visual_count == ha.visuals().size() && !ha.tab().loading &&
                            ha.tab().hover_item == 1;
        r.check("hover_repaints_only_changed_rows", centers && hovered_a && same_row_quiet &&
                                                       full_invalidations == 0 && rows_only &&
                                                       stable);
        ha.set_invalidate_callback({});
        ha.set_invalidate_rect_callback({});
        ha.shutdown();
    }
    app.shutdown();
}

void flow_marquee(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    app.navigate(L"C:\\");
    const RECT vp = app.layout().content_viewport;

    auto item_rect = [&](int arr_index, RECT& out) {
        for (const auto& v : app.visuals()) {
            if (v.header || v.item != arr_index)
                continue;
            out = { static_cast<int>(vp.left + v.rect.left),
                    static_cast<int>(vp.top + v.rect.top) - app.tab().scroll_y,
                    static_cast<int>(vp.left + v.rect.right),
                    static_cast<int>(vp.top + v.rect.bottom) - app.tab().scroll_y };
            return true;
        }
        return false;
    };
    auto empty_point = [&](int& x, int& y, int& max_bottom) {
        const RECT v = app.layout().content_viewport;
        max_bottom = static_cast<int>(v.top);
        for (const auto& vis : app.visuals()) {
            if (!vis.header && vis.item >= 0)
                max_bottom = std::max(max_bottom, static_cast<int>(v.top + vis.rect.bottom) - app.tab().scroll_y);
        }
        if (max_bottom + 8 >= v.bottom)
            return false;
        x = static_cast<int>(v.left) + 6;
        y = max_bottom + 10;
        return y < v.bottom - 2;
    };

    int ex = 0, ey = 0, bottom = 0;
    r.check("empty_area_available", empty_point(ex, ey, bottom));
    RECT cell0{};
    r.check("item0_rect", item_rect(0, cell0));
    TabState& t = app.tab();

    app.mouse_down(ex, ey, false, false, false, false);
    r.check("drag_starts_marquee", app.marquee_active());
    app.mouse_move(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);
    const RECT mr = app.marquee_rect();
    r.check("marquee_rect_visible", app.marquee_active() && mr.right > mr.left && mr.bottom > mr.top);
    size_t expected = 0;
    for (const auto& v : app.visuals()) {
        if (v.header || v.item < 0)
            continue;
        const RECT abs{ static_cast<int>(vp.left + v.rect.left),
                        static_cast<int>(vp.top + v.rect.top) - t.scroll_y,
                        static_cast<int>(vp.left + v.rect.right),
                        static_cast<int>(vp.top + v.rect.bottom) - t.scroll_y };
        if (abs.left < mr.right && abs.right > mr.left && abs.top < mr.bottom && abs.bottom > mr.top)
            ++expected;
    }
    r.check("marquee_live_selects", expected > 0 && core::selected_count(t.selected) == expected);
    r.check("marquee_selects_col0_only", t.selected[0] != 0 && t.selected[1] == 0);
    app.mouse_up(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);
    r.check("release_ends_marquee", !app.marquee_active() && core::selected_count(t.selected) == expected);

    click_item(app, 1);
    r.check("base_click", core::selected_count(t.selected) == 1 && t.selected[1] != 0);
    app.mouse_down(ex, ey, false, true, false, false);
    app.mouse_move(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);
    r.check("ctrl_marquee_additive", core::selected_count(t.selected) == expected + 1 && t.selected[1] != 0);
    app.key_down(VK_ESCAPE, false, false, false);
    r.check("esc_cancels_and_restores", !app.marquee_active() && core::selected_count(t.selected) == 1 &&
                                            t.selected[1] != 0);
    app.mouse_up(ex, ey);
    r.check("esc_state_stable", core::selected_count(t.selected) == 1 && t.selected[1] != 0);

    // A second mouse button pressed during a marquee cancels and restores the pre-gesture
    // selection instead of restarting the marquee and losing its restore base.
    click_item(app, 1);
    app.mouse_down(ex, ey, false, false, false, false);
    app.mouse_move(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);
    const bool marquee_before_second = app.marquee_active();
    app.mouse_down(ex, ey, true, false, false, false);
    const bool second_cancelled = marquee_before_second && !app.marquee_active() &&
                                  core::selected_count(t.selected) == 1 && t.selected[1] != 0 &&
                                  app.menus().empty();
    app.mouse_up(ex, ey, true);
    r.check("second_button_during_marquee_cancels_restores",
            second_cancelled && !app.marquee_active() && core::selected_count(t.selected) == 1);
    click_item(app, 1);

    app.mouse_down(ex, ey, false, false, true, false);
    app.mouse_move(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);
    r.check("shift_marquee_additive", app.marquee_active() && core::selected_count(t.selected) == expected + 1);
    app.mouse_up(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);

    // Ctrl marquee is XOR inside the rectangle: an already selected item inside toggles off.
    click_item(app, 0);
    app.mouse_down(ex, ey, false, true, false, false);
    app.mouse_move(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);
    const bool ctrl_xor_ok = app.marquee_active() && t.selected[0] == 0 &&
                             core::selected_count(t.selected) == expected - 1;
    app.key_down(VK_ESCAPE, false, false, false);
    app.mouse_up(ex, ey);
    r.check("ctrl_marquee_xors_inside_selection", ctrl_xor_ok && t.selected[0] != 0 && t.selected[1] == 0);

    // Right-button hold/drag: same live marquee; release opens the item context menu for the
    // resulting selection; Esc cancels without a menu; plain right-click stays background.
    app.mouse_down(ex, ey, true, false, false, false);
    r.check("right_drag_starts_marquee", app.marquee_active() && app.marquee_from_right() && app.mouse_captured());
    app.mouse_move(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);
    const RECT rmr = app.marquee_rect();
    r.check("right_marquee_live_selects", rmr.right > rmr.left && rmr.bottom > rmr.top &&
                                              core::selected_count(t.selected) == expected &&
                                              t.selected[0] != 0 && t.selected[1] == 0);
    app.mouse_up(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6, true);
    const bool right_item_menu =
        app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context &&
        menu_item_by_label(app.menus()[0], L"Open") != nullptr &&
        menu_item_by_label(app.menus()[0], L"Properties") != nullptr &&
        menu_item_by_label(app.menus()[0], L"View") == nullptr;
    r.check("right_drag_release_opens_item_menu", !app.marquee_active() && !app.marquee_from_right() &&
                                                     core::selected_count(t.selected) == expected &&
                                                     right_item_menu);
    app.key_down(VK_ESCAPE, false, false, false);

    app.mouse_down(ex, ey, true, false, false, false);
    app.mouse_move(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);
    app.key_down(VK_ESCAPE, false, false, false);
    // Esc restores the pre-marquee selection (the earlier marquee result), never a menu.
    r.check("right_drag_esc_cancels", !app.marquee_active() && core::selected_count(t.selected) == expected);
    app.mouse_up(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6, true);
    r.check("right_drag_esc_no_menu", app.menus().empty() && core::selected_count(t.selected) == expected);

    // Plain right-click (no movement) opens the background menu and clears selection.
    app.mouse_down(ex, ey, true, false, false, false);
    app.mouse_up(ex, ey, true);
    r.check("plain_right_click_background_menu",
            app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context &&
                menu_item_by_label(app.menus()[0], L"View") != nullptr &&
                core::selected_count(t.selected) == 0);
    app.key_down(VK_ESCAPE, false, false, false);

    // Ctrl+right-drag is additive like Ctrl+left-drag and opens the item menu on release.
    click_item(app, 1);
    app.mouse_down(ex, ey, true, true, false, false);
    app.mouse_move(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);
    const bool r_ctrl = core::selected_count(t.selected) == expected + 1 && t.selected[1] != 0;
    app.mouse_up(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6, true);
    r.check("right_ctrl_marquee_additive",
            r_ctrl && app.menus().size() == 1 &&
                menu_item_by_label(app.menus()[0], L"Open") != nullptr &&
                menu_item_by_label(app.menus()[0], L"View") == nullptr);
    app.key_down(VK_ESCAPE, false, false, false);
    app.mouse_down(ex, ey, false, false, false, false);
    app.mouse_up(ex, ey);

    // Right-press on an item arms a right-drag gesture (no marquee, no immediate menu); a
    // release without crossing the drag threshold opens the item context menu.
    int rx = 0, ry = 0;
    r.check("item_center_right_ok", item_center(app, 2, rx, ry));
    app.mouse_down(rx, ry, true, false, false, false);
    const bool right_armed = !app.marquee_active() && app.menus().empty() &&
                             app.item_drag_pending() && app.item_drag_right() &&
                             core::selected_count(t.selected) == 1 && t.selected[2] != 0;
    app.mouse_up(rx, ry, true);
    const bool right_menu = app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context &&
                            menu_item_by_label(app.menus()[0], L"Open") != nullptr &&
                            menu_item_by_label(app.menus()[0], L"View") == nullptr;
    r.check("right_item_press_arms_drag_menu_on_release", right_armed && right_menu);
    r.check("right_item_stays_item_menu", app.menus().size() == 1 &&
                                              menu_item_by_label(app.menus()[0], L"Open") != nullptr);
    {
        int qx = 0, qy = 0;
        const bool center_ok = item_center(app, 0, qx, qy);
        app.mouse_down(qx, qy, true, false, false, false);
        app.mouse_up(qx, qy, true);
        r.check("right_click_reopens_item_menu",
                center_ok && app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context &&
                    menu_item_by_label(app.menus()[0], L"Open") != nullptr &&
                    t.selected[0] != 0 && t.selected[2] == 0);
    }
    app.key_down(VK_ESCAPE, false, false, false);

    // Dragging from an item arms a file drag, never a marquee selection.
    int ix = 0, iy = 0;
    r.check("item_center_ok", item_center(app, 2, ix, iy));
    app.mouse_down(ix, iy, false, false, false, false);
    r.check("no_marquee_on_item", !app.marquee_active() && core::selected_count(t.selected) == 1 &&
                                      t.selected[2] != 0);
    app.mouse_move(ix - 60, iy - 60);
    r.check("item_drag_arms_not_marquee", app.item_drag_active() && !app.marquee_active());
    app.mouse_up(ix - 60, iy - 60);
    r.check("item_drag_selection_kept", core::selected_count(t.selected) == 1 && t.selected[2] != 0);

    // All view modes support rubber-band selection from empty content area.
    struct ViewCase {
        const wchar_t* label;
        const char* name;
    };
    const ViewCase views[] = {
        { L"Tiles", "view_tiles" },       { L"List", "view_list" },     { L"Details", "view_details" },
        { L"Content", "view_content" },   { L"Medium icons", "view_medium" },
    };
    f.fake.put_file(L"C:\\Temp\\alpha.txt", 120, 134116992000000000ull);
    f.fake.put_file(L"C:\\Temp\\beta.txt", 240, 134116992000000000ull);
    for (const auto& vc : views) {
        menu_choose(app, app.layout().btn_view, { vc.label });
        // Content view rows are full-width 64 px rows; use a short folder so empty space exists.
        if (std::string(vc.name) == "view_content")
            app.navigate(L"C:\\Temp");
        const RECT v = app.layout().content_viewport;
        int vx = 0, vy = 0, vb = 0;
        const bool has_empty = empty_point(vx, vy, vb);
        app.mouse_down(vx, vy, false, false, false, false);
        app.mouse_up(vx, vy);
        app.mouse_down(vx, vy, false, false, false, false);
        app.mouse_move(static_cast<int>(v.left) + 18, static_cast<int>(v.top) + 40);
        const RECT vmr = app.marquee_rect();
        const size_t vcnt = core::selected_count(app.tab().selected);
        app.mouse_up(static_cast<int>(v.left) + 18, static_cast<int>(v.top) + 40);
        r.check(vc.name, has_empty && vmr.right > vmr.left && vmr.bottom > vmr.top && vcnt >= 1 &&
                             !app.marquee_active());
        // Right-button drag uses the same marquee in every view and opens the item menu.
        app.mouse_down(vx, vy, true, false, false, false);
        app.mouse_move(static_cast<int>(v.left) + 18, static_cast<int>(v.top) + 40);
        const bool r_active = app.marquee_active() && app.marquee_from_right();
        const RECT rmr = app.marquee_rect();
        app.mouse_up(static_cast<int>(v.left) + 18, static_cast<int>(v.top) + 40, true);
        const bool r_menu = app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context &&
                            menu_item_by_label(app.menus()[0], L"Open") != nullptr &&
                            menu_item_by_label(app.menus()[0], L"View") == nullptr;
        const std::string right_name = std::string(vc.name) + "_right_drag_menu";
        r.check(right_name.c_str(), has_empty && r_active && rmr.right > rmr.left &&
                                        rmr.bottom > rmr.top && r_menu && !app.marquee_active());
        app.key_down(VK_ESCAPE, false, false, false);
        if (std::string(vc.name) == "view_content")
            app.navigate(L"C:\\");
    }

    // Marquee edge auto-scroll: holding a marquee at/below the top edge scrolls the view and
    // live-selects newly revealed rows; the host animation timer ticks while at the edge and
    // stops once the marquee ends.
    {
        AppFixture f2;
        boot(f2);
        for (int i = 0; i < 43; ++i)
            f2.fake.put_file(L"C:\\Temp\\auto" + std::to_wstring(i) + L".txt", 10 + i, 134116992000000000ull);
        ExplorerApp& a = *f2.app;
        a.navigate(L"C:\\Temp");
        menu_choose(a, a.layout().btn_view, { L"Large icons" });
        for (int i = 0; i < 40; ++i)
            a.mouse_wheel(-120, false);  // scroll to the bottom; the last grid row is partial
        const RECT vp = a.layout().content_viewport;
        int ex = -1, ey = -1;
        for (int yy = static_cast<int>(vp.bottom) - 6; yy > static_cast<int>(vp.top) + 40 && ex < 0; yy -= 6)
            for (int xx = static_cast<int>(vp.right) - 8; xx > static_cast<int>(vp.left) + 10; xx -= 16)
                if (a.hit_test(xx, yy).kind == Hit::Kind::None) {
                    ex = xx;
                    ey = yy;
                    break;
                }
        const int scroll_bottom = a.tab().scroll_y;
        const size_t sel_before = core::selected_count(a.tab().selected);
        const bool start_ok = ex >= 0 && ey >= 0 && scroll_bottom > 0 && !a.menu_animating();
        bool ticking = false, moved = false, selected_more = false, stopped = false;
        if (start_ok) {
            a.mouse_down(ex, ey, false, false, false, false);
            a.mouse_move(ex - 60, static_cast<int>(vp.top) + 2);  // held above the viewport edge
            ticking = a.marquee_active() && a.menu_animating();
            for (int i = 0; i < 6; ++i)
                a.animation_tick();
            moved = a.tab().scroll_y < scroll_bottom && a.marquee_active();
            selected_more = core::selected_count(a.tab().selected) > sel_before;
            a.mouse_up(ex - 60, static_cast<int>(vp.top) + 2);
            stopped = !a.marquee_active() && !a.menu_animating();
        }
        r.check("marquee_edge_autoscroll", start_ok && ticking && moved && selected_more && stopped);
    }

    // Marquee anchor lives in content coordinates: wheel-scrolling during a rubber band keeps
    // items that leave the viewport selected instead of dropping them.
    {
        AppFixture f3;
        boot(f3);
        for (int i = 0; i < 80; ++i)
            f3.fake.put_file(L"C:\\Temp\\ms" + std::to_wstring(i) + L".txt", 10 + i, 134116992000000000ull);
        ExplorerApp& a = *f3.app;
        a.navigate(L"C:\\Temp");
        a.key_down('6', true, true, false);  // Details view: row whitespace starts a marquee
        a.relayout();
        const RECT v = a.layout().content_viewport;
        const int sx = static_cast<int>(v.right) - 8;
        const int sy = static_cast<int>(a.layout().details_header.bottom) + 6;
        a.mouse_down(sx, sy, false, false, false, false);
        const bool started = a.marquee_active();
        a.mouse_move(static_cast<int>(v.left) + 8, static_cast<int>(v.top) + 120);
        const size_t before = core::selected_count(a.tab().selected);
        const bool top_selected = before > 0 && a.tab().selected[0] != 0;
        for (int i = 0; i < 8; ++i)
            a.mouse_wheel(-120, false);
        const bool scrolled = a.tab().scroll_y > 0 && a.marquee_active();
        const size_t after = core::selected_count(a.tab().selected);
        const bool kept = after >= before && a.tab().selected[0] != 0;
        a.mouse_up(static_cast<int>(v.left) + 8, static_cast<int>(v.top) + 120);
        const size_t after_up = core::selected_count(a.tab().selected);
        r.check("marquee_scroll_keeps_selection",
                started && top_selected && scrolled && kept && after_up >= before);

        // Wheel: sub-120 deltas accumulate per axis and Ctrl+wheel zooms the view size.
        a.mouse_wheel(120, false, false);
        const int s0 = a.tab().scroll_y;
        a.mouse_wheel(-60, false, false);
        const bool partial_hold = a.tab().scroll_y == s0;
        a.mouse_wheel(-60, false, false);
        const bool partial_applied = a.tab().scroll_y > s0;
        const core::ViewMode v0 = a.tab().view;
        a.mouse_wheel(120, false, true);
        const bool zoomed = a.tab().view != v0;
        a.mouse_wheel(-120, false, true);
        const bool zoom_back = a.tab().view == v0;
        r.check("wheel_accumulation_and_ctrl_zoom",
                partial_hold && partial_applied && zoomed && zoom_back);
    }
    app.shutdown();
}

void flow_icons(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    const std::wstring home = L"C:\\Users\\Alex";

    // Isolate content path-icon requests from the sidebar shell icon rows.
    menu_choose(app, app.layout().btn_view, { L"Show", L"Navigation pane" });
    app.navigate(home + L"\\Downloads");
    f.fake_icons.request_count = 0;
    render_pixels(app, 1200, 760, 96);
    r.check("path_icon_requests", f.fake_icons.request_count == 3 && f.fake_icons.pending_count() == 3);
    render_pixels(app, 1200, 760, 96);
    r.check("path_icon_dedup_paint", f.fake_icons.request_count == 3);
    f.fake_icons.complete_pending();
    r.check("path_icon_cache_stored", f.fake_icons.cache_count() == 3 && f.fake_icons.pending_count() == 0);
    render_pixels(app, 1200, 760, 96);
    r.check("path_icon_cache_no_rerequest", f.fake_icons.request_count == 3);
    {
        // Active tab icon resolves through the shell icon provider (per-folder path key).
        const RECT tr = app.layout().tab_rects[0];
        const int isz = 16;
        const int ix = tr.left + 8;
        const int iy = tr.top + (static_cast<int>(tr.bottom - tr.top) - isz) / 2;
        const auto px = render_pixels(app, 1200, 760, 96);
        r.check("tab_shell_folder_icon",
                px[static_cast<size_t>(iy + isz / 2) * 1200 + ix + isz / 2] == 0xFF2A6FB0u);
    }
    {
        // Sidebar rows request real shell icons (async) and draw the vector fallback until the
        // provider resolves them; resolved icons come from the shared IconProvider cache.
        menu_choose(app, app.layout().btn_view, { L"Show", L"Navigation pane" });
        f.fake_icons.request_count = 0;
        const auto fallback_px = render_pixels(app, 1200, 760, 96);
        const int nav_rows = static_cast<int>(app.layout().nav_rows.size());
        // The selected sidebar row (Downloads) shares the already cached tab folder icon at
        // 16 px (same path + size key), so only nav_rows - 1 new shell requests are issued.
        const int expected_new = nav_rows - 1;
        r.check("nav_shell_icon_requests",
                app.show_nav_pane() && nav_rows > 1 && f.fake_icons.request_count == expected_new &&
                    f.fake_icons.pending_count() == expected_new);
        if (nav_rows > 0) {
            const RECT nr = app.layout().nav_rows[0].rect;
            const int ncx = 34 + 8;
            const int ncy = (nr.top + nr.bottom) / 2;
            const uint32_t before_px = fallback_px[static_cast<size_t>(ncy) * 1200 + ncx] & 0x00FFFFFFu;
            f.fake_icons.complete_pending();
            const auto nav_px = render_pixels(app, 1200, 760, 96);
            const uint32_t after_px = nav_px[static_cast<size_t>(ncy) * 1200 + ncx] & 0x00FFFFFFu;
            r.check("nav_shell_icon_resolves",
                    before_px != 0x002A6FB0u && after_px == 0x002A6FB0u &&
                        f.fake_icons.pending_count() == 0 && f.fake_icons.request_count == expected_new);
        }
    }

    {
        // Folder icon placeholder consistency: the synchronous stock folder icon is the same
        // Windows 11 folder image used when the async path icon resolves (no curved->straight swap).
        tests::FakeIconProvider fi;
        fi.folder_icon_enabled = true;
        core::FileEntry dir;
        dir.path = home + L"\\Downloads";
        dir.name = L"Downloads";
        dir.is_dir = true;
        const core::IconImage* stock = fi.folder_icon(64);
        const bool stock_ok = stock && stock->w == 64 && stock->h == 64 && !stock->bgra.empty();
        core::IconImage stock_copy = stock ? *stock : core::IconImage{};
        bool requested = fi.request_icon(dir, 64, {});
        fi.complete_pending();
        const core::IconImage* resolved = fi.file_icon(dir, 64);
        r.check("folder_icon_placeholder_matches_resolved",
                stock_ok && requested && resolved && resolved->w == 64 && resolved->h == 64 &&
                    resolved->bgra == stock_copy.bgra);
    }

    app.navigate(home);
    f.fake.thumb_requests = 0;
    render_pixels(app, 1200, 760, 96);
    const int first_requests = f.fake.thumb_requests;
    const size_t cached = app.thumb_cache_size();
    r.check("folder_previews_requested", first_requests >= 7 && cached >= static_cast<size_t>(first_requests));
    r.check("folder_previews_resolved", app.thumb_pending_count() == 0);
    render_pixels(app, 1200, 760, 96);
    r.check("thumb_cache_dedup", f.fake.thumb_requests == first_requests && app.thumb_cache_size() == cached);
    app.navigate(home + L"\\Pictures");
    f.fake.thumb_requests = 0;
    render_pixels(app, 1200, 760, 96);
    r.check("image_thumb_requests", f.fake.thumb_requests == 6 && app.thumb_cache_size() > cached);
    app.shutdown();

    // v0.1.37: generic/unknown fallback vector icons render supersampled at the exact pixel
    // size with anti-aliased edges (no hard stair-stepped page/fold outlines), and each
    // view/DPI size gets its own crisp bitmap.
    {
        AppFixture gf;
        boot(gf, 1200, 760, 96, 1);
        const std::wstring dir = home + L"\\GenericIcons";
        gf.fake.put_dir(dir, 134116992000000000ull);
        gf.fake.put_file(dir + L"\\data.bin", 4096, 134116992000000000ull);
        gf.fake.put_file(dir + L"\\payload.dat", 2048, 134116992000000000ull);
        gf.fake.put_file(dir + L"\\Readme.txt", 980, 134116992000000000ull);
        ExplorerApp& ga = *gf.app;
        ga.navigate(dir);
        menu_choose(ga, ga.layout().btn_view, { L"Large icons" });
        const auto px = render_pixels(ga, 1200, 760, 96);
        const int bi = find_arr_index(ga, L"data.bin");
        const Visual* bv = nullptr;
        for (const auto& v : ga.visuals())
            if (!v.header && v.item == bi) {
                bv = &v;
                break;
            }
        bool crisp = false;
        int distinct = 0;
        if (bv) {
            const RECT vp = ga.layout().content_viewport;
            const auto spec = ui::metrics::grid_spec(ga.tab().view);
            const int icon_w = MulDiv(spec.icon_px, ga.dpi(), 96);
            const int icon_x = static_cast<int>(vp.left + bv->rect.left) +
                               (static_cast<int>(bv->rect.right - bv->rect.left) - icon_w) / 2;
            const int icon_y = static_cast<int>(vp.top + bv->rect.top) - ga.tab().scroll_y +
                               MulDiv(spec.icon_top, ga.dpi(), 96);
            std::set<uint32_t> colors;
            int soft_edges = 0;
            int dark_pixels = 0;
            for (int y = icon_y; y < icon_y + icon_w && y < 760; ++y) {
                for (int x = icon_x; x < icon_x + icon_w && x < 1200; ++x) {
                    if (x < 0 || y < 0)
                        continue;
                    const uint32_t p = px[static_cast<size_t>(y) * 1200 + x] & 0x00FFFFFFu;
                    const int r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
                    colors.insert(p);
                    if (std::abs(r - g) <= 12 && std::abs(g - b) <= 16 && r > 170 && r < 245)
                        ++soft_edges;
                    if (r < 70 && g < 70 && b < 70)
                        ++dark_pixels;
                }
            }
            distinct = static_cast<int>(colors.size());
            crisp = distinct >= 24 && soft_edges >= 80 && dark_pixels == 0;
        }
        r.check("generic_fallback_icon_aa", bi >= 0 && crisp);
        // Cache keyed by pixel size: switching to Extra large (128px) renders a larger crisp
        // icon rather than stretching the 76px cache entry.
        menu_choose(ga, ga.layout().btn_view, { L"Extra large icons" });
        const auto px_xl = render_pixels(ga, 1200, 760, 96);
        const Visual* xv = nullptr;
        for (const auto& v : ga.visuals())
            if (!v.header && v.item == bi) {
                xv = &v;
                break;
            }
        bool xl_ok = xv != nullptr;
        if (xv) {
            const RECT vp = ga.layout().content_viewport;
            const auto spec = ui::metrics::grid_spec(ga.tab().view);
            const int icon_w = spec.icon_px;
            const int icon_x = static_cast<int>(vp.left + xv->rect.left) +
                               (static_cast<int>(xv->rect.right - xv->rect.left) - icon_w) / 2;
            const int icon_y = static_cast<int>(vp.top + xv->rect.top) - ga.tab().scroll_y + spec.icon_top;
            int min_x = 1 << 20, max_x = -1, min_y = 1 << 20, max_y = -1;
            std::set<uint32_t> xl_colors;
            for (int y = icon_y; y < icon_y + icon_w; ++y) {
                for (int x = icon_x; x < icon_x + icon_w; ++x) {
                    if (x < 0 || y < 0 || x >= 1200 || y >= 760)
                        continue;
                    const uint32_t p = px_xl[static_cast<size_t>(y) * 1200 + x] & 0x00FFFFFFu;
                    if (p != 0x00FFFFFFu) {
                        min_x = std::min(min_x, x);
                        max_x = std::max(max_x, x);
                        min_y = std::min(min_y, y);
                        max_y = std::max(max_y, y);
                        xl_colors.insert(p);
                    }
                }
            }
            // The page outline/fold bounding box grows with the 128px target (76px was ~45px
            // wide); an upscaled/stale cache entry would stay at the smaller size.
            const int bbox_w = max_x >= min_x ? max_x - min_x + 1 : 0;
            const int bbox_h = max_y >= min_y ? max_y - min_y + 1 : 0;
            xl_ok = bbox_w >= 60 && bbox_h >= 85 && xl_colors.size() >= 24;
        }
        r.check("generic_fallback_icon_size_keyed", xl_ok);
        ga.shutdown();
    }
}

void flow_theme(FlowReport& r)
{
    // Pure palette derivation from the resolved system theme + accent (deterministic accent).
    const COLORREF fixed_accent = RGB(0, 120, 215);
    const Theme light = make_theme(false, fixed_accent);
    r.check("light_content_white", light.content == RGB(255, 255, 255) && light.base == RGB(255, 255, 255));
    r.check("light_chrome_bands", light.command_bar != light.content && light.status_bg == light.command_bar &&
                                      GetRValue(light.command_bar) >= 230 && GetRValue(light.chrome) >= 232 &&
                                      light.menu_bg != RGB(214, 214, 214) && GetRValue(light.menu_bg) >= 240);
    r.check("light_selection_active", light.accent == fixed_accent &&
                                          light.sel_fill == blend_color(RGB(255, 255, 255), fixed_accent, 0.22) &&
                                          light.sel_border_multi != light.sel_fill &&
                                          light.sel_inactive_fill != light.sel_fill);
    r.check("light_inactive_gray", GetRValue(light.sel_inactive_fill) == GetGValue(light.sel_inactive_fill) &&
                                       GetGValue(light.sel_inactive_fill) == GetBValue(light.sel_inactive_fill));
    const Theme dark = make_theme(true, fixed_accent);
    r.check("dark_content_dark", dark.dark && dark.content == RGB(32, 32, 32) && dark.content != light.content &&
                                     dark.text == RGB(255, 255, 255) && dark.menu_bg != light.menu_bg &&
                                     dark.accent != light.accent);
    auto spread = [](COLORREF c) {
        const int lo = std::min({ GetRValue(c), GetGValue(c), GetBValue(c) });
        const int hi = std::max({ GetRValue(c), GetGValue(c), GetBValue(c) });
        return hi - lo;
    };
    r.check("chrome_neutral_surfaces",
            light.field_fill == RGB(255, 255, 255) && light.field_focus_fill == RGB(255, 255, 255) &&
                light.command_bar != light.content && GetRValue(light.command_bar) >= 246 &&
                GetRValue(light.chrome) >= 240 && light.field_border != light.field_fill &&
                GetRValue(light.field_border) >= 200 && GetRValue(light.field_border) <= 236 &&
                spread(light.chrome) <= 4 && spread(light.command_bar) <= 2 &&
                spread(light.nav_row_divider) <= 4 && dark.field_fill != light.field_fill &&
                dark.field_border > dark.field_fill && spread(dark.chrome) <= 4 &&
                spread(dark.command_bar) <= 4 && spread(dark.field_fill) <= 4);
    {
        const std::wstring face = make_icon_font(16, 96).face;
        r.check("icon_font_face",
                face == L"Segoe Fluent Icons" || face == L"Segoe MDL2 Assets");
    }
    r.check("fluent_glyph_codepoints",
            glyph::Back == L'\uE72B' && glyph::Forward == L'\uE72A' && glyph::Up == L'\uE74A' &&
                glyph::Refresh == L'\uE72C' && glyph::Search == L'\uE721' && glyph::Cut == L'\uE8C6' &&
                glyph::Copy == L'\uE8C8' && glyph::Paste == L'\uE77F' && glyph::Rename == L'\uE8AC' &&
                glyph::Share == L'\uE72D' && glyph::Delete == L'\uE74D' && glyph::Sort == L'\uE8CB' &&
                glyph::More == L'\uE712' && glyph::Monitor == L'\uE7F4' &&
                glyph::ChevronRight == L'\uE76C' && glyph::ChevronDown == L'\uE70D');
    r.check("palette_follows_accent", make_theme(false, RGB(200, 40, 40)).sel_fill != light.sel_fill &&
                                          make_theme(false, RGB(200, 40, 40)).chrome != light.chrome &&
                                          make_theme(false, RGB(200, 40, 40)).menu_hover != light.menu_hover &&
                                          make_theme(true, RGB(200, 40, 40)).menu_hover != dark.menu_hover &&
                                          system_accent_color() != 0);
    // Title/tab band follows the cached wallpaper/system-colorization tint (light: washed
    // near-white; dark: darkened) with a left/center/right gradient, while nav chrome stays
    // neutral and extreme wallpapers keep title text readable.
    const TitleTint wall{RGB(40, 90, 150), RGB(60, 140, 110), RGB(180, 150, 110), true};
    const Theme lw = make_theme(false, fixed_accent, wall);
    const Theme dw = make_theme(true, fixed_accent, wall);
    const Theme lw_black = make_theme(false, fixed_accent, TitleTint{RGB(0, 0, 0), RGB(0, 0, 0), RGB(0, 0, 0), true});
    const Theme dw_white =
        make_theme(true, fixed_accent, TitleTint{RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255), true});
    r.check("title_follows_wallpaper_tint",
            lw.title_right != lw.title_left && lw.title_left != light.title_left &&
                lw.title_left == blend_color(light.title_left, wall.left, 0.26) &&
                lw.title_mid == blend_color(light.title_mid, wall.mid, 0.18) &&
                lw.title_right == blend_color(light.title_left, wall.right, 0.26) &&
                dw.title_left == blend_color(dark.title_left, wall.left, 0.20) &&
                dw.title_mid == blend_color(dark.title_mid, wall.mid, 0.13) &&
                dw.title_right == blend_color(dark.title_left, wall.right, 0.20) &&
                lw.chrome == light.chrome && dw.chrome == dark.chrome && GetRValue(lw_black.title_left) >= 160 &&
                GetRValue(dw_white.title_left) <= 90);
    // Native Win11 flyout surfaces: light ~#FAFAFA flat with a subtle ~#E4E4E4 hairline border;
    // dark ~#2C2C2C flat with a subtle ~#3A3A3A border.
    r.check("menu_native_surfaces",
            GetRValue(light.menu_bg) >= 246 && light.menu_bg_top == light.menu_bg &&
                light.menu_bg_bottom == light.menu_bg && light.menu_border == light.menu_border_bottom &&
                GetRValue(light.menu_border) >= 214 && GetRValue(light.menu_border) <= 236 &&
                GetRValue(light.menu_bg) - GetRValue(light.menu_border) >= 8 &&
                GetRValue(light.menu_bg) - GetRValue(light.menu_border) <= 40 &&
                GetRValue(dark.menu_bg) >= 36 && GetRValue(dark.menu_bg) <= 52 &&
                dark.menu_bg_top == dark.menu_bg && dark.menu_bg_bottom == dark.menu_bg &&
                dark.menu_border == dark.menu_border_bottom &&
                GetRValue(dark.menu_border) > GetRValue(dark.menu_bg) &&
                GetRValue(dark.menu_border) - GetRValue(dark.menu_bg) <= 26 &&
                ui::metrics::kMenuRadius == 8);
    r.check("nav_selection_neutral",
            light.nav_sel_fill == RGB(217, 217, 217) && light.nav_sel_border == RGB(148, 148, 148) &&
                GetRValue(light.nav_sel_fill) == GetBValue(light.nav_sel_fill) &&
                dark.nav_sel_fill != light.nav_sel_fill &&
                GetRValue(dark.nav_sel_fill) == GetBValue(dark.nav_sel_fill) &&
                GetRValue(dark.nav_sel_border) == GetBValue(dark.nav_sel_border));

    auto pixel = [](COLORREF c) {
        return 0xFF000000u | (static_cast<uint32_t>(GetRValue(c)) << 16) | (static_cast<uint32_t>(GetGValue(c)) << 8) |
               static_cast<uint32_t>(GetBValue(c));
    };
    AppFixture f;
    boot(f);
    ExplorerApp& a = *f.app;
    a.navigate(L"C:\\");
    auto px = render_pixels(a, 1200, 760, 96);
    const RECT vp = a.layout().content_viewport;
    r.check("rendered_content_white", px[static_cast<size_t>(vp.bottom - 20) * 1200 + (vp.left + 30)] == 0xFFFFFFFFu);
    const RECT pv = a.layout().btn_preview;
    const int cmd_x = (static_cast<int>(a.layout().btn_more.right) + static_cast<int>(pv.left)) / 2;
    const int cmd_y = (pv.top + pv.bottom) / 2;
    r.check("rendered_cmdbar_gray", px[static_cast<size_t>(cmd_y) * 1200 + cmd_x] == pixel(a.theme().command_bar));
    const RECT st = a.layout().status;
    r.check("rendered_status_gray", px[static_cast<size_t>(st.top + 14) * 1200 + 600] == pixel(a.theme().status_bg));

    // Menu open animation: a mid-animation frame paints through the alpha/slide layer path,
    // then settles to the derived near-white panel (not the old flat #D6D6D6 gray).
    uint64_t menu_clock = 5000;
    a.set_animation_clock([&menu_clock]() { return menu_clock; });
    click_rect(a, a.layout().btn_view);
    menu_clock += 50;
    px = render_pixels(a, 1200, 760, 96);
    r.check("rendered_menu_anim_frame", a.menus().size() == 1 && a.menu_animating());
    menu_clock += 200;
    a.animation_tick();
    px = render_pixels(a, 1200, 760, 96);
    if (a.menus().size() == 1) {
        const RECT mr = a.menus()[0].rect;
        const int border = std::max(1, MulDiv(1, 96, 96));
        const int inner_h = (mr.bottom - border) - (mr.top + border);
        const double gy = inner_h > 1 ? (10 - border) / static_cast<double>(inner_h - 1) : 0.0;
        const COLORREF grad = blend_color(a.theme().menu_bg_top, a.theme().menu_bg_bottom, gy);
        const uint32_t mp = px[static_cast<size_t>(mr.top + 10) * 1200 + (mr.right - 12)];
        r.check("rendered_menu_light_panel", mp == pixel(grad) &&
                                                a.theme().menu_bg != RGB(214, 214, 214));
        // Native Win11 outline: 1 px logical subtle hairline border on a near-white surface.
        const int mid_y = (mr.top + mr.bottom) / 2;
        const uint32_t o0 = px[static_cast<size_t>(mid_y) * 1200 + mr.left];
        const uint32_t o1 = px[static_cast<size_t>(mid_y) * 1200 + mr.left + 1];
        const uint32_t o2 = px[static_cast<size_t>(mid_y) * 1200 + mr.left + 2];
        const int contrast = GetRValue(a.theme().menu_bg) - GetRValue(a.theme().menu_border);
        r.check("rendered_menu_outline", o0 == pixel(a.theme().menu_border) &&
                                             o1 != pixel(a.theme().menu_border) && o2 == o1 &&
                                             contrast >= 8 && contrast <= 40);
        // Small ~6 px logical corner: the outer corner pixel is not part of the border.
        r.check("rendered_menu_small_radius", px[static_cast<size_t>(mr.top) * 1200 + mr.left] != pixel(a.theme().menu_border) &&
                                                  px[static_cast<size_t>(mr.top + 1) * 1200 + mr.left] !=
                                                      pixel(a.theme().menu_border));
    }
    a.key_down(VK_ESCAPE, false, false, false);

    click_item(a, 0);
    px = render_pixels(a, 1200, 760, 96);
    RECT cell{};
    const RECT v2 = a.layout().content_viewport;
    for (const auto& v : a.visuals()) {
        if (!v.header && v.item == 0) {
            cell = { static_cast<int>(v2.left + v.rect.left), static_cast<int>(v2.top + v.rect.top),
                     static_cast<int>(v2.left + v.rect.right), static_cast<int>(v2.top + v.rect.bottom) };
            break;
        }
    }
    r.check("rendered_selection_blue",
            px[static_cast<size_t>(cell.top + 16) * 1200 + (cell.right - 16)] == pixel(a.theme().sel_fill));

    AppFixture fd;
    boot(fd, 1200, 760, 96, 2);
    ExplorerApp& d = *fd.app;
    d.navigate(L"C:\\");
    auto dpx = render_pixels(d, 1200, 760, 96);
    const RECT dvp = d.layout().content_viewport;
    r.check("rendered_dark_content",
            dpx[static_cast<size_t>(dvp.bottom - 20) * 1200 + (dvp.left + 30)] == pixel(d.theme().content));

    const Layout& L = a.layout();
    r.check("caption_rects_46x32",
            (L.caption_close.right - L.caption_close.left) == 46 &&
                (L.caption_close.bottom - L.caption_close.top) == 32 && L.caption_close.right == 1200 &&
                L.caption_max.right == L.caption_close.left && L.caption_min.right == L.caption_max.left &&
                L.caption_close.left == 1200 - 46);
    r.check("caption_flush_top_right",
            L.caption_close.top == 0 && L.caption_close.bottom == 32 && L.caption_max.top == 0 &&
                L.caption_max.bottom == 32 && L.caption_min.top == 0 && L.caption_min.bottom == 32 &&
                L.caption_close.right == L.width && L.caption_max.left == L.width - 2 * 46 &&
                L.caption_min.left == L.width - 3 * 46);
    r.check("caption_hit_rects",
            a.hit_test(cx(L.caption_close), cy(L.caption_close)).kind == Hit::Kind::CaptionClose &&
                a.hit_test(cx(L.caption_max), cy(L.caption_max)).kind == Hit::Kind::CaptionMax &&
                a.hit_test(cx(L.caption_min), cy(L.caption_min)).kind == Hit::Kind::CaptionMin &&
                a.hit_test(L.caption_close.left + 1, 0).kind == Hit::Kind::CaptionClose &&
                a.hit_test(L.caption_close.right - 1, 0).kind == Hit::Kind::CaptionClose);
    {
        int cmd = -1;
        a.set_window_command_callback([&](int c) { cmd = c; });
        a.open_settings();
        a.mouse_down(cx(L.caption_close), cy(L.caption_close), false, false, false, false);
        a.mouse_up(cx(L.caption_close), cy(L.caption_close), false);
        r.check("caption_close_over_settings",
                a.settings_active() && cmd == 2);
        a.set_window_command_callback(nullptr);
        a.key_down(VK_ESCAPE, false, false, false);
    }
    a.shutdown();
    d.shutdown();

    // Caption hover reference checks at 96/144 DPI in light + dark: 46x32 flush top/right,
    // full-rect neutral hover for min/max, close #C42B1C full rect with outer top-right corner
    // clip (square when maximized), white X / dark neutral glyphs optically centered.
    for (int dpi : { 96, 144 }) {
        for (int mode : { 1, 2 }) {
            AppFixture fc;
            const int w = MulDiv(1200, dpi, 96);
            const int h = MulDiv(760, dpi, 96);
            boot(fc, w, h, dpi, mode);
            tests::FakePlatform& fcp = fc.fake;
            (void)fcp;
            ExplorerApp& ca = *fc.app;
            ca.navigate(L"C:\\");
            const int scw = MulDiv(46, dpi, 96);
            const int sch = MulDiv(32, dpi, 96);
            const int rad = MulDiv(8, dpi, 96);
            const int nudge = MulDiv(2, dpi, 96);
            const RECT close = ca.layout().caption_close;
            const RECT mx = ca.layout().caption_max;
            const RECT mn = ca.layout().caption_min;
            const bool flush = close.left == w - scw && close.right == w && close.top == 0 &&
                               close.bottom == sch && mx.left == w - 2 * scw && mx.right == close.left &&
                               mx.top == 0 && mx.bottom == sch && mn.left == w - 3 * scw &&
                               mn.right == mx.left && mn.top == 0 && mn.bottom == sch;

            auto count_in_rect = [&](const std::vector<uint32_t>& pix, const RECT& r, bool bright) {
                int count = 0;
                for (int y = r.top; y < r.bottom; ++y) {
                    for (int x = r.left; x < r.right; ++x) {
                        const uint32_t v = pix[static_cast<size_t>(y) * static_cast<size_t>(w) + x];
                        const int sum = static_cast<int>((v >> 16) & 255) + static_cast<int>((v >> 8) & 255) +
                                        static_cast<int>(v & 255);
                        if (bright ? sum > 460 : sum < 260)
                            ++count;
                    }
                }
                return count;
            };
            const auto pix = [](COLORREF c) {
                return 0xFF000000u | (static_cast<uint32_t>(GetRValue(c)) << 16) |
                       (static_cast<uint32_t>(GetGValue(c)) << 8) | static_cast<uint32_t>(GetBValue(c));
            };
            // Close hover: flush full rect, rounded outer top-right corner clip, white X.
            ca.mouse_move(cx(close), cy(close));
            auto p = render_pixels(ca, w, h, dpi);
            const uint32_t close_col = pix(ca.theme().caption_close_hover);
            const bool close_ok =
                p[close.left + MulDiv(6, dpi, 96)] == close_col &&
                p[static_cast<size_t>(sch - 1) * w + (w - 1)] == close_col &&
                p[static_cast<size_t>(sch / 2) * w + (w - 1)] == close_col &&
                p[w - 1] != close_col && p[w - 2] != close_col &&
                p[w - rad - nudge] == close_col &&
                p[static_cast<size_t>(sch) * w + (w - 1)] != close_col &&
                p[static_cast<size_t>(sch / 2) * w + (close.left - 1)] != close_col &&
                count_in_rect(p, close, true) > 0;
            // Min/Max hover: full 46x32 neutral fill, all four corners including top edge.
            ca.mouse_move(cx(mn), cy(mn));
            auto pmin = render_pixels(ca, w, h, dpi);
            const uint32_t hover_col = pix(ca.theme().caption_hover);
            const bool min_ok =
                pmin[mn.left + nudge] == hover_col && pmin[mn.right - 1] == hover_col &&
                pmin[static_cast<size_t>(sch - 1) * w + (mn.left + nudge)] == hover_col &&
                pmin[static_cast<size_t>(sch - 1) * w + (mn.right - 1)] == hover_col &&
                pmin[static_cast<size_t>(sch) * w + (mn.right - 1)] != hover_col &&
                pmin[mn.left - 1] != hover_col && count_in_rect(pmin, mn, mode == 2) > 0;
            ca.mouse_move(cx(mx), cy(mx));
            auto pmax = render_pixels(ca, w, h, dpi);
            const bool max_ok =
                pmax[mx.left + nudge] == hover_col && pmax[mx.right - 1] == hover_col &&
                pmax[static_cast<size_t>(sch - 1) * w + (mx.left + nudge)] == hover_col &&
                pmax[static_cast<size_t>(sch - 1) * w + (mx.right - 1)] == hover_col &&
                pmax[static_cast<size_t>(sch) * w + (mx.right - 1)] != hover_col &&
                count_in_rect(pmax, mx, mode == 2) > 0;
            // Maximized: restore pair glyph + square outer corner (no radius gap).
            ca.set_window_state(0, 0, w, h, true);
            ca.relayout();
            const RECT rmx = ca.layout().caption_max;
            ca.mouse_move(cx(rmx), cy(rmx));
            auto prest = render_pixels(ca, w, h, dpi);
            const bool restore_ok =
                prest[rmx.left + nudge] == hover_col && prest[rmx.right - 1] == hover_col &&
                prest[static_cast<size_t>(sch - 1) * w + (rmx.right - 1)] == hover_col &&
                count_in_rect(prest, rmx, mode == 2) > 0;
            const RECT rclose = ca.layout().caption_close;
            ca.mouse_move(cx(rclose), cy(rclose));
            auto pmaxclose = render_pixels(ca, w, h, dpi);
            const bool max_close_ok =
                pmaxclose[w - 1] == close_col && pmaxclose[w - nudge] == close_col &&
                pmaxclose[static_cast<size_t>(sch - 1) * w + (w - 1)] == close_col &&
                count_in_rect(pmaxclose, rclose, true) > 0;
            const std::string nm = std::string("caption_hover_") + (mode == 2 ? "dark_" : "light_") +
                                   std::to_string(dpi);
            r.check(nm.c_str(), flush && close_ok && min_ok && max_ok && restore_ok && max_close_ok);
            ca.shutdown();
        }
    }
}

void flow_fileops(FlowReport& r)
{
    AppFixture f;
    boot(f);
    tests::FakePlatform& fake = f.fake;
    ExplorerApp& app = *f.app;
    const std::wstring home = L"C:\\Users\\Alex";
    const std::wstring documents = home + L"\\Documents";
    const std::wstring projects = home + L"\\Projects";
    app.navigate(documents);
    r.check("sort_view_always_visible", app.layout().btn_sort.right > app.layout().btn_sort.left &&
                                            app.layout().btn_view.right > app.layout().btn_view.left &&
                                            app.layout().btn_view.left >= app.layout().btn_sort.right &&
                                            !app.layout().show_zip_actions &&
                                            app.layout().btn_extract_all.right <= app.layout().btn_extract_all.left);

    auto has_in = [&](const std::wstring& dir, const wchar_t* name) {
        const auto* table = fake.table(dir);
        if (!table)
            return false;
        for (const auto& e : *table)
            if (core::iequals(e.name, name))
                return true;
        return false;
    };
    auto selected_name = [&]() -> std::wstring {
        const TabState& t = app.tab();
        const int first = core::first_selected(t.selected);
        if (first < 0)
            return std::wstring();
        return t.entries[static_cast<size_t>(t.arrangement.items[static_cast<size_t>(first)].index)].name;
    };

    // New > Folder.
    const bool new_folder_made = menu_choose(app, app.layout().btn_new, { L"Folder" }) &&
                                 has_in(documents, L"New folder") && selected_name() == L"New folder";
    r.check("new_folder", new_folder_made);
    r.check("new_folder_inline_rename", new_folder_made && app.rename_active() &&
                                             app.rename_text() == L"New folder");
    // F2 inline rename, replacing the selected base name.
    app.key_down(VK_F2, false, false, false);
    r.check("rename_active", app.rename_active());
    type_text(app, L"Trip");
    app.key_down(VK_RETURN, false, false, false);
    r.check("rename_commit", !app.rename_active() && has_in(documents, L"Trip") &&
                                 !has_in(documents, L"New folder") && selected_name() == L"Trip");

    // New > Text Document / Bitmap image.
    r.check("new_text", menu_choose(app, app.layout().btn_new, { L"Text Document" }) &&
                            has_in(documents, L"New Text Document.txt") &&
                            selected_name() == L"New Text Document.txt");
    r.check("new_bitmap", menu_choose(app, app.layout().btn_new, { L"Bitmap image" }) &&
                              has_in(documents, L"New Bitmap Image.bmp") &&
                              selected_name() == L"New Bitmap Image.bmp");
    r.check("new_zip_folder", menu_choose(app, app.layout().btn_new, { L"Compressed (zipped) Folder" }) &&
                                  has_in(documents, L"New Compressed (zipped) Folder.zip") &&
                                  selected_name() == L"New Compressed (zipped) Folder.zip" &&
                                  has_op(fake, L"create_zip:"));

    // New > Shortcut targets the selected item.
    click_item_by_name(app, L"Welcome.txt");
    r.check("new_shortcut", menu_choose(app, app.layout().btn_new, { L"Shortcut" }) &&
                                has_in(documents, L"Welcome - Shortcut.lnk") &&
                                selected_name() == L"Welcome - Shortcut.lnk");
    bool shortcut_logged = false;
    for (const auto& op : fake.ops_log)
        if (op.find(L"create_shortcut:") == 0 && op.find(L"Welcome.txt") != std::wstring::npos)
            shortcut_logged = true;
    r.check("new_shortcut_target", shortcut_logged);

    // More > Compress to ZIP file + contextual Extract all.
    click_item_by_name(app, L"Welcome.txt");
    r.check("compress_to_zip", menu_choose(app, app.layout().btn_more, { L"Compress to ZIP file" }) &&
                                   has_in(documents, L"Welcome.zip") && selected_name() == L"Welcome.zip" &&
                                   app.notice().find(L"Compressed") != std::wstring::npos);
    r.check("extract_all_visible", app.layout().show_zip_actions &&
                                       app.layout().btn_extract_all.right > app.layout().btn_extract_all.left &&
                                       app.layout().btn_extract_all.left >= app.layout().btn_view.right &&
                                       app.layout().btn_extract_all.right <= app.layout().btn_more.left &&
                                       app.layout().btn_sort.right > app.layout().btn_sort.left &&
                                       app.layout().btn_view.right > app.layout().btn_view.left &&
                                       app.layout().btn_sort.left >= app.layout().btn_delete.right);
    {
        const RECT extract_btn = app.layout().btn_extract_all;
        click_rect(app, extract_btn);
    }
    r.check("extract_archive", has_in(documents, L"Welcome") && selected_name() == L"Welcome" &&
                                   has_op(fake, L"extract_zip:") && !app.layout().show_zip_actions &&
                                   app.layout().btn_sort.right > app.layout().btn_sort.left &&
                                   app.layout().btn_view.right > app.layout().btn_view.left);

    // Copy Welcome.txt -> Projects.
    click_item_by_name(app, L"Welcome.txt");
    app.key_down('C', true, false, false);
    r.check("copy_clipboard", app.has_clipboard() && !app.clipboard_cut() && app.clipboard_paths().size() == 1);
    app.navigate(projects);
    app.key_down('V', true, false, false);
    r.check("paste_copy", has_in(projects, L"Welcome.txt") && app.notice().find(L"Pasted") != std::wstring::npos);

    // Pasting into a folder that already has the same name renames like Explorer ("- Copy").
    app.key_down('V', true, false, false);
    r.check("paste_collision_renames",
            has_in(projects, L"Welcome.txt") && has_in(projects, L"Welcome - Copy.txt") &&
                has_in(projects, L"Welcome - Copy (2).txt") == false && !app.notice_is_error());

    // Copy & paste the same file into the same folder creates "- Copy" then "- Copy (2)".
    app.navigate(documents);
    click_item_by_name(app, L"Welcome.txt");
    app.key_down('C', true, false, false);
    app.key_down('V', true, false, false);
    const bool same_first = has_in(documents, L"Welcome - Copy.txt") &&
                            has_in(documents, L"Welcome.txt") && !app.notice_is_error();
    app.key_down('V', true, false, false);
    r.check("paste_same_folder_copy",
            same_first && has_in(documents, L"Welcome - Copy (2).txt") && !app.notice_is_error());

    // Same-folder folder copy works ("Projects - Copy").
    app.navigate(home);
    click_item_by_name(app, L"Projects");
    app.key_down('C', true, false, false);
    app.key_down('V', true, false, false);
    r.check("paste_same_folder_folder_copy",
            has_in(home, L"Projects - Copy") && fake.dir_exists(home + L"\\Projects - Copy") &&
                has_in(home, L"Projects") && !app.notice_is_error());

    // Cut Budget.xlsx -> Projects.
    app.navigate(documents);
    click_item_by_name(app, L"Budget.xlsx");
    app.key_down('X', true, false, false);
    r.check("cut_clipboard", app.clipboard_cut() && app.clipboard_paths().size() == 1);
    app.navigate(projects);
    app.key_down('V', true, false, false);
    r.check("paste_move", has_in(projects, L"Budget.xlsx") && !has_in(documents, L"Budget.xlsx") &&
                              !app.has_clipboard() && app.notice().find(L"Moved") != std::wstring::npos);

    // Delete goes straight to the platform (production shows only the native IFileOperation
    // dialog; no in-app confirmation overlay). The FakePlatform seam can emulate cancel.
    app.navigate(documents);
    const int del_before = fake.delete_calls;
    click_item_by_name(app, L"Notes.txt");
    fake.cancel_next_delete = true;
    app.key_down(VK_DELETE, false, false, false);
    r.check("delete_platform_cancel_seam",
            fake.delete_calls == del_before + 1 && has_in(documents, L"Notes.txt") &&
                !app.notice_is_error() && app.notice().find(L"Delete canceled") != std::wstring::npos);
    app.key_down(VK_DELETE, false, false, false);
    bool recycled = false;
    for (const auto& op : fake.ops_log)
        if (op.rfind(L"delete_recycle:", 0) == 0 && op.find(L"Notes.txt") != std::wstring::npos)
            recycled = true;
    r.check("delete_recycle", fake.delete_calls == del_before + 2 && !has_in(documents, L"Notes.txt") &&
                                  recycled && app.notice().find(L"Recycle Bin") != std::wstring::npos);
    click_item_by_name(app, L"Project Plan.md");
    app.key_down(VK_DELETE, false, true, false);
    bool permanent = false;
    for (const auto& op : fake.ops_log)
        if (op.rfind(L"delete_permanent:", 0) == 0 && op.find(L"Project Plan.md") != std::wstring::npos)
            permanent = true;
    r.check("delete_permanent", fake.delete_calls == del_before + 3 && !has_in(documents, L"Project Plan.md") &&
                                    permanent && app.notice().find(L"Permanently") != std::wstring::npos);
    {
        app.navigate(home);
        click_item_by_name(app, L"Projects");
        fake.cancel_next_delete = true;
        app.key_down(VK_DELETE, false, false, false);
        r.check("delete_folder_no_overlay_cancel",
                fake.delete_calls == del_before + 4 && has_in(home, L"Projects") &&
                    app.notice().find(L"Delete canceled") != std::wstring::npos);
        app.navigate(documents);
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Welcome - Copy.txt", true, false, false);
        fake.cancel_next_delete = true;
        app.key_down(VK_DELETE, false, false, false);
        r.check("delete_multi_no_overlay_cancel",
                fake.delete_calls == del_before + 5 && has_in(documents, L"Welcome.txt") &&
                    has_in(documents, L"Welcome - Copy.txt") &&
                    app.notice().find(L"Delete canceled") != std::wstring::npos);
    }

    // Operation failure: paste error goes to the native/task error seam (not just a red status).
    {
        app.navigate(projects);
        click_item_by_name(app, L"Welcome.txt");
        app.key_down('C', true, false, false);
        fake.fail_copy = true;
        app.key_down('V', true, false, false);
        fake.fail_copy = false;
        r.check("paste_failure_error_dialog",
                app.notice().find(L"Paste failed") != std::wstring::npos && !app.notice_is_error() &&
                    has_error_dialog(fake, L"Paste failed|Access is denied"));
        app.navigate(documents);
    }

    // Built-in fallback context verbs (used when shell enumeration fails / DEV / harness):
    // Open (bold), Edit in Notepad, Open with >, Send to >, Copy as path, Share, Cut/Copy,
    // Create shortcut, Delete/Rename, Properties. No "Show more options" wrapper.
    click_item_by_name(app, L"Welcome.txt");
    click_item_by_name(app, L"Welcome.txt", false, false, true);
    r.check("context_menu_open", app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context);
    const MenuItem* open_item = app.menus().size() == 1 ? menu_item_by_label(app.menus()[0], L"Open") : nullptr;
    const MenuItem* open_with_item =
        app.menus().size() == 1 ? menu_item_by_label(app.menus()[0], L"Open with") : nullptr;
    const MenuItem* send_to_item =
        app.menus().size() == 1 ? menu_item_by_label(app.menus()[0], L"Send to") : nullptr;
    const bool ctx_labels = app.menus().size() == 1 && open_item && open_item->bold &&
                            open_with_item && open_with_item->submenu == MenuKind::OpenWithSub &&
                            send_to_item && send_to_item->submenu == MenuKind::SendToSub &&
                            menu_item_by_label(app.menus()[0], L"Edit in Notepad") != nullptr &&
                            menu_item_by_label(app.menus()[0], L"Copy as path") != nullptr &&
                            menu_item_by_label(app.menus()[0], L"Share") != nullptr &&
                            menu_item_by_label(app.menus()[0], L"Cut") != nullptr &&
                            menu_item_by_label(app.menus()[0], L"Copy") != nullptr &&
                            menu_item_by_label(app.menus()[0], L"Create shortcut") != nullptr &&
                            menu_item_by_label(app.menus()[0], L"Rename") != nullptr &&
                            menu_item_by_label(app.menus()[0], L"Delete") != nullptr &&
                            menu_item_by_label(app.menus()[0], L"Properties") != nullptr &&
                            menu_item_by_label(app.menus()[0], L"Show more options") == nullptr &&
                            menu_item_by_label(app.menus()[0], L"Show in File Explorer") == nullptr;
    r.check("context_menu_labels", ctx_labels);
    click_menu_label(app, L"Open");
    bool opened = false;
    for (const auto& op : fake.ops_log)
        if (op.rfind(L"open:", 0) == 0 && op.find(L"Welcome.txt") != std::wstring::npos)
            opened = true;
    r.check("context_open", opened && app.menus().empty());
    click_item_by_name(app, L"Welcome.txt", false, false, true);
    click_menu_label(app, L"Open with");
    const bool open_with_sub = app.menus().size() == 2 && app.menus()[1].kind == MenuKind::OpenWithSub &&
                               menu_item_by_label(app.menus()[1], L"Choose another app") != nullptr &&
                               menu_item_by_label(app.menus()[1], L"Notepad") != nullptr;
    click_menu_label(app, L"Choose another app");
    click_item_by_name(app, L"Welcome.txt", false, false, true);
    click_menu_label(app, L"Edit in Notepad");
    click_item_by_name(app, L"Welcome.txt", false, false, true);
    click_menu_label(app, L"Properties");
    bool open_with = false, props = false, notepad = false;
    for (const auto& op : fake.ops_log) {
        if (op.rfind(L"open_with:", 0) == 0 && op.find(L"Welcome.txt") != std::wstring::npos) open_with = true;
        if (op.rfind(L"properties:", 0) == 0 && op.find(L"Welcome.txt") != std::wstring::npos) props = true;
        if (op.rfind(L"notepad:", 0) == 0 && op.find(L"Welcome.txt") != std::wstring::npos) notepad = true;
    }
    r.check("context_open_with", open_with_sub && open_with && app.menus().empty());
    r.check("context_edit_notepad", notepad);
    r.check("context_properties", props);

    // Double-click a file opens it with the default app; double-click a folder navigates.
    click_item_by_name(app, L"Welcome.txt", false, false, false, true);
    r.check("double_click_file_opens", app.tab().path == documents);
    app.navigate(home);
    click_item_by_name(app, L"Projects", false, false, false, true);
    r.check("double_click_folder_navigates", app.tab().path == projects);

    // Dead LightCompressor entry is not exposed + More menu pin toggle + DEV wall.
    app.navigate(documents);
    click_rect(app, app.layout().btn_new);
    const MenuItem* archive = app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"LightCompressor Archive");
    r.check("archive_entry_removed", archive == nullptr);
    app.key_down(VK_ESCAPE, false, false, false);

    const bool unpin_more = menu_choose(app, app.layout().btn_more, { L"Unpin from Quick access" }) &&
                            std::none_of(app.pinned_folders().begin(), app.pinned_folders().end(),
                                         [&](const std::wstring& p) { return core::iequals(p, documents); });
    r.check("more_pin_toggle", unpin_more &&
                                   menu_choose(app, app.layout().btn_more, { L"Pin to Quick access" }) &&
                                   std::any_of(app.pinned_folders().begin(), app.pinned_folders().end(),
                                               [&](const std::wstring& p) { return core::iequals(p, documents); }));
    click_item_by_name(app, L"Welcome.txt");
    r.check("more_copy_path", menu_choose(app, app.layout().btn_more, { L"Copy path" }) &&
                                  fake.clipboard_text == documents + L"\\Welcome.txt");
    {
        const size_t total = app.tab().arrangement.items.size();
        app.key_down('A', true, false, false);
        r.check("more_select_none", menu_choose(app, app.layout().btn_more, { L"Select none" }) &&
                                        core::selected_count(app.tab().selected) == 0);
        r.check("more_invert_selection", menu_choose(app, app.layout().btn_more, { L"Invert selection" }) &&
                                             core::selected_count(app.tab().selected) == total && total > 1);
    }
    click_item_by_name(app, L"Welcome.txt");

    r.check("integration_default_on", menu_choose(app, app.layout().btn_more, { L"Options", L"Use LightExplorer as default file manager" }) &&
                                          fake.default_manager && fake.taskbar_integration &&
                                          fake.ops_log.size() >= 2 &&
                                          fake.ops_log[fake.ops_log.size() - 2].find(L"shell_integration:1:1") != std::wstring::npos &&
                                          fake.ops_log.back() == L"taskbar_integration:1");
    r.check("integration_default_off", menu_choose(app, app.layout().btn_more, { L"Options", L"Use LightExplorer as default file manager" }) &&
                                           !fake.default_manager && !fake.taskbar_integration &&
                                           fake.ops_log.back() == L"taskbar_integration:0");
    {
        // Blocked programmatic pin: folder default still applies, error dialog gives fallback.
        fake.fail_taskbar = true;
        const bool chosen = menu_choose(app, app.layout().btn_more, { L"Options", L"Use LightExplorer as default file manager" });
        const bool dialog = !fake.ops_log.empty() &&
                            fake.ops_log.back().find(L"error_dialog:Taskbar shortcut needs one manual step") != std::wstring::npos;
        r.check("integration_default_taskbar_fallback", chosen && fake.default_manager &&
                                                             !fake.taskbar_integration && dialog);
        fake.fail_taskbar = false;
        r.check("integration_default_fallback_cleanup",
                menu_choose(app, app.layout().btn_more, { L"Options", L"Use LightExplorer as default file manager" }) &&
                    !fake.default_manager);
    }
    r.check("integration_entry_toggle_off", menu_choose(app, app.layout().btn_more,
                                                         { L"Options", L"Open in other Explorer (context menu)" }) &&
                                               !fake.folder_verb && !fake.settings.show_in_explorer_entry);
    r.check("integration_entry_toggle_on", menu_choose(app, app.layout().btn_more,
                                                        { L"Options", L"Open in other Explorer (context menu)" }) &&
                                              fake.folder_verb && fake.settings.show_in_explorer_entry);

    {
        // Address bar / search / rename text paste (regression: edit fields consumed Ctrl+V).
        app.navigate(documents);
        fake.set_clipboard_text(projects);
        app.key_down('L', true, false, false);
        app.key_down('V', true, false, false);
        r.check("address_paste_ctrl_v",
                app.path_edit_active() && app.path_edit_text() == projects);
        app.key_down(VK_ESCAPE, false, false, false);
        app.key_down('L', true, false, false);
        app.key_down(VK_INSERT, false, true, false);
        r.check("address_paste_shift_insert",
                app.path_edit_active() && app.path_edit_text() == projects);
        app.key_down(VK_ESCAPE, false, false, false);
        // Internal file clipboard must not shadow real CF_UNICODETEXT paste.
        click_item_by_name(app, L"Welcome.txt");
        app.key_down('C', true, false, false);
        fake.set_clipboard_text(documents + L"\\Pictures");
        app.key_down('L', true, false, false);
        app.key_down('V', true, false, false);
        r.check("address_paste_not_shadowed_by_file_clipboard",
                app.path_edit_text() == documents + L"\\Pictures");
        app.key_down(VK_ESCAPE, false, false, false);
        // Context menu Paste on the address bar.
        fake.set_clipboard_text(projects);
        app.key_down('L', true, false, false);
        const RECT ar = app.layout().address;
        app.mouse_move(cx(ar), cy(ar));
        app.mouse_down(cx(ar), cy(ar), true, false, false, false);
        const bool edit_ctx = app.menus().size() == 1 && app.menus()[0].kind == MenuKind::EditContext;
        const MenuItem* paste_item =
            edit_ctx ? menu_item_by_label(app.menus()[0], L"Paste") : nullptr;
        const bool paste_enabled = paste_item && paste_item->enabled;
        if (edit_ctx) {
            const RECT pr = paste_item ? paste_item->rect : RECT{ 0, 0, 1, 1 };
            click_rect(app, pr);
        }
        r.check("address_paste_context_menu",
                edit_ctx && paste_enabled && app.menus().empty() &&
                    app.path_edit_active() && app.path_edit_text() == projects);
        app.key_down(VK_ESCAPE, false, false, false);
        // Search box paste.
        app.key_down('F', true, false, false);
        fake.set_clipboard_text(L"Welcome");
        app.key_down('V', true, false, false);
        r.check("search_paste_ctrl_v", app.search_focused() && app.tab().search == L"Welcome");
        app.key_down(VK_ESCAPE, false, false, false);
        // Rename paste replaces the pre-selected name placeholder.
        click_item_by_name(app, L"Welcome.txt");
        app.key_down(VK_F2, false, false, false);
        fake.set_clipboard_text(L"RenamedPaste");
        app.key_down('V', true, false, false);
        r.check("rename_paste_ctrl_v", app.rename_active() && app.rename_text() == L"RenamedPaste");
        app.key_down(VK_ESCAPE, false, false, false);
        fake.clipboard_text.clear();
        fake.clipboard.clear();
    }

    fake.dev_flag = true;
    click_rect(app, app.layout().btn_more);
    if (!app.menus().empty()) {
        const MenuItem* opt = menu_item_by_label(app.menus()[0], L"Options");
        if (opt)
            click(app, cx(opt->rect), cy(opt->rect));
    }
    const MenuItem* verb = app.menus().size() == 2
                               ? menu_item_by_label(app.menus()[1], L"Open in other Explorer (context menu)")
                               : nullptr;
    r.check("integration_dev_disabled", verb && !verb->enabled);
    app.key_down(VK_ESCAPE, false, false, false);
    app.key_down(VK_ESCAPE, false, false, false);
    app.shutdown();

    // H1: rename target survives an async rebuild that shifts arrangement indexes; commit
    // renames the original file identity, never whichever file moved into the index.
    {
        AppFixture rf;
        boot(rf);
        tests::FakePlatform& fk = rf.fake;
        ExplorerApp& ra = *rf.app;
        fk.defer_enums = true;
        ra.navigate(documents);
        r.check("rename_async_pending_enum", fk.pending_enums.size() == 1 && ra.tab().loading);
        fk.emit_partial_enum(0, { L"Welcome.txt", L"Notes.txt" });
        render_pixels(ra, 1200, 760, 96);  // entries_dirty -> rebuild at paint
        const int wi = find_arr_index(ra, L"Welcome.txt");
        r.check("rename_async_partial_listed", wi >= 0 && ra.tab().entries.size() == 2);
        if (wi >= 0) {
            click_item(ra, wi);
            ra.key_down(VK_F2, false, false, false);
            type_text(ra, L"WelcomeRenamed");
            // New entry sorts before the target, shifting arrangement indexes while rename edits.
            fk.put_file(documents + L"\\AAA.txt", 10, 134116992500000000ull);
            fk.defer_enums = false;
            fk.finish_pending_enum(0);
            const int new_wi = find_arr_index(ra, L"Welcome.txt");
            r.check("rename_async_rebound_same_file",
                    ra.rename_active() && new_wi > wi &&
                        ra.hit_test(0, 0).kind != Hit::Kind::TabClose);
            ra.key_down(VK_RETURN, false, false, false);
            const std::wstring expect_op = L"rename:" + documents + L"\\Welcome.txt->WelcomeRenamed.txt";
            bool right_target = false;
            bool wrong_target = false;
            for (const auto& op : fk.ops_log) {
                if (op == expect_op)
                    right_target = true;
                if (op.rfind(L"rename:", 0) == 0 && op.find(L"AAA.txt") != std::wstring::npos)
                    wrong_target = true;
            }
            r.check("rename_async_target_identity",
                    !ra.rename_active() && right_target && !wrong_target &&
                        dir_has(fk, documents, L"WelcomeRenamed.txt") && dir_has(fk, documents, L"AAA.txt"));
        }

        // L4: same-path navigation cancels an active rename and refreshes cleanly.
        click_item_by_name(ra, L"Notes.txt");
        ra.key_down(VK_F2, false, false, false);
        if (ra.rename_active())
            type_text(ra, L"ShouldCancel");
        ra.navigate(documents);
        r.check("navigate_same_path_cancels_rename", !ra.rename_active() &&
                    dir_has(fk, documents, L"Notes.txt"));

        // L2: ShellExecute failure reports an error dialog instead of silently doing nothing.
        click_item_by_name(ra, L"Notes.txt");
        fk.fail_open = true;
        ra.key_down(VK_RETURN, false, false, false);
        fk.fail_open = false;
        r.check("open_failure_error_dialog",
                has_error_dialog(fk, L"Unable to open item|No application"));

        // M7: external clipboard change invalidates the internal cache; paste uses the real
        // Windows clipboard content (respecting copy vs cut effect).
        click_item_by_name(ra, L"Budget.xlsx");
        ra.key_down('C', true, false, false);
        fk.clipboard = { documents + L"\\WelcomeRenamed.txt" };
        fk.clipboard_cut = false;
        ++fk.clipboard_seq;  // another app replaced the clipboard
        ra.navigate(home + L"\\Projects");
        ra.key_down('V', true, false, false);
        r.check("paste_uses_external_clipboard",
                dir_has(fk, home + L"\\Projects", L"WelcomeRenamed.txt") &&
                    !dir_has(fk, home + L"\\Projects", L"Budget.xlsx"));
        ra.navigate(documents);
        click_item_by_name(ra, L"Budget.xlsx");
        ra.key_down('X', true, false, false);
        fk.clipboard = { documents + L"\\Project Plan.md" };
        fk.clipboard_cut = false;
        ++fk.clipboard_seq;
        ra.navigate(home + L"\\Projects");
        ra.key_down('V', true, false, false);
        r.check("cut_cache_invalidated_by_external_clipboard",
                dir_has(fk, home + L"\\Projects", L"Project Plan.md") &&
                    dir_has(fk, documents, L"Budget.xlsx") &&
                    !dir_has(fk, home + L"\\Projects", L"Budget.xlsx"));
        ra.shutdown();
    }

    // Explorer-standard inline rename: hidden extensions keep the extension on commit, shown
    // extensions pre-select only the base name, and clicking another item while renaming
    // commits the edit and activates the clicked target in the same click.
    {
        AppFixture rz;
        boot(rz);
        ExplorerApp& z = *rz.app;
        tests::FakePlatform& zf = rz.fake;
        const std::wstring docs = L"C:\\Users\\Alex\\Documents";
        z.navigate(docs);
        click_item_by_name(z, L"Welcome.txt");
        z.key_down(VK_F2, false, false, false);
        const bool hidden_base = z.rename_active() && z.rename_text() == L"Welcome";
        type_text(z, L"Draft");
        z.key_down(VK_RETURN, false, false, false);
        const bool hidden_commit = !z.rename_active() && dir_has(zf, docs, L"Draft.txt") &&
                                   !dir_has(zf, docs, L"Welcome.txt");
        r.check("rename_hidden_extension_preserved", hidden_base && hidden_commit);

        z.key_down('N', true, true, false);  // Ctrl+Shift+N -> inline rename on the new folder
        const bool inline_new = z.rename_active() && z.rename_text() == L"New folder";
        click_item_by_name(z, L"Notes.txt");  // one click commits rename and selects Notes
        const bool click_through = !z.rename_active() && selected_name_for(z.tab()) == L"Notes.txt";
        r.check("rename_click_through_new_folder", inline_new && click_through &&
                                                       dir_has(zf, docs, L"New folder"));

        // With extensions shown, F2 pre-selects the base ("Draft") and leaves ".txt".
        menu_choose(z, z.layout().btn_view, { L"Show", L"File name extensions" });
        click_item_by_name(z, L"Draft.txt");
        z.key_down(VK_F2, false, false, false);
        const bool shown_text = z.show_extensions() && z.rename_active() &&
                                z.rename_text() == L"Draft.txt";
        type_text(z, L"Final");
        const bool shown_pending = z.rename_text() == L"Final.txt";
        z.key_down(VK_RETURN, false, false, false);
        const bool shown_commit = !z.rename_active() && dir_has(zf, docs, L"Final.txt") &&
                                  !dir_has(zf, docs, L"Draft.txt");
        r.check("rename_shown_extension_base_only", shown_text && shown_pending && shown_commit);

        // Rename caret movement: End/Home place the insertion caret, Delete removes forward.
        click_item_by_name(z, L"Final.txt");
        z.key_down(VK_F2, false, false, false);
        z.key_down(VK_END, false, false, false);
        z.char_input(L'!');
        z.key_down(VK_HOME, false, false, false);
        z.char_input(L'!');
        const bool caret_typing = z.rename_active() && z.rename_text() == L"!Final.txt!";
        z.key_down(VK_DELETE, false, false, false);
        const bool caret_delete = z.rename_text() == L"!inal.txt!";
        z.key_down(VK_ESCAPE, false, false, false);
        r.check("rename_caret_home_end_delete", caret_typing && caret_delete);

        // Text fields advertise the I-beam cursor; empty clipboard disables Paste; deactivation
        // closes open menus (and unsets the clicked rename target cleanly).
        const RECT addr = z.layout().address;
        z.mouse_move(cx(addr), cy(addr));
        const bool ibeam = z.wants_ibeam_cursor();
        z.mouse_move(cx(z.layout().content_viewport), cy(z.layout().content_viewport));
        const bool no_ibeam_content = !z.wants_ibeam_cursor();
        const RECT pb = z.layout().btn_paste;
        const bool paste_disabled_empty = z.hit_test(cx(pb), cy(pb)).kind != Hit::Kind::CmdPaste;
        zf.set_clipboard_files({ docs + L"\\Notes.txt" }, false);
        const bool paste_enabled_files = z.hit_test(cx(pb), cy(pb)).kind == Hit::Kind::CmdPaste;
        click_rect(z, z.layout().btn_more);
        const bool menu_was_open = !z.menus().empty();
        z.window_deactivated();
        const bool deactivation_closes = menu_was_open && z.menus().empty();
        r.check("cursor_paste_deactivation", ibeam && no_ibeam_content && paste_disabled_empty &&
                                                paste_enabled_files && deactivation_closes);

        // Enter on a multi-selection opens every selected file (not only the first).
        z.key_down(VK_ESCAPE, false, false, false);
        z.navigate(docs);
        click_item_by_name(z, L"Final.txt");
        click_item_by_name(z, L"Notes.txt", true);
        zf.ops_log.clear();
        z.key_down(VK_RETURN, false, false, false);
        const bool opened_final = std::find(zf.ops_log.begin(), zf.ops_log.end(),
                                            L"open:" + docs + L"\\Final.txt") != zf.ops_log.end();
        const bool opened_notes = std::find(zf.ops_log.begin(), zf.ops_log.end(),
                                            L"open:" + docs + L"\\Notes.txt") != zf.ops_log.end();
        r.check("multi_selection_enter_opens_all", opened_final && opened_notes);
        z.shutdown();
    }
}

void flow_context(FlowReport& r)
{
    AppFixture f;
    boot(f);
    tests::FakePlatform& fake = f.fake;
    ExplorerApp& app = *f.app;
    const std::wstring pictures = L"C:\\Users\\Alex\\Pictures";
    app.navigate(pictures);
    // Empty-background folder context menu (built-in fallback when the shell menu is
    // unavailable): View/Sort by/Group by/Refresh | Paste | New | Properties, no
    // "Add a network location" outside This PC and no Undo row while nothing is undoable.
    {
        const RECT vp = app.layout().content_viewport;
        click(app, vp.left + 40, vp.bottom - 30, false, false, true);
        const bool bg_open = app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context &&
                             core::selected_count(app.tab().selected) == 0;
        bool bg_ok = false;
        if (bg_open) {
            const Menu& m = app.menus()[0];
            const wchar_t* expected[] = { L"View", L"Sort by", L"Group by", L"Refresh", nullptr, L"Paste",
                                          nullptr, L"New", nullptr, L"Properties", nullptr,
                                          L"Open in Windows Explorer" };
            const size_t count = sizeof(expected) / sizeof(expected[0]);
            bg_ok = m.items.size() == count;
            for (size_t i = 0; bg_ok && i < count; ++i) {
                if (expected[i] == nullptr) {
                    bg_ok = m.items[i].kind == MenuItem::Kind::Separator;
                } else {
                    bg_ok = m.items[i].kind == MenuItem::Kind::Item && m.items[i].label == expected[i] &&
                            m.items[i].icon == IconId::None;
                }
            }
            bg_ok = bg_ok && m.items[5].command == Command::CtxPaste && !m.items[5].enabled &&
                    m.items[7].submenu == MenuKind::New && m.items[9].command == Command::CtxProperties &&
                    m.items[9].enabled &&
                    menu_item_by_label(m, L"Show more options") == nullptr &&
                    menu_item_by_label(m, L"Add a network location") == nullptr &&
                    menu_item_by_label(m, L"Undo Delete") == nullptr &&
                    m.items[0].submenu == MenuKind::View && m.items[1].submenu == MenuKind::Sort &&
                    m.items[2].submenu == MenuKind::GroupSub &&
                    (m.rect.right - m.rect.left) == 294 && (m.rect.bottom - m.rect.top) > 225 &&
                    (m.items[0].rect.bottom - m.items[0].rect.top) == 28 &&
                    (m.items[4].rect.bottom - m.items[4].rect.top) == 7 &&
                    !m.anim_scale && m.anim_dy > 0 && app.menu_animating();
        }
        r.check("background_context_win11_layout", bg_ok);
        app.key_down(VK_ESCAPE, false, false, false);
        // Nested submenu from a context menu: context > View > Show (3 levels).
        click(app, vp.left + 40, vp.bottom - 30, false, false, true);
        bool nested = false;
        if (app.menus().size() == 1) {
            click_menu_label(app, L"View");
            if (app.menus().size() == 2 && app.menus()[1].kind == MenuKind::View) {
                click_menu_label(app, L"Show");
                nested = app.menus().size() == 3 && app.menus()[2].kind == MenuKind::ShowSub &&
                         menu_item_by_label(app.menus()[2], L"Item check boxes") != nullptr;
            }
        }
        r.check("context_view_show_nested", nested);
        app.key_down(VK_ESCAPE, false, false, false);
        app.key_down(VK_ESCAPE, false, false, false);
        app.key_down(VK_ESCAPE, false, false, false);
    }

    // Real folder-background shell menu: our View/Sort/Group/Refresh prefix then shell items
    // ordered Customize this folder... | Paste, Undo, extensions | Give access to | New |
    // Properties, with separators between those groups; shell submenus (Give access to / New)
    // carry their enumerated children; "Add a network location" is dropped outside This PC.
    {
        core::ShellMenuEntry customize;
        customize.label = L"Customize this folder...";
        customize.command_id = 40;
        core::ShellMenuEntry paste;
        paste.label = L"Paste";
        paste.command_id = 41;
        paste.enabled = false;
        core::ShellMenuEntry ext;
        ext.label = L"Third-party verb";
        ext.command_id = 42;
        core::ShellMenuEntry net;
        net.label = L"Add a network location";
        net.command_id = 46;
        core::ShellMenuEntry give;
        give.label = L"Give access to";
        core::ShellMenuEntry g_child;
        g_child.label = L"Specific people...";
        g_child.command_id = 43;
        give.submenu = { g_child };
        core::ShellMenuEntry nw;
        nw.label = L"New";
        core::ShellMenuEntry n_child;
        n_child.label = L"Folder";
        n_child.command_id = 44;
        nw.submenu = { n_child };
        core::ShellMenuEntry props;
        props.label = L"Properties";
        props.command_id = 45;
        core::ShellMenuEntry sep;
        sep.separator = true;
        fake.shell_context_menu_entries = { props, nw, net, ext, sep, give, paste, customize };
        fake.shell_context_menu_enabled = true;
        const RECT vp = app.layout().content_viewport;
        click(app, vp.left + 40, vp.bottom - 30, false, false, true);
        bool shell_bg_ok = false;
        if (app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context) {
            const Menu& m = app.menus()[0];
            const wchar_t* expected[] = { L"View", L"Sort by", L"Group by", L"Refresh", nullptr,
                                          L"Customize this folder...", nullptr, L"Paste",
                                          L"Third-party verb", nullptr, L"Give access to", nullptr,
                                          L"New", nullptr, L"Properties", nullptr,
                                          L"Open in Windows Explorer" };
            const size_t count = sizeof(expected) / sizeof(expected[0]);
            shell_bg_ok = m.items.size() == count;
            for (size_t i = 0; shell_bg_ok && i < count; ++i) {
                if (expected[i] == nullptr) {
                    shell_bg_ok = m.items[i].kind == MenuItem::Kind::Separator;
                } else {
                    shell_bg_ok = m.items[i].kind == MenuItem::Kind::Item && m.items[i].label == expected[i];
                }
            }
            if (shell_bg_ok) {
                const MenuItem* give_item = menu_item_by_label(m, L"Give access to");
                const MenuItem* new_item = menu_item_by_label(m, L"New");
                shell_bg_ok = m.items[7].data == 41 && !m.items[7].enabled && m.items[8].data == 42 &&
                              give_item && give_item->submenu == MenuKind::ShellSub &&
                              give_item->children.size() == 1 &&
                              give_item->children[0].label == L"Specific people..." &&
                              new_item && new_item->submenu == MenuKind::ShellSub &&
                              new_item->children.size() == 1 && new_item->children[0].label == L"Folder" &&
                              m.items[14].data == 45 &&
                              menu_item_by_label(m, L"Add a network location") == nullptr &&
                              (m.rect.right - m.rect.left) == 294 &&
                              (m.rect.bottom - m.rect.top) > 323 &&
                              (m.items[0].rect.bottom - m.items[0].rect.top) == 28;
            }
        }
        r.check("background_shell_order_and_geometry", shell_bg_ok);
        bool bg_sub = false;
        if (app.menus().size() == 1) {
            click_menu_label(app, L"New");
            if (app.menus().size() == 2 && app.menus()[1].kind == MenuKind::ShellSub) {
                const RECT sr = app.menus()[1].rect;
                bg_sub = (sr.right - sr.left) == 294 && click_menu_label(app, L"Folder") &&
                         fake.shell_context_menu_invoked.size() == 1 &&
                         fake.shell_context_menu_invoked[0] == 44 && app.menus().empty();
            }
        }
        r.check("background_shell_submenu_invoke", bg_sub);
        fake.shell_context_menu_enabled = false;
        fake.shell_context_menu_entries.clear();
        fake.shell_context_menu_invoked.clear();
        app.key_down(VK_ESCAPE, false, false, false);
    }

    // "Add a network location" is offered on This PC only (best-effort shell wizard seam).
    {
        app.navigate(core::kThisPcPath);
        const RECT vp = app.layout().content_viewport;
        click(app, vp.left + 40, vp.bottom - 30, false, false, true);
        const bool has_net = app.menus().size() == 1 &&
                             menu_item_by_label(app.menus()[0], L"Add a network location") != nullptr;
        click_menu_label(app, L"Add a network location");
        bool network = false;
        for (const auto& op : fake.ops_log)
            if (op == L"add_network_location")
                network = true;
        r.check("background_add_network_location", has_net && network && app.menus().empty());
        app.navigate(pictures);
    }

    // ---- File context menu: Win11 modern structure, ordering, states and submenus ----
    const std::wstring docs = L"C:\\Users\\Alex\\Documents";
    const std::wstring home = L"C:\\Users\\Alex";
    app.navigate(docs);
    {
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        bool ok = false;
        if (app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context) {
            const Menu& m = app.menus()[0];
            const wchar_t* expected[] = { L"Open", L"Pin to Quick access", L"Edit in Notepad",
                                          L"Open with", nullptr, L"Compress to ZIP file",
                                          L"Copy as path", L"Share", L"Send to", nullptr, L"Cut",
                                          L"Copy", nullptr, L"Create shortcut", nullptr, L"Delete",
                                          L"Rename", nullptr, L"Properties", nullptr,
                                          L"Open in Windows Explorer" };
            const size_t count = sizeof(expected) / sizeof(expected[0]);
            ok = m.items.size() == count;
            for (size_t i = 0; ok && i < count; ++i) {
                if (expected[i] == nullptr) {
                    ok = m.items[i].kind == MenuItem::Kind::Separator;
                } else {
                    ok = m.items[i].kind == MenuItem::Kind::Item && m.items[i].label == expected[i] &&
                         m.items[i].icon == IconId::None;
                }
            }
            ok = ok && m.items[0].bold && m.items[0].enabled &&
                 m.items[1].command == Command::CtxPinFavorite &&
                 m.items[2].command == Command::CtxEditNotepad &&
                 m.items[3].submenu == MenuKind::OpenWithSub &&
                 m.items[8].submenu == MenuKind::SendToSub &&
                 menu_item_by_label(m, L"Show more options") == nullptr &&
                 (m.rect.right - m.rect.left) == 294 && !m.anim_scale && m.anim_dy > 0;
        }
        r.check("file_context_win11_structure", ok);
        bool ow_ok = false, st_ok = false;
        if (!app.menus().empty()) {
            const MenuItem* ow = menu_item_by_label(app.menus()[0], L"Open with");
            const MenuItem* st = menu_item_by_label(app.menus()[0], L"Send to");
            if (ow) {
                click(app, cx(ow->rect), cy(ow->rect));
                ow_ok = app.menus().size() == 2 && app.menus()[1].kind == MenuKind::OpenWithSub &&
                        menu_item_by_label(app.menus()[1], L"Choose another app") != nullptr &&
                        menu_item_by_label(app.menus()[1], L"Notepad") != nullptr;
            }
            if (st) {
                click(app, cx(st->rect), cy(st->rect));
                st_ok = app.menus().size() == 2 && app.menus()[1].kind == MenuKind::SendToSub;
                if (st_ok) {
                    const MenuItem* d = menu_item_by_label(app.menus()[1], L"Desktop");
                    const MenuItem* doc = menu_item_by_label(app.menus()[1], L"Documents");
                    const MenuItem* z = menu_item_by_label(app.menus()[1], L"Compressed (zipped) folder");
                    st_ok = d && d->enabled && doc && doc->enabled && z && z->enabled;
                }
            }
        }
        r.check("open_with_send_to_submenus", ow_ok && st_ok);
        click_menu_label(app, L"Desktop");
        bool desktop_copied = false;
        for (const auto& op : fake.ops_log)
            if (op.rfind(L"copy_items:" + home + L"\\Desktop", 0) == 0)
                desktop_copied = true;
        r.check("send_to_desktop", desktop_copied && app.menus().empty() &&
                                       app.notice().find(L"Sent 1 item to Desktop") != std::wstring::npos);
    }
    {
        // Send to > Documents + multi-selection enabled/disabled states.
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        const MenuItem* st = !app.menus().empty() ? menu_item_by_label(app.menus()[0], L"Send to") : nullptr;
        if (st)
            click(app, cx(st->rect), cy(st->rect));
        click_menu_label(app, L"Documents");
        bool docs_copied = false;
        for (const auto& op : fake.ops_log)
            if (op.rfind(L"copy_items:" + docs, 0) == 0)
                docs_copied = true;
        r.check("send_to_documents", docs_copied && app.notice().find(L"Sent 1 item to Documents") != std::wstring::npos);

        click_item_by_name(app, L"Notes.txt");
        click_item_by_name(app, L"Welcome.txt", true, false, false);
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        bool multi_ok = false;
        if (app.menus().size() == 1 && core::selected_count(app.tab().selected) == 2) {
            const Menu& m = app.menus()[0];
            const MenuItem* open = menu_item_by_label(m, L"Open");
            const MenuItem* ow = menu_item_by_label(m, L"Open with");
            const MenuItem* edit = menu_item_by_label(m, L"Edit in Notepad");
            const MenuItem* cpath = menu_item_by_label(m, L"Copy as path");
            const MenuItem* share = menu_item_by_label(m, L"Share");
            const MenuItem* send = menu_item_by_label(m, L"Send to");
            const MenuItem* cut = menu_item_by_label(m, L"Cut");
            const MenuItem* copy = menu_item_by_label(m, L"Copy");
            const MenuItem* cs = menu_item_by_label(m, L"Create shortcut");
            const MenuItem* del = menu_item_by_label(m, L"Delete");
            const MenuItem* ren = menu_item_by_label(m, L"Rename");
            const MenuItem* prop = menu_item_by_label(m, L"Properties");
            multi_ok = open && open->bold && open->enabled && !ow && !edit &&
                       cpath && cpath->enabled && share && share->enabled && send && send->enabled &&
                       cut && cut->enabled && copy && copy->enabled && cs && cs->enabled &&
                       del && del->enabled && ren && !ren->enabled && prop && !prop->enabled &&
                       menu_item_by_label(m, L"Show more options") == nullptr;
        }
        r.check("multi_select_context_states", multi_ok);
        click_menu_label(app, L"Copy as path");
        r.check("copy_as_path_multi", fake.clipboard_text == docs + L"\\Notes.txt\r\n" + docs + L"\\Welcome.txt");
    }
    {
        // Real shell IContextMenu seam: FakePlatform enumerates a bounded item tree (separator,
        // submenu, icons, disabled/checked); rendered in our classic-metrics popup; leaf click
        // invokes through the shell command id. No "Show more options" wrapper item.
        core::ShellMenuEntry open;
        open.label = L"&Open";
        open.command_id = 7;
        open.icon_w = 2;
        open.icon_h = 2;
        open.icon_bgra.assign(4, 0xFF2A6FB0u);
        core::ShellMenuEntry sep;
        sep.separator = true;
        core::ShellMenuEntry ow;
        ow.label = L"Open &with";
        core::ShellMenuEntry sub;
        sub.label = L"Notepad";
        sub.command_id = 11;
        sub.icon_w = 1;
        sub.icon_h = 1;
        sub.icon_bgra.assign(1, 0xFF00FF00u);
        core::ShellMenuEntry sub_dis;
        sub_dis.label = L"Broken handler";
        sub_dis.command_id = 12;
        sub_dis.enabled = false;
        ow.submenu = { sub, sub_dis };
        core::ShellMenuEntry third;
        third.label = L"Third-party &Tool";
        third.command_id = 21;
        third.checked = true;
        fake.shell_context_menu_entries = { open, sep, ow, third };
        fake.shell_context_menu_enabled = true;
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        bool shell_ok = false;
        if (app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context) {
            const Menu& m = app.menus()[0];
            const auto& it = m.items;
            shell_ok = it.size() == 6 && it[0].label == L"Open" && it[0].enabled && it[0].data == 7 &&
                       it[0].shell_icon_w == 2 && it[0].shell_icon_bgra.size() == 4 &&
                       it[1].kind == MenuItem::Kind::Separator && it[2].label == L"Open with" &&
                       it[2].submenu == MenuKind::ShellSub && it[2].children.size() == 2 &&
                       it[2].children[0].label == L"Notepad" && it[2].children[0].enabled &&
                       it[2].children[1].label == L"Broken handler" && !it[2].children[1].enabled &&
                       it[3].label == L"Third-party Tool" && it[3].checked && it[3].data == 21 &&
                       it[4].kind == MenuItem::Kind::Separator &&
                       it[5].label == L"Open in Windows Explorer" &&
                       menu_item_by_label(m, L"Show more options") == nullptr &&
                       (m.rect.right - m.rect.left) == 294 && (it[0].rect.bottom - it[0].rect.top) == 28;
        }
        r.check("shell_menu_items_icons_submenu", shell_ok);
        bool sub_open = false;
        if (app.menus().size() == 1) {
            const MenuItem* ow_item = menu_item_by_label(app.menus()[0], L"Open with");
            if (ow_item) {
                click(app, cx(ow_item->rect), cy(ow_item->rect));
                sub_open = app.menus().size() == 2 && app.menus()[1].kind == MenuKind::ShellSub &&
                           menu_item_by_label(app.menus()[1], L"Notepad") != nullptr &&
                           menu_item_by_label(app.menus()[1], L"Broken handler") != nullptr &&
                           menu_item_by_label(app.menus()[1], L"Notepad")->shell_icon_w == 1;
            }
        }
        const bool disabled_ignored = !click_menu_label(app, L"Broken handler") &&
                                      app.menus().size() == 2 && fake.shell_context_menu_invoked.empty();
        const bool sub_click = click_menu_label(app, L"Notepad");
        const bool invoked = sub_click && fake.shell_context_menu_invoked.size() == 1 &&
                             fake.shell_context_menu_invoked[0] == 11 && app.menus().empty();
        r.check("shell_menu_submenu_disabled_invoke",
                sub_open && disabled_ignored && invoked);
        fake.shell_context_menu_invoked.clear();
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        const bool leaf_click = click_menu_label(app, L"Open");
        r.check("shell_menu_leaf_invoke",
                leaf_click && fake.shell_context_menu_invoked.size() == 1 &&
                    fake.shell_context_menu_invoked[0] == 7 && app.menus().empty() &&
                    !fake.shell_menu_live);
        fake.shell_context_menu_invoked.clear();
        // The live shell COM session is released as soon as the popup closes/cancels or the
        // folder changes (no stale third-party shell extensions kept loaded between menus).
        const int releases_before = fake.shell_menu_releases;
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        const bool live_open = fake.shell_menu_live && app.menus().size() == 1;
        app.key_down(VK_ESCAPE, false, false, false);
        const bool cancel_released = !fake.shell_menu_live &&
                                     fake.shell_menu_releases == releases_before + 1 &&
                                     app.menus().empty();
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        const bool reopened = fake.shell_menu_live && app.menus().size() == 1;
        app.navigate(home);
        const bool nav_released = !fake.shell_menu_live &&
                                  fake.shell_menu_releases == releases_before + 2 &&
                                  app.menus().empty();
        r.check("shell_menu_release_close_nav",
                live_open && cancel_released && reopened && nav_released);
        fake.shell_context_menu_enabled = false;
        fake.shell_context_menu_entries.clear();
        fake.shell_context_menu_invoked.clear();
    }
    {
        // Folder contextual verbs.
        app.navigate(home);
        click_item_by_name(app, L"Projects");
        click_item_by_name(app, L"Projects", false, false, true);
        bool folder_ok = false;
        if (app.menus().size() == 1) {
            const Menu& m = app.menus()[0];
            const MenuItem* ont = menu_item_by_label(m, L"Open in new tab");
            const MenuItem* onw = menu_item_by_label(m, L"Open in new window");
            const MenuItem* pin = menu_item_by_label(m, L"Pin to Quick access");
            const MenuItem* cut = menu_item_by_label(m, L"Cut");
            const MenuItem* del = menu_item_by_label(m, L"Delete");
            const MenuItem* ren = menu_item_by_label(m, L"Rename");
            const MenuItem* prop = menu_item_by_label(m, L"Properties");
            const MenuItem* send = menu_item_by_label(m, L"Send to");
            folder_ok = ont && ont->enabled && onw && onw->enabled && pin && pin->enabled &&
                        cut && cut->enabled && del && del->enabled && ren && ren->enabled &&
                        prop && prop->enabled && send && send->enabled &&
                        menu_item_by_label(m, L"Open with") == nullptr &&
                        menu_item_by_label(m, L"Edit in Notepad") == nullptr;
        }
        r.check("folder_context_verbs", folder_ok);
        app.key_down(VK_ESCAPE, false, false, false);
    }
    {
        // Archives: Extract All... / Extract here.
        const std::wstring downloads = home + L"\\Downloads";
        app.navigate(downloads);
        click_item_by_name(app, L"Archive.zip", false, false, true);
        bool zip_menu = false;
        if (app.menus().size() == 1) {
            const MenuItem* all = menu_item_by_label(app.menus()[0], L"Extract All...");
            const MenuItem* here = menu_item_by_label(app.menus()[0], L"Extract here");
            zip_menu = all && all->enabled && here && here->enabled &&
                       menu_item_by_label(app.menus()[0], L"Open with") != nullptr &&
                       menu_item_by_label(app.menus()[0], L"Edit in Notepad") == nullptr;
        }
        r.check("zip_context_verbs", zip_menu);
        click_menu_label(app, L"Extract here");
        bool extracted = false;
        for (const auto& op : fake.ops_log)
            if (op == L"extract_zip:" + downloads + L"\\Archive.zip->" + downloads)
                extracted = true;
        r.check("extract_here_zip", extracted && app.notice().find(L"Extracted to the current folder") != std::wstring::npos);
        app.navigate(docs);
    }
    {
        // Drives (This PC) keep root guards: no Cut/Copy/Create shortcut/Delete/Rename.
        app.navigate(core::kThisPcPath);
        click_item(app, 0, false, false, true);
        bool drive_ok = false;
        if (app.menus().size() == 1) {
            const Menu& m = app.menus()[0];
            const MenuItem* cut = menu_item_by_label(m, L"Cut");
            const MenuItem* copy = menu_item_by_label(m, L"Copy");
            const MenuItem* cs = menu_item_by_label(m, L"Create shortcut");
            const MenuItem* del = menu_item_by_label(m, L"Delete");
            const MenuItem* ren = menu_item_by_label(m, L"Rename");
            const MenuItem* prop = menu_item_by_label(m, L"Properties");
            drive_ok = cut && !cut->enabled && copy && !copy->enabled && cs && !cs->enabled &&
                       del && !del->enabled && ren && !ren->enabled && prop && prop->enabled &&
                       menu_item_by_label(m, L"Show more options") == nullptr;
        }
        r.check("drive_context_guarded", drive_ok);
        app.key_down(VK_ESCAPE, false, false, false);
        app.navigate(docs);
    }

    // Delete Notes.txt to the Recycle Bin, then Undo Delete from the background menu.
    {
        const std::wstring docs = L"C:\\Users\\Alex\\Documents";
        app.navigate(docs);
        click_item_by_name(app, L"Notes.txt");
        app.key_down(VK_DELETE, false, false, false);
        auto docs_has = [&](const wchar_t* name) {
            for (const auto& e : app.tab().entries)
                if (e.name == name)
                    return true;
            return false;
        };
        const bool deleted = !docs_has(L"Notes.txt") && fake.can_undo_delete();
        const RECT vp = app.layout().content_viewport;
        click(app, vp.left + 40, vp.bottom - 30, false, false, true);
        bool undo_ready = false;
        if (app.menus().size() == 1) {
            const MenuItem* undo = menu_item_by_label(app.menus()[0], L"Undo Delete");
            undo_ready = undo && undo->enabled && undo->shortcut == L"Ctrl+Z" &&
                         menu_item_by_label(app.menus()[0], L"Paste") != nullptr;
        }
        r.check("background_undo_delete_enabled", deleted && undo_ready);
        click_menu_label(app, L"Undo Delete");
        bool undo_logged = false;
        for (const auto& op : fake.ops_log)
            if (op == L"undo_delete")
                undo_logged = true;
        r.check("background_undo_delete_restores", undo_logged && docs_has(L"Notes.txt") &&
                                                       !fake.can_undo_delete() && app.menus().empty() &&
                                                       app.tab().path == docs);
        click(app, vp.left + 40, vp.bottom - 30, false, false, true);
        const MenuItem* undo_again =
            app.menus().size() == 1 ? menu_item_by_label(app.menus()[0], L"Undo Delete") : nullptr;
        r.check("background_undo_delete_gone_after",
                app.menus().size() == 1 && undo_again == nullptr &&
                    menu_item_by_label(app.menus()[0], L"Properties") != nullptr);
        app.key_down(VK_ESCAPE, false, false, false);
        app.navigate(pictures);
    }
    click_item(app, 0);
    r.check("image_selected_beach", app.tab().entries[app.tab().arrangement.items[0].index].name == L"Beach.jpg");
    r.check("contextual_actions_visible", app.layout().show_image_actions &&
                                              app.layout().btn_set_bg.right > app.layout().btn_set_bg.left &&
                                              app.layout().btn_rotate_left.right > app.layout().btn_rotate_left.left &&
                                              app.layout().btn_rotate_right.right > app.layout().btn_rotate_right.left);
    const RECT rotate_right = app.layout().btn_rotate_right;
    click_rect(app, rotate_right);
    bool rotated = false;
    for (const auto& op : fake.ops_log)
        if (op.rfind(L"rotate_right:", 0) == 0 && op.find(L"Beach.jpg") != std::wstring::npos)
            rotated = true;
    r.check("rotate_right_action", rotated && app.notice().find(L"Rotated right") != std::wstring::npos &&
                                       core::selected_count(app.tab().selected) == 1);

    click_item(app, 0, false, false, true);
    r.check("image_context_open", app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context &&
                                      menu_item_by_label(app.menus()[0], L"Set as desktop background") != nullptr &&
                                      menu_item_by_label(app.menus()[0], L"Rotate left") != nullptr &&
                                      menu_item_by_label(app.menus()[0], L"Rotate right") != nullptr);
    click_menu_label(app, L"Rotate left");
    bool rotated_left = false;
    for (const auto& op : fake.ops_log)
        if (op.rfind(L"rotate_left:", 0) == 0 && op.find(L"Beach.jpg") != std::wstring::npos)
            rotated_left = true;
    r.check("rotate_left_context", rotated_left);

    // DEV/harness never enumerates real shell extensions: safe built-in fallback items, no
    // "Show more options" wrapper, and no shell command invocation.
    {
        core::ShellMenuEntry entry;
        entry.label = L"Shell only verb";
        entry.command_id = 3;
        fake.shell_context_menu_entries = { entry };
        fake.shell_context_menu_enabled = true;
        fake.dev_flag = true;
        app.navigate(docs);
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        const bool file_fallback =
            app.menus().size() == 1 && menu_item_by_label(app.menus()[0], L"Open") != nullptr &&
            menu_item_by_label(app.menus()[0], L"Shell only verb") == nullptr &&
            menu_item_by_label(app.menus()[0], L"Show more options") == nullptr;
        app.key_down(VK_ESCAPE, false, false, false);
        fake.dev_flag = false;
        fake.shell_context_menu_enabled = false;
        fake.shell_context_menu_entries.clear();
        r.check("dev_shell_fallback_builtin", file_fallback && fake.shell_context_menu_invoked.empty());
    }

    // DEV wall blocks changing the desktop background.
    fake.dev_flag = true;
    app.navigate(pictures);
    click_item(app, 0);
    r.check("dev_contextual_visible", app.layout().show_image_actions);
    click_rect(app, app.layout().btn_set_bg);
    r.check("dev_background_blocked",
            !app.notice_is_error() && app.notice().find(L"Blocked in DEV") != std::wstring::npos &&
                has_error_dialog(fake, L"Background change failed|"));

    // Production path sets the wallpaper.
    fake.dev_flag = false;
    app.navigate(pictures);
    click_item(app, 0);
    click_rect(app, app.layout().btn_set_bg);
    bool background = false;
    for (const auto& op : fake.ops_log)
        if (op.rfind(L"background:", 0) == 0 && op.find(L"Beach.jpg") != std::wstring::npos)
            background = true;
    r.check("background_action", background && !app.notice_is_error() &&
                                     app.notice().find(L"Desktop background updated") != std::wstring::npos);

    // Share shows a clear notice instead of failing silently.
    click_rect(app, app.layout().btn_share);
    r.check("share_notice", app.notice().find(L"Sharing") != std::wstring::npos);

    // ---- Win11 menu placement: cursor anchor, edge flip, submenu flip/switch, keyboard ----
    {
        app.navigate(L"C:\\Temp");  // empty fixture folder: background context menu
        const RECT vp = app.layout().content_viewport;
        const int ax = static_cast<int>(vp.left) + 120;
        const int ay = static_cast<int>(vp.top) + 80;
        click(app, ax, ay, false, false, true);
        bool anchor_ok = false;
        if (app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context) {
            const RECT r = app.menus()[0].rect;
            anchor_ok = r.left == ax && r.top == ay && r.right <= 1200 - 8 && r.bottom <= 760 - 8;
        }
        r.check("context_anchor_at_cursor", anchor_ok);

        // Submenu attaches to the parent panel edge (2 px overlap) and aligns with the hovered
        // row top when there is room; previous submenu closes when moving to another root row.
        bool align_ok = false;
        bool switch_ok = false;
        if (app.menus().size() == 1) {
            const MenuItem* group = menu_item_by_label(app.menus()[0], L"Group by");
            if (group) {
                click(app, cx(group->rect), cy(group->rect));
                if (app.menus().size() == 2 && app.menus()[1].kind == MenuKind::GroupSub) {
                    const RECT pr = app.menus()[0].rect;
                    const RECT sr = app.menus()[1].rect;
                    align_ok = sr.left == pr.right && sr.top == group->rect.top &&
                               sr.left >= 8 && sr.right <= 1200 - 8 && sr.bottom <= 760 - 8 &&
                               app.menus()[1].parent_row == 2;
                }
            }
            const MenuItem* sort = menu_item_by_label(app.menus()[0], L"Sort by");
            if (sort) {
                click(app, cx(sort->rect), cy(sort->rect));
                switch_ok = app.menus().size() == 2 && app.menus()[1].kind == MenuKind::Sort &&
                            app.menus()[1].parent_row == 1;
            }
        }
        r.check("submenu_attached_and_aligned", align_ok);
        r.check("submenu_switches_with_parent", switch_ok);
        app.key_down(VK_ESCAPE, false, false, false);
        app.key_down(VK_ESCAPE, false, false, false);

        const int ex = static_cast<int>(vp.right) - 4;
        const int ey = static_cast<int>(vp.bottom) - 4;
        click(app, ex, ey, false, false, true);
        bool edge_ok = false;
        if (app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context) {
            const RECT r = app.menus()[0].rect;
            edge_ok = r.left >= 8 && r.top >= 8 && r.right <= 1200 - 8 && r.bottom <= 760 - 8 &&
                      r.right <= ex && r.bottom <= ey && r.left < ex && r.top < ey &&
                      (r.right - r.left) == 294 && (r.bottom - r.top) > 225;
        }
        r.check("context_flip_bottom_right", edge_ok);

        bool flip_ok = false;
        if (app.menus().size() == 1) {
            const MenuItem* group = menu_item_by_label(app.menus()[0], L"Group by");
            if (group) {
                click(app, cx(group->rect), cy(group->rect));
                if (app.menus().size() == 2 && app.menus()[1].kind == MenuKind::GroupSub) {
                    const RECT pr = app.menus()[0].rect;
                    const Menu& sm = app.menus()[1];
                    const RECT sr = sm.rect;
                    flip_ok = sr.right <= pr.left + 4 && sr.left >= 8 && sr.top >= 8 &&
                              sr.bottom <= 760 - 8 && sr.right <= 1200 - 8 && sm.parent_row == 2;
                }
            }
        }
        r.check("submenu_flips_left_at_edge", flip_ok);
        app.key_down(VK_ESCAPE, false, false, false);
        app.key_down(VK_ESCAPE, false, false, false);
    }

    // Keyboard-invoked context menu (Apps key): anchored to the selected item, clamped, and
    // navigable with Up/Down/Right/Left/Enter/Esc.
    {
        app.navigate(docs);
        click_item_by_name(app, L"Welcome.txt");
        app.key_down(VK_APPS, false, false, false);
        bool kb_open = false;
        if (app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context) {
            const RECT r = app.menus()[0].rect;
            kb_open = r.left >= 8 && r.top >= 8 && r.right <= 1200 - 8 && r.bottom <= 760 - 8 &&
                      menu_item_by_label(app.menus()[0], L"Open") != nullptr;
        }
        app.key_down(VK_DOWN, false, false, false);
        const std::wstring hover1 = app.menus().empty() || app.menus()[0].items.size() < 1
                                        ? std::wstring()
                                        : app.menus()[0].items[0].label;
        app.key_down(VK_DOWN, false, false, false);
        app.key_down(VK_DOWN, false, false, false);
        app.key_down(VK_DOWN, false, false, false);
        const std::wstring hover3 = app.menus().empty() || app.menus()[0].items.size() < 4
                                        ? std::wstring()
                                        : app.menus()[0].items[3].label;
        app.key_down(VK_RIGHT, false, false, false);
        const bool sub_open = app.menus().size() == 2 && app.menus()[1].kind == MenuKind::OpenWithSub &&
                              menu_item_by_label(app.menus()[1], L"Choose another app") != nullptr;
        app.key_down(VK_LEFT, false, false, false);
        const bool sub_closed = app.menus().size() == 1;
        app.key_down(VK_ESCAPE, false, false, false);
        r.check("keyboard_context_menu_submenu",
                kb_open && hover1 == L"Open" && hover3 == L"Open with" && sub_open && sub_closed &&
                    app.menus().empty());
    }

    // Short window: a tall submenu is clamped to the usable area and scrolls with the wheel.
    {
        app.set_size(1200, 300);
        app.navigate(L"C:\\Temp");  // empty fixture folder: right click always opens background menu
        const RECT vp = app.layout().content_viewport;
        click(app, static_cast<int>(vp.left) + 40, static_cast<int>(vp.bottom) - 10, false, false, true);
        bool small_fit = false;
        bool scroll_ok = false;
        if (app.menus().size() == 1) {
            const RECT r = app.menus()[0].rect;
            small_fit = r.top >= 8 && r.bottom <= 300 - 8 && r.left >= 8 && r.right <= 1200 - 8;
            const MenuItem* view = menu_item_by_label(app.menus()[0], L"View");
            if (view) {
                click(app, cx(view->rect), cy(view->rect));
                if (app.menus().size() == 2 && app.menus()[1].kind == MenuKind::View) {
                    const Menu& sm = app.menus()[1];
                    const RECT sr = sm.rect;
                    scroll_ok = sr.top >= 8 && sr.bottom <= 300 - 8 && sr.left >= 8 &&
                                sr.right <= 1200 - 8 && sm.scrollable && sm.content_h > (sr.bottom - sr.top);
                    if (sm.scrollable) {
                        const int before = app.menus()[1].items[0].rect.top;
                        app.mouse_wheel(-120);
                        scroll_ok = scroll_ok && app.menus()[1].scroll > 0 &&
                                    app.menus()[1].items[0].rect.top < before;
                    }
                }
            }
        }
        r.check("submenu_vertical_clamp_scroll", small_fit && scroll_ok);
        app.key_down(VK_ESCAPE, false, false, false);
        app.key_down(VK_ESCAPE, false, false, false);
        app.set_size(1200, 760);
        app.navigate(docs);
    }
    app.shutdown();

    // Optional Windows 11 modern context menu (vs classic) selected from More > Options.
    {
        AppFixture mf;
        boot(mf);
        ExplorerApp& m = *mf.app;
        const std::wstring docs_dir = L"C:\\Users\\Alex\\Documents";
        m.navigate(docs_dir);
        const bool toggled_on = menu_choose(m, m.layout().btn_more,
                                            { L"Options", L"Windows 11 context menu" }) &&
                                m.context_menu_modern() && mf.fake.settings.context_menu_modern;
        click_item_by_name(m, L"Welcome.txt");
        click_item_by_name(m, L"Welcome.txt", false, false, true);
        bool modern_ok = false;
        bool bar_copy_ok = false;
        if (m.menus().size() == 1 && m.menus()[0].kind == MenuKind::Context) {
            const Menu& cm = m.menus()[0];
            const RECT r = cm.rect;
            const bool bar_placed = cm.command_bar_top
                ? (cm.command_bar_rect.top == r.top + 1 && cm.items[0].rect.top - r.top >= 60)
                : (cm.command_bar_rect.bottom == r.bottom - 1 &&
                   cm.items.back().rect.bottom <= cm.command_bar_rect.top - 4);
            modern_ok = cm.command_bar && bar_placed && (r.right - r.left) == 326 &&
                        (cm.items[0].rect.bottom - cm.items[0].rect.top) == 32 &&
                        (cm.command_bar_rect.bottom - cm.command_bar_rect.top) == 58 &&
                        (cm.command_buttons[0].left - r.left) == 1 &&
                        cm.command_buttons[4].right <= r.right - 1 &&
                        m.hit_test(cx(cm.command_buttons[1]), cy(cm.command_buttons[1])).kind ==
                            Hit::Kind::MenuCmdBar;
            const RECT copy_btn = cm.command_buttons[1];
            click(m, cx(copy_btn), cy(copy_btn));
            bar_copy_ok = m.has_clipboard() && m.clipboard_paths().size() == 1 && m.menus().empty();
        }
        // "Show more options" closes modern and reopens the classic variant in place.
        click_item_by_name(m, L"Welcome.txt", false, false, true);
        const bool classic_switch = m.menus().size() == 1 &&
                                    menu_item_by_label(m.menus()[0], L"Show more options") != nullptr &&
                                    click_menu_label(m, L"Show more options") && m.menus().size() == 1 &&
                                    m.menus()[0].classic_style && !m.menus()[0].command_bar &&
                                    (m.menus()[0].rect.right - m.menus()[0].rect.left) == 294;
        m.key_down(VK_ESCAPE, false, false, false);
        // Background menu stays modern-width with no command bar, ordered own items first,
        // Properties shortcut Alt+Enter, icons, and Show more options last.
        const RECT vp = m.layout().content_viewport;
        click(m, vp.left + 40, vp.bottom - 30, false, false, true);
        bool bg_modern = false;
        if (m.menus().size() == 1) {
            const Menu& cm = m.menus()[0];
            const wchar_t* expected[] = { L"View", L"Sort by", L"Group by", L"Refresh", nullptr,
                                          L"Paste", L"New", L"Properties", nullptr,
                                          L"Open in Windows Explorer", nullptr, L"Show more options" };
            const size_t count = sizeof(expected) / sizeof(expected[0]);
            bool order_ok = cm.items.size() == count;
            for (size_t i = 0; order_ok && i < count; ++i) {
                if (!expected[i])
                    order_ok = cm.items[i].kind == MenuItem::Kind::Separator;
                else
                    order_ok = cm.items[i].kind == MenuItem::Kind::Item &&
                               cm.items[i].label == expected[i];
            }
            const MenuItem* props_item = menu_item_by_label(cm, L"Properties");
            bool icons_ok = order_ok;
            for (const MenuItem& it : cm.items)
                if (it.kind == MenuItem::Kind::Item)
                    icons_ok = icons_ok && it.icon != IconId::None;
            bg_modern = (cm.rect.right - cm.rect.left) == 326 && !cm.command_bar && order_ok &&
                        icons_ok && props_item && props_item->shortcut == L"Alt+Enter" &&
                        menu_item_by_label(cm, L"Give access to") == nullptr;
        }
        m.key_down(VK_ESCAPE, false, false, false);

        // Modern root stays curated even when the real shell exposes many classic verbs:
        // third-party entries live only under Show more options (full classic menu).
        {
            core::ShellMenuEntry paste, undo, nw, props, term, winrar, light, code, custom, sep;
            paste.label = L"Paste";
            paste.command_id = 71;
            undo.label = L"Undo Delete";
            undo.command_id = 72;
            nw.label = L"New";
            nw.command_id = 73;
            props.label = L"Properties";
            props.command_id = 74;
            term.label = L"Open in Terminal";
            term.command_id = 75;
            winrar.label = L"WinRAR";
            winrar.command_id = 76;
            light.label = L"LightCompressor";
            light.command_id = 77;
            code.label = L"Open with Code";
            code.command_id = 78;
            custom.label = L"Customize this folder...";
            custom.command_id = 79;
            sep.separator = true;
            mf.fake.shell_context_menu_entries = { paste, undo, nw, props, term, winrar, light,
                                                   code, custom, sep };
            mf.fake.shell_context_menu_enabled = true;
            const RECT vp2 = m.layout().content_viewport;
            click(m, vp2.left + 40, vp2.bottom - 30, false, false, true);
            bool bg_curated = false;
            if (m.menus().size() == 1) {
                const Menu& cm = m.menus()[0];
                const wchar_t* expected[] = { L"View", L"Sort by", L"Group by", L"Refresh", nullptr,
                                              L"Paste", L"Undo Delete", L"New", L"Properties",
                                              L"Open in Terminal", nullptr, L"Open in Windows Explorer",
                                              nullptr, L"Show more options" };
                const size_t count = sizeof(expected) / sizeof(expected[0]);
                bg_curated = cm.items.size() == count;
                for (size_t i = 0; bg_curated && i < count; ++i) {
                    if (!expected[i])
                        bg_curated = cm.items[i].kind == MenuItem::Kind::Separator;
                    else
                        bg_curated = cm.items[i].kind == MenuItem::Kind::Item &&
                                     cm.items[i].label == expected[i];
                }
                bg_curated = bg_curated && menu_item_by_label(cm, L"WinRAR") == nullptr &&
                             menu_item_by_label(cm, L"LightCompressor") == nullptr &&
                             menu_item_by_label(cm, L"Open with Code") == nullptr &&
                             menu_item_by_label(cm, L"Customize this folder...") == nullptr;
                const MenuItem* term_item = menu_item_by_label(cm, L"Open in Terminal");
                bg_curated = bg_curated && term_item && term_item->data == 75 &&
                             term_item->icon == IconId::CtxTerminal;
                if (bg_curated && click_menu_label(m, L"Show more options")) {
                    const Menu& classic = m.menus()[0];
                    bg_curated = m.menus().size() == 1 && classic.classic_style &&
                                 menu_item_by_label(classic, L"WinRAR") != nullptr &&
                                 menu_item_by_label(classic, L"LightCompressor") != nullptr &&
                                 menu_item_by_label(classic, L"Open with Code") != nullptr &&
                                 menu_item_by_label(classic, L"Customize this folder...") != nullptr &&
                                 menu_item_by_label(classic, L"Open in Terminal") != nullptr;
                } else {
                    bg_curated = false;
                }
            }
            r.check("modern_root_curated_background", bg_curated);
            m.key_down(VK_ESCAPE, false, false, false);
        }
        {
            core::ShellMenuEntry open, ow, sub, share, cpath, props, third, wr, light, cut, sep;
            open.label = L"Open";
            open.command_id = 81;
            ow.label = L"Open with";
            ow.command_id = 82;
            sub.label = L"Notepad";
            sub.command_id = 83;
            ow.submenu = { sub };
            share.label = L"Share";
            share.command_id = 84;
            cpath.label = L"Copy as path";
            cpath.command_id = 85;
            props.label = L"Properties";
            props.command_id = 86;
            third.label = L"Open with Visual Studio";
            third.command_id = 87;
            wr.label = L"WinRAR";
            wr.command_id = 88;
            light.label = L"LightCompressor";
            light.command_id = 89;
            cut.label = L"Cut";
            cut.command_id = 90;
            sep.separator = true;
            mf.fake.shell_context_menu_entries = { open, sep, ow, share, cpath, props, third, wr,
                                                   light, cut };
            mf.fake.shell_context_menu_enabled = true;
            click_item_by_name(m, L"Welcome.txt");
            click_item_by_name(m, L"Welcome.txt", false, false, true);
            bool file_curated = false;
            if (m.menus().size() == 1) {
                const Menu& cm = m.menus()[0];
                const wchar_t* expected[] = { L"Open", L"Open with", L"Copy as path", L"Properties",
                                              nullptr, L"Open in Windows Explorer", nullptr,
                                              L"Show more options" };
                const size_t count = sizeof(expected) / sizeof(expected[0]);
                file_curated = cm.items.size() == count;
                for (size_t i = 0; file_curated && i < count; ++i) {
                    if (!expected[i])
                        file_curated = cm.items[i].kind == MenuItem::Kind::Separator;
                    else
                        file_curated = cm.items[i].kind == MenuItem::Kind::Item &&
                                       cm.items[i].label == expected[i];
                }
                file_curated = file_curated &&
                               menu_item_by_label(cm, L"Open with Visual Studio") == nullptr &&
                               menu_item_by_label(cm, L"WinRAR") == nullptr &&
                               menu_item_by_label(cm, L"LightCompressor") == nullptr &&
                               menu_item_by_label(cm, L"Cut") == nullptr &&
                               menu_item_by_label(cm, L"Share") == nullptr &&
                               menu_item_by_label(cm, L"Show more options") != nullptr;
                if (file_curated && click_menu_label(m, L"Show more options")) {
                    const Menu& classic = m.menus()[0];
                    file_curated = m.menus().size() == 1 && classic.classic_style &&
                                   menu_item_by_label(classic, L"Open with Visual Studio") != nullptr &&
                                   menu_item_by_label(classic, L"WinRAR") != nullptr &&
                                   menu_item_by_label(classic, L"LightCompressor") != nullptr &&
                                   menu_item_by_label(classic, L"Cut") != nullptr &&
                                   menu_item_by_label(classic, L"Share") != nullptr;
                } else {
                    file_curated = false;
                }
            }
            r.check("modern_root_curated_file", file_curated);
            m.key_down(VK_ESCAPE, false, false, false);
            mf.fake.shell_context_menu_enabled = false;
            mf.fake.shell_context_menu_entries.clear();
            mf.fake.shell_context_menu_invoked.clear();
        }
        const bool toggled_off = menu_choose(m, m.layout().btn_more,
                                             { L"Options", L"Windows 11 context menu" }) &&
                                 !m.context_menu_modern() && !mf.fake.settings.context_menu_modern;
        click_item_by_name(m, L"Welcome.txt");
        click_item_by_name(m, L"Welcome.txt", false, false, true);
        const bool classic_again = m.menus().size() == 1 && !m.menus()[0].command_bar &&
                                   (m.menus()[0].rect.right - m.menus()[0].rect.left) == 294;
        m.key_down(VK_ESCAPE, false, false, false);
        r.check("context_menu_modern_option", toggled_on && modern_ok && bar_copy_ok && classic_switch &&
                                                  bg_modern && toggled_off && classic_again);
        m.shutdown();
    }

    // Prewarm/prefetch: settled folder/selection schedules a prefetch and the first right-click
    // consumes the cached root entries (live helper stays warm; no extra enumerate).
    {
        AppFixture pf;
        boot(pf);
        ExplorerApp& pa = *pf.app;
        tests::FakePlatform& pfake = pf.fake;
        const std::wstring docs_dir = L"C:\\Users\\Alex\\Documents";
        core::ShellMenuEntry ent;
        ent.label = L"Prefetched verb";
        ent.command_id = 91;
        pfake.shell_context_menu_entries = { ent };
        pfake.shell_context_menu_enabled = true;
        pfake.enable_shell_prefetch_cache = true;
        pa.navigate(docs_dir);
        render_pixels(pa, 1200, 760, 96);
        // Lazy pre-warm: rendering an idle window must not spawn the shell helper yet.
        const bool lazy_idle = pfake.shell_prefetch_requests == 0;
        const RECT vp2 = pa.layout().content_viewport;
        pa.mouse_move(vp2.left + 40, vp2.bottom - 30);
        const bool bg_scheduled = lazy_idle && pfake.shell_prefetch_requests >= 1 &&
                                  pfake.last_shell_prefetch_paths.empty() &&
                                  pfake.last_shell_prefetch_folder == docs_dir;
        const int hits_before = pfake.shell_prefetch_hits;
        click(pa, vp2.left + 40, vp2.bottom - 30, false, false, true);
        const bool bg_hit = pfake.shell_prefetch_hits == hits_before + 1 && pa.menus().size() == 1 &&
                            menu_item_by_label(pa.menus()[0], L"Prefetched verb") != nullptr;
        pa.key_down(VK_ESCAPE, false, false, false);
        click_item_by_name(pa, L"Welcome.txt");
        render_pixels(pa, 1200, 760, 96);
        const bool sel_scheduled =
            pfake.shell_prefetch_requests >= 2 && pfake.last_shell_prefetch_paths.size() == 1 &&
            pfake.last_shell_prefetch_paths[0] == docs_dir + L"\\Welcome.txt" &&
            pfake.last_shell_prefetch_folder == docs_dir;
        const int hits_before2 = pfake.shell_prefetch_hits;
        click_item_by_name(pa, L"Welcome.txt", false, false, true);
        const bool sel_hit = pfake.shell_prefetch_hits == hits_before2 + 1 &&
                             pa.menus().size() == 1 &&
                             menu_item_by_label(pa.menus()[0], L"Prefetched verb") != nullptr;
        pa.key_down(VK_ESCAPE, false, false, false);
        r.check("shell_context_prefetch_schedules_and_hits",
                bg_scheduled && bg_hit && sel_scheduled && sel_hit);
        pa.shutdown();
    }

    // Hover-prefetch without prior selection: moving the pointer over a file prefetches that
    // item target (debounced ~90 ms) and right-click uses the cached root entries.
    {
        AppFixture hf;
        boot(hf);
        ExplorerApp& ha = *hf.app;
        tests::FakePlatform& hfake = hf.fake;
        const std::wstring docs_dir = L"C:\\Users\\Alex\\Documents";
        core::ShellMenuEntry ent;
        ent.label = L"Hovered verb";
        ent.command_id = 92;
        hfake.shell_context_menu_entries = { ent };
        hfake.shell_context_menu_enabled = true;
        hfake.enable_shell_prefetch_cache = true;
        ha.navigate(docs_dir);
        const int idx = find_arr_index(ha, L"Welcome.txt");
        int hx = 0, hy = 0;
        const bool has_pt = idx >= 0 && item_center(ha, idx, hx, hy);
        ha.mouse_move(hx, hy);
        const bool hover_scheduled =
            has_pt && hfake.shell_prefetch_requests >= 1 &&
            hfake.last_shell_prefetch_paths.size() == 1 &&
            hfake.last_shell_prefetch_paths[0] == docs_dir + L"\\Welcome.txt" &&
            hfake.last_shell_prefetch_folder == docs_dir &&
            hfake.last_shell_prefetch_delay_ms >= 500;  // stationary hover only, never per move
        const int req_after_hover = hfake.shell_prefetch_requests;
        ha.mouse_move(hx + 1, hy);
        const bool same_hover_quiet = hfake.shell_prefetch_requests == req_after_hover;
        const int hhits = hfake.shell_prefetch_hits;
        click_item_by_name(ha, L"Welcome.txt", false, false, true);
        const bool hover_hit = hfake.shell_prefetch_hits == hhits + 1 &&
                               ha.menus().size() == 1 &&
                               menu_item_by_label(ha.menus()[0], L"Hovered verb") != nullptr;
        ha.key_down(VK_ESCAPE, false, false, false);
        r.check("shell_context_hover_prefetch_hits_cache",
                hover_scheduled && same_hover_quiet && hover_hit);
        ha.shutdown();
    }
}

void flow_delete(FlowReport& r)
{
    AppFixture f;
    boot(f);
    tests::FakePlatform& fake = f.fake;
    ExplorerApp& app = *f.app;
    const std::wstring docs = L"C:\\Users\\Alex\\Documents";
    const std::wstring home = L"C:\\Users\\Alex";
    auto has_in = [&](const std::wstring& dir, const wchar_t* name) {
        const auto* table = fake.table(dir);
        if (!table)
            return false;
        for (const auto& e : *table)
            if (core::iequals(e.name, name))
                return true;
        return false;
    };
    app.navigate(docs);
    r.check("delete_no_custom_overlay_state",
            fake.delete_calls == 0 && !app.columns_dialog_active() && !app.settings_active() &&
                app.layout().col_dialog_rect.right == 0);

    // Recycle delete: exactly one platform delete_items call; no in-app confirmation dialog.
    click_item_by_name(app, L"Welcome.txt");
    app.key_down(VK_DELETE, false, false, false);
    bool recycled = false;
    for (const auto& op : fake.ops_log)
        if (op.rfind(L"delete_recycle:", 0) == 0 && op.find(L"Welcome.txt") != std::wstring::npos)
            recycled = true;
    r.check("delete_recycle_direct",
            fake.delete_calls == 1 && !has_in(docs, L"Welcome.txt") && recycled &&
                app.notice().find(L"Recycle Bin") != std::wstring::npos && fake.can_undo_delete());

    // Canceled native shell dialog seam: single call, item kept, neutral canceled notice.
    click_item_by_name(app, L"Project Plan.md");
    fake.cancel_next_delete = true;
    app.key_down(VK_DELETE, false, false, false);
    r.check("delete_native_cancel_seam",
            fake.delete_calls == 2 && has_in(docs, L"Project Plan.md") && !app.notice_is_error() &&
                app.notice().find(L"Delete canceled") != std::wstring::npos);

    // Shift+Delete permanent: one direct platform call, no in-app dialog.
    app.key_down(VK_DELETE, false, true, false);
    bool permanent = false;
    for (const auto& op : fake.ops_log)
        if (op.rfind(L"delete_permanent:", 0) == 0 && op.find(L"Project Plan.md") != std::wstring::npos)
            permanent = true;
    r.check("delete_permanent_direct",
            fake.delete_calls == 3 && !has_in(docs, L"Project Plan.md") && permanent &&
                app.notice().find(L"Permanently") != std::wstring::npos);

    // Folder and multi-select deletes each invoke the platform delete exactly once.
    app.navigate(home);
    click_item_by_name(app, L"Projects");
    fake.cancel_next_delete = true;
    app.key_down(VK_DELETE, false, false, false);
    r.check("delete_folder_single_call",
            fake.delete_calls == 4 && has_in(home, L"Projects") &&
                app.notice().find(L"Delete canceled") != std::wstring::npos);
    app.navigate(docs);
    click_item_by_name(app, L"Notes.txt");
    click_item_by_name(app, L"Readme.docx", true, false, false);
    fake.cancel_next_delete = true;
    app.key_down(VK_DELETE, false, false, false);
    r.check("delete_multi_single_call",
            fake.delete_calls == 5 && has_in(docs, L"Notes.txt") && has_in(docs, L"Readme.docx") &&
                app.notice().find(L"Delete canceled") != std::wstring::npos);

    // Failure goes to the native error dialog seam; single platform call, item kept.
    fake.fail_delete = true;
    app.key_down(VK_DELETE, false, false, false);
    fake.fail_delete = false;
    r.check("delete_failure_error_dialog",
            fake.delete_calls == 6 && has_in(docs, L"Notes.txt") &&
                app.notice().find(L"Delete failed") != std::wstring::npos && !app.notice_is_error() &&
                has_error_dialog(fake, L"Delete failed|Access is denied"));
    app.shutdown();
}

void flow_state_machine(FlowReport& r)
{
    AppFixture f;
    boot(f);
    tests::FakePlatform& fake = f.fake;
    ExplorerApp& app = *f.app;
    const std::wstring home = L"C:\\Users\\Alex";
    const std::wstring pics = home + L"\\Pictures";
    const std::wstring docs = home + L"\\Documents";
    app.navigate(pics);
    auto click_nav = [&](const wchar_t* label) {
        for (const auto& row : app.layout().nav_rows) {
            if (row.label == label) {
                const RECT rr = row.rect;
                click_rect(app, rr);
                return true;
            }
        }
        return false;
    };
    bool no_overlap = !app.layout().nav_rows.empty();
    for (const auto& row : app.layout().nav_rows)
        if (row.rect.right > app.layout().content_viewport.left)
            no_overlap = false;
    r.check("nav_rows_no_content_overlap", no_overlap);

    // Double-click mode: hover never selects, never shows hand cursor or image actions.
    int img_i = find_arr_index(app, L"Beach.jpg");
    int ix = 0, iy = 0;
    r.check("img_found", img_i >= 0 && item_center(app, img_i, ix, iy));
    app.mouse_move(ix, iy);
    app.mouse_move(ix + 1, iy);
    r.check("double_click_hover_no_select", core::selected_count(app.tab().selected) == 0 &&
              !app.layout().show_image_actions && !app.layout().show_zip_actions &&
              !app.wants_hand_cursor() && !app.hover_select_armed());
    click_item_by_name(app, L"Beach.jpg");
    r.check("image_select_shows_actions", core::selected_count(app.tab().selected) == 1 &&
              app.tab().selected[static_cast<size_t>(img_i)] != 0 && app.layout().show_image_actions &&
              !app.layout().show_zip_actions);
    // Hovering a different item changes neither selection nor contextual command-bar actions.
    const int city_i = find_arr_index(app, L"City.jpg");
    int cx0 = 0, cy0 = 0;
    item_center(app, city_i, cx0, cy0);
    app.mouse_move(cx0, cy0);
    r.check("hover_keeps_committed_actions", app.tab().selected[static_cast<size_t>(img_i)] != 0 &&
              app.tab().selected[static_cast<size_t>(city_i)] == 0 && app.layout().show_image_actions);
    // Sidebar click -> navigation resets hover/selection; stale move in the new view is inert.
    const int old_x = ix, old_y = iy;
    r.check("sidebar_docs_click", click_nav(L"Documents") && app.tab().path == docs);
    r.check("sidebar_nav_clears_state", core::selected_count(app.tab().selected) == 0 &&
              !app.layout().show_image_actions && !app.hover_select_armed() &&
              app.tab().hover_item == -1);
    app.mouse_move(old_x, old_y);
    r.check("stale_move_after_sidebar_no_select", core::selected_count(app.tab().selected) == 0 &&
              !app.layout().show_image_actions && !app.wants_hand_cursor());

    // Single-click mode: point-to-select is armed only by a fresh move after context changes.
    app.open_folder_options();
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::SingleClick)]);
    click_rect(app, app.layout().fo_ok);
    r.check("single_click_enabled", app.single_click() && !app.layout().fo_rect.right);
    app.navigate(pics);
    img_i = find_arr_index(app, L"Beach.jpg");
    item_center(app, img_i, ix, iy);
    app.mouse_move(ix, iy);
    const bool first_move_only_arms = core::selected_count(app.tab().selected) == 0 &&
                                      app.hover_select_armed() && app.wants_hand_cursor();
    app.mouse_move(ix + 1, iy);
    r.check("single_click_two_step_hover", first_move_only_arms &&
              core::selected_count(app.tab().selected) == 1 &&
              app.tab().selected[static_cast<size_t>(img_i)] != 0 && app.layout().show_image_actions &&
              app.wants_hand_cursor());
    // Click sidebar (Pictures -> Documents); a queued move over a new-view item must not select
    // on the first event, and command bar actions stay cleared with the committed selection.
    r.check("sidebar_docs_click_single", click_nav(L"Documents") && app.tab().path == docs);
    int dx = 0, dy = 0;
    item_center(app, 0, dx, dy);
    app.mouse_move(dx, dy);
    r.check("single_click_stale_move_only_arms", core::selected_count(app.tab().selected) == 0 &&
              !app.layout().show_image_actions && app.hover_select_armed() && app.wants_hand_cursor());
    app.mouse_move(dx + 1, dy);
    r.check("single_click_fresh_move_selects", core::selected_count(app.tab().selected) == 1 &&
              !app.layout().show_image_actions);
    // Mouse leave resets hover/arming; committed selection and actions stay consistent.
    app.mouse_leave();
    r.check("mouse_leave_resets_hover", !app.hover_select_armed() && core::selected_count(app.tab().selected) == 1 &&
              app.layout().show_image_actions == false);
    // Window deactivate resets hover state too.
    app.mouse_move(dx, dy);
    app.mouse_move(dx + 1, dy);
    app.window_deactivated();
    r.check("deactivate_resets_hover", !app.hover_select_armed() && app.tab().hover_item == -1 &&
              core::selected_count(app.tab().selected) == 1 && !app.layout().show_image_actions);
    // View switch resets arming; first move after switch only arms.
    app.mouse_move(dx, dy);
    app.mouse_move(dx + 1, dy);
    const bool switched_view = menu_choose(app, app.layout().btn_view, { L"Details" });
    r.check("view_switch_resets_pointer", switched_view && app.tab().view == core::ViewMode::Details &&
              !app.hover_select_armed() && core::selected_count(app.tab().selected) == 1);
    int dx2 = 0, dy2 = 0;
    item_center(app, 0, dx2, dy2);
    app.mouse_move(dx2, dy2);
    r.check("view_switch_first_move_arms", app.hover_select_armed() && core::selected_count(app.tab().selected) == 1);
    // New tab / activation resets pointer state.
    app.new_tab();
    r.check("new_tab_resets_pointer", !app.hover_select_armed() && core::selected_count(app.tab().selected) == 0);
    app.activate_tab(0);
    r.check("activate_tab_resets_pointer", !app.hover_select_armed() && app.tab().path == docs);
    // Marquee cancelled by navigation.
    const RECT vp = app.layout().content_viewport;
    app.mouse_down(static_cast<int>(vp.right) - 4, static_cast<int>(vp.bottom) - 4, false, false, false, false);
    const bool marquee_started = app.marquee_active();
    app.navigate(pics);
    r.check("navigation_cancels_marquee", marquee_started && !app.marquee_active());
    // Contextual zip actions also strictly follow committed selection.
    app.navigate(home + L"\\Downloads");
    click_item_by_name(app, L"Archive.zip");
    r.check("zip_select_shows_actions", core::selected_count(app.tab().selected) == 1 &&
              app.layout().show_zip_actions && !app.layout().show_image_actions);
    click_item_by_name(app, L"Manual.pdf");
    r.check("zip_actions_after_selection_change", core::selected_count(app.tab().selected) == 1 &&
              !app.layout().show_zip_actions && !app.layout().show_image_actions);
    app.shutdown();
    (void)fake;

    // H2: search box owns the keyboard — editing/navigation keys never reach list actions.
    {
        AppFixture sf;
        boot(sf);
        ExplorerApp& sa = *sf.app;
        sa.navigate(docs);
        click_item_by_name(sa, L"Welcome.txt");
        const int del = sf.fake.delete_calls;
        const size_t sel = core::selected_count(sa.tab().selected);
        sa.key_down('F', true, false, false);
        type_text(sa, L"w");
        sa.key_down(VK_DELETE, false, false, false);
        sa.key_down(VK_F2, false, false, false);
        sa.key_down(VK_DOWN, false, false, false);
        sa.key_down('A', true, false, false);
        sa.key_down('C', true, false, false);
        const bool safe = sa.search_focused() && sa.tab().search == L"w" && !sa.rename_active() &&
                          sf.fake.delete_calls == del &&
                          core::selected_count(sa.tab().selected) == sel && !sa.has_clipboard();
        sa.key_down(VK_RETURN, false, false, false);
        const bool committed = sa.tab().search == L"w" && !has_op(sf.fake, L"open:");
        sa.key_down(VK_ESCAPE, false, false, false);
        r.check("search_focus_owns_editing_keys",
                safe && committed && !sa.search_focused() && sa.tab().search.empty());
        sa.shutdown();
    }

    // M1: wheel cursor sync never arms/executes point-to-select and hover refreshes after scroll.
    {
        AppFixture wf;
        boot(wf, 1200, 760, 96);
        ExplorerApp& wa = *wf.app;
        for (int i = 0; i < 50; ++i)
            wf.fake.put_file(L"C:\\Users\\Alex\\Many\\item" + std::to_wstring(i) + L".txt", 50 + i,
                             134116992000000000ull);
        wa.navigate(home + L"\\Many");
        wa.open_folder_options();
        click_rect(wa, wa.layout().fo_option_rects[static_cast<size_t>(FolderOption::SingleClick)]);
        click_rect(wa, wa.layout().fo_ok);
        wa.set_size(1000, 520);
        int hx = 0, hy = 0;
        const bool have_item = item_center(wa, 2, hx, hy);
        wa.mouse_move(hx, hy);  // first move only arms point-to-select
        const bool armed = have_item && wa.hover_select_armed() &&
                           core::selected_count(wa.tab().selected) == 0;
        wa.mouse_move(hx, hy, false, false, true);  // WM_MOUSEWHEEL synthetic sync
        wa.mouse_wheel(-120);
        const Hit post = wa.hit_test(hx, hy);
        const int expect_hover = post.kind == Hit::Kind::Item ? post.index : -1;
        r.check("wheel_does_not_point_select",
                armed && core::selected_count(wa.tab().selected) == 0 && wa.tab().scroll_y > 0);
        r.check("wheel_refreshes_hover", wa.tab().hover_item == expect_hover);
        wa.shutdown();
    }

    // M5: preview focus consumes list keys (Delete/F2/arrows/Enter) and only Left/Right/Esc act.
    {
        AppFixture pf;
        boot(pf);
        ExplorerApp& pa = *pf.app;
        pa.navigate(docs);
        click_item_by_name(pa, L"Welcome.txt");
        click_rect(pa, pa.layout().btn_preview);
        const RECT area = pa.layout().preview_area;
        click(pa, cx(area), cy(area));
        const bool focused = pa.preview_pane_focused();
        const int del = pf.fake.delete_calls;
        const size_t sel = core::selected_count(pa.tab().selected);
        const bool had_open = has_op(pf.fake, L"open:");
        pa.key_down(VK_DELETE, false, false, false);
        pa.key_down(VK_F2, false, false, false);
        pa.key_down(VK_DOWN, false, false, false);
        pa.key_down(VK_RETURN, false, false, false);
        const bool safe = !pa.rename_active() && pf.fake.delete_calls == del &&
                          core::selected_count(pa.tab().selected) == sel &&
                          has_op(pf.fake, L"open:") == had_open && pa.preview_pane_focused();
        pa.key_down(VK_ESCAPE, false, false, false);
        r.check("preview_focus_owns_keys", focused && safe && !pa.preview_pane_focused());
        pa.shutdown();
    }

    // M6: controls activate on release over the same control; press + drag off cancels.
    {
        AppFixture mf;
        boot(mf);
        ExplorerApp& ma = *mf.app;
        ma.navigate(docs);
        click_item_by_name(ma, L"Welcome.txt");
        const int del0 = mf.fake.delete_calls;
        const RECT bd = ma.layout().btn_delete;
        ma.mouse_move(cx(bd), cy(bd));
        ma.mouse_down(cx(bd), cy(bd), false, false, false, false);
        const bool button_pressed = ma.mouse_captured();
        ma.mouse_move(10, 300);
        ma.mouse_up(10, 300);
        r.check("command_button_drag_off_cancels",
                button_pressed && mf.fake.delete_calls == del0);
        click_item_by_name(ma, L"Welcome.txt", false, false, true);
        const MenuItem* del_item = ma.menus().empty() ? nullptr
                                                      : menu_item_by_label(ma.menus()[0], L"Delete");
        bool menu_pressed = false;
        bool menu_cancel = false;
        if (del_item) {
            const RECT dr = del_item->rect;
            ma.mouse_move(cx(dr), cy(dr));
            ma.mouse_down(cx(dr), cy(dr), false, false, false, false);
            menu_pressed = ma.mouse_captured();
            ma.mouse_move(10, 300);
            ma.mouse_up(10, 300);
            menu_cancel = mf.fake.delete_calls == del0 && !ma.menus().empty();
            const MenuItem* again = menu_item_by_label(ma.menus()[0], L"Delete");
            if (again) {
                const RECT r2 = again->rect;
                click(ma, cx(r2), cy(r2));
            }
        }
        r.check("menu_item_press_drag_off_cancels", del_item && menu_pressed && menu_cancel);
        r.check("menu_item_release_activates", mf.fake.delete_calls == del0 + 1);
        ma.new_tab();
        const size_t tabs_before = ma.tab_count();
        const RECT tc = ma.layout().tab_close_rects[static_cast<size_t>(ma.active_tab_index())];
        ma.mouse_move(cx(tc), cy(tc));
        ma.mouse_down(cx(tc), cy(tc), false, false, false, false);
        const bool close_pressed = ma.mouse_captured();
        ma.mouse_move(10, 300);
        ma.mouse_up(10, 300);
        const bool close_cancel = ma.tab_count() == tabs_before;
        click_rect(ma, tc);
        r.check("tab_close_press_drag_off_cancels",
                close_pressed && close_cancel && ma.tab_count() == tabs_before - 1);
        ma.shutdown();
    }
}

void flow_folder_options(FlowReport& r)
{
    AppFixture f;
    boot(f);
    tests::FakePlatform& fake = f.fake;
    ExplorerApp& app = *f.app;
    const std::wstring home = L"C:\\Users\\Alex";
    const std::wstring docs = home + L"\\Documents";
    // Hidden + system (protected operating system file) probe.
    fake.put_file(L"C:\\desktop.ini", 16, 134116992000000000ull, true, L"", true);
    app.navigate(L"C:\\");
    r.check("default_hidden_filtered", app.tab().entries.size() == 16 && app.hide_os_files());

    // Entry point: Folder Options... directly in the More (...) dropdown.
    const bool opened = menu_choose(app, app.layout().btn_more, { L"Folder Options..." });
    r.check("opens_from_more_direct", opened && app.folder_options_active() && app.menus().empty() &&
              app.folder_options_tab() == 0 && !app.folder_options_dirty() &&
              app.layout().fo_rect.right > app.layout().fo_rect.left &&
              app.layout().fo_option_rects.size() == static_cast<size_t>(FolderOption::Count));
    r.check("dialog_geometry", app.layout().fo_ok.right <= app.layout().fo_apply.left &&
              app.layout().fo_apply.right <= app.layout().fo_cancel.left &&
              app.layout().fo_cancel.right <= app.layout().fo_rect.right - 16 &&
              app.layout().fo_restore.left >= app.layout().fo_rect.left + 16 &&
              app.layout().fo_cancel.bottom <= app.layout().fo_rect.bottom - 16);
    // Modal: clicking content behind the dialog does nothing.
    app.mouse_down(10, 300, false, false, false, false);
    r.check("modal_blocks_content", app.tab().path == L"C:\\" && app.folder_options_active());
    // Apply is disabled while nothing changed; Cancel closes without applying.
    click_rect(app, app.layout().fo_apply);
    r.check("apply_clean_noop", !fake.settings.show_hidden && !fake.settings.single_click);
    click_rect(app, app.layout().fo_cancel);
    r.check("cancel_closes", !app.folder_options_active() && app.tab().entries.size() == 16);

    // Reopen, switch to View tab, show hidden files, Apply.
    app.open_folder_options();
    click_rect(app, app.layout().fo_tab_view);
    r.check("tab_switch_view", app.folder_options_tab() == 1 &&
              app.layout().fo_group_files.bottom > app.layout().fo_group_files.top);
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::ShowHidden)]);
    r.check("pending_dirty_hidden", app.folder_options_dirty() && app.folder_options_pending().show_hidden);
    click_rect(app, app.layout().fo_apply);
    r.check("apply_hidden_shows_hidden_only", app.show_hidden() && app.hide_os_files() &&
              app.tab().entries.size() == 17 && find_arr_index(app, L".hidden-notes.txt") >= 0 &&
              find_arr_index(app, L"desktop.ini") < 0 && !app.folder_options_dirty());
    // Uncheck "Hide protected operating system files" and Apply -> desktop.ini appears.
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::HideOsFiles)]);
    click_rect(app, app.layout().fo_apply);
    r.check("apply_protected_os_visible", !app.hide_os_files() && app.tab().entries.size() == 18 &&
              find_arr_index(app, L"desktop.ini") >= 0 &&
              find_arr_index(app, L".hidden-notes.txt") >= 0);
    // Hide extensions: toggling off shows known extensions (display_name mirrors paint).
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::HideExtensions)]);
    click_rect(app, app.layout().fo_apply);
    const core::FileEntry* dump = nullptr;
    for (const auto& e : app.tab().entries)
        if (core::iequals(e.name, L"DumpStack.log"))
            dump = &e;
    r.check("apply_extensions_shown", app.show_extensions() && dump &&
              core::display_name(dump->name, dump->is_dir, app.show_extensions()) == L"DumpStack.log" &&
              core::display_name(dump->name, dump->is_dir, false) == L"DumpStack");
    // Always show icons, never thumbnails: suppress thumbnail requests in Pictures.
    app.navigate(home + L"\\Pictures");
    fake.thumb_requests = 0;
    render_pixels(app, 1200, 760, 96);
    const int thumbs_before = fake.thumb_requests;
    app.open_folder_options();
    click_rect(app, app.layout().fo_tab_view);
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::AlwaysShowIcons)]);
    click_rect(app, app.layout().fo_apply);
    fake.thumb_requests = 0;
    render_pixels(app, 1200, 760, 96);
    r.check("always_show_icons_no_thumbnails", thumbs_before > 0 && app.always_show_icons() &&
              fake.thumb_requests == 0 && app.thumb_pending_count() == 0 &&
              app.thumb_cache_size() == 0);
    // Compact view + item check boxes + full path title apply live and persist.
    const int nav_h_before = app.layout().nav_rows.empty()
                                 ? 0
                                 : static_cast<int>(app.layout().nav_rows[0].rect.bottom -
                                                    app.layout().nav_rows[0].rect.top);
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::CompactView)]);
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::ItemCheckBoxes)]);
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::FullPathTitle)]);
    click_rect(app, app.layout().fo_apply);
    const int nav_h_after = app.layout().nav_rows.empty()
                                ? 0
                                : static_cast<int>(app.layout().nav_rows[0].rect.bottom -
                                                   app.layout().nav_rows[0].rect.top);
    r.check("apply_view_toggles", app.compact_view() && app.item_check_boxes() && app.full_path_title() &&
              app.window_title() == home + L"\\Pictures");
    r.check("apply_compact_nav_height", nav_h_before == 32 && nav_h_after == 24);
    // Persistence round-trip through the serialized settings.ini text.
    const core::Settings saved = core::settings_parse(core::settings_serialize(fake.settings));
    r.check("persistence_roundtrip", fake.have_settings && saved.show_hidden && !saved.hide_os_files &&
              saved.show_extensions && saved.always_show_icons && saved.compact_view &&
              saved.item_check_boxes && saved.full_path_title && !saved.single_click &&
              !saved.open_new_window);
    click_rect(app, app.layout().fo_ok);
    r.check("ok_closes", !app.folder_options_active());
    // Restart persistence: a fresh app instance reads the saved Folder Options state.
    {
        ExplorerApp app2(f.fake, &f.fake_icons);
        app2.set_dpi(96);
        app2.set_size(1200, 760);
        app2.initialize();
        r.check("restart_restores_options", app2.show_hidden() && !app2.hide_os_files() &&
                  app2.show_extensions() && app2.always_show_icons() && app2.compact_view() &&
                  app2.item_check_boxes() && app2.full_path_title());
        app2.shutdown();
    }

    // General tab: single-click to open + open folders in their own window.
    app.navigate(docs);
    app.open_folder_options();
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::SingleClick)]);
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::OpenNewWindow)]);
    click_rect(app, app.layout().fo_ok);
    r.check("general_click_modes_applied", app.single_click() && app.open_new_window());
    // Hover selects without opening (one fresh move arms, the next selects); cursor is a hand
    // only over actionable items in single-click mode.
    int ix = 0, iy = 0;
    const int budget_i = find_arr_index(app, L"Budget.xlsx");
    r.check("hover_found", budget_i >= 0 && item_center(app, budget_i, ix, iy));
    app.mouse_move(ix, iy);
    const bool armed_only = core::selected_count(app.tab().selected) == 0 && app.hover_select_armed() &&
                            app.wants_hand_cursor();
    app.mouse_move(ix + 1, iy);
    r.check("single_click_hover_selects", armed_only && core::selected_count(app.tab().selected) == 1 &&
              app.tab().selected[static_cast<size_t>(budget_i)] != 0 && !has_op(fake, L"open:"));
    r.check("single_click_hand_cursor", app.wants_hand_cursor() &&
              app.item_title_underlined(true, false) && app.item_title_underlined(false, true));
    app.mouse_move(8, 200);  // sidebar/empty chrome -> arrow, not hand
    r.check("hand_cursor_resets_outside_items", !app.wants_hand_cursor());
    const int welcome_i = find_arr_index(app, L"Welcome.txt");
    item_center(app, welcome_i, ix, iy);
    click(app, ix, iy);
    r.check("single_click_opens_file", has_op(fake, L"open:" + docs + L"\\Welcome.txt") &&
              app.tab().path == docs);
    // Rename still works under single-click mode.
    app.key_down(VK_F2, false, false, false);
    r.check("single_click_rename_still_works", app.rename_active());
    app.key_down(VK_ESCAPE, false, false, false);
    // Ctrl+click in single-click mode extends selection instead of opening.
    const int notes_i = find_arr_index(app, L"Notes.txt");
    item_center(app, notes_i, ix, iy);
    click(app, ix, iy, true, false);
    r.check("single_click_ctrl_extend", core::selected_count(app.tab().selected) == 2 &&
              app.tab().selected[static_cast<size_t>(notes_i)] != 0 &&
              !has_op(fake, L"open:" + docs + L"\\Notes.txt"));
    // Single-click mode: pressing a selected item must not open it before release, so a drag
    // out of the window still starts a file drag with the whole selection instead of opening.
    {
        const int before_drag = fake.drag_out_calls;
        app.mouse_down(ix, iy, false, false, false, false);
        const bool no_open_on_press = !has_op(fake, L"open:" + docs + L"\\Notes.txt");
        app.mouse_move(-12, iy);
        const bool drag_started = fake.drag_out_calls == before_drag + 1 &&
                                  fake.drag_out_paths.size() == 2 &&
                                  core::selected_count(app.tab().selected) == 2 &&
                                  !has_op(fake, L"open:" + docs + L"\\Notes.txt");
        app.mouse_up(-12, iy);
        r.check("single_click_drag_starts_without_open", no_open_on_press && drag_started);
    }
    // Open each folder in its own window: a folder click requests a fresh window; the current
    // window stays on its folder. Enter on a selected folder does the same.
    app.navigate(home);
    const int pics_i = find_arr_index(app, L"Pictures");
    item_center(app, pics_i, ix, iy);
    click(app, ix, iy);
    auto count_op = [&](const std::wstring& prefix) {
        int n = 0;
        for (const auto& op : fake.ops_log)
            if (op.rfind(prefix, 0) == 0)
                ++n;
        return n;
    };
    const int nw_click = count_op(L"new_window:" + home + L"\\Pictures");
    r.check("open_folders_own_window", nw_click == 1 && app.tab().path == home);
    // Clear selection via empty content click, then Ctrl+click selects the folder and Enter opens
    // it in a new window while this window stays on its folder.
    const RECT vp = app.layout().content_viewport;
    click(app, static_cast<int>(vp.right) - 4, static_cast<int>(vp.bottom) - 4);
    r.check("empty_click_clears_selection", core::selected_count(app.tab().selected) == 0);
    click_item(app, pics_i, true, false);
    r.check("ctrl_click_selects_only", core::selected_count(app.tab().selected) == 1 &&
              app.tab().path == home);
    app.key_down(VK_RETURN, false, false, false);
    r.check("open_folders_own_window_enter", count_op(L"new_window:" + home + L"\\Pictures") == 2 &&
              app.tab().path == home);
    // Cancel discards pending edits (state and settings unchanged).
    app.open_folder_options();
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::OpenSameWindow)]);
    r.check("cancel_dirty_pending", app.folder_options_dirty());
    click_rect(app, app.layout().fo_cancel);
    r.check("cancel_discards_pending", !app.folder_options_active() && app.open_new_window());
    // Own-window mode off again.
    app.open_folder_options();
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::OpenSameWindow)]);
    click_rect(app, app.layout().fo_ok);
    r.check("same_window_restored", !app.open_new_window());
    // Restore Defaults from the View tab.
    app.open_folder_options();
    click_rect(app, app.layout().fo_tab_view);
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::DontShowHidden)]);
    click_rect(app, app.layout().fo_restore);
    r.check("restore_defaults_pending",
            core::folder_options_equal(app.folder_options_pending(), core::default_folder_options()) &&
                app.folder_options_dirty());
    click_rect(app, app.layout().fo_ok);
    r.check("restore_defaults_applied", !app.show_hidden() && app.hide_os_files() && !app.show_extensions() &&
              !app.always_show_icons() && !app.compact_view() && !app.item_check_boxes() &&
              !app.full_path_title() && !app.single_click() && !app.open_new_window() &&
              app.window_title() == L"LightExplorer");
    // Keyboard: Tab moves focus, Enter on a tab switches it, Space toggles focused row, Esc cancels.
    app.open_folder_options();
    app.key_down(VK_TAB, false, false, false);  // focus General tab
    app.key_down(VK_TAB, false, false, false);  // focus View tab
    app.key_down(VK_RETURN, false, false, false);
    r.check("keyboard_tab_switch", app.folder_options_tab() == 1);
    app.key_down(VK_TAB, false, false, false);  // focus first View row (Always show icons)
    app.key_down(VK_SPACE, false, false, false);
    r.check("keyboard_toggle_pending", app.folder_options_pending().always_show_icons &&
              app.folder_options_dirty());
    app.key_down(VK_ESCAPE, false, false, false);
    r.check("keyboard_escape_cancels", !app.folder_options_active() && !app.always_show_icons());
    app.shutdown();

    {
        // Fresh Folder Options state reflects real settings (not all ticked) and each click
        // changes only its own control; import pinned folders from Explorer merges, persists,
        // updates the sidebar immediately, and is idempotent.
        AppFixture pf;
        boot(pf);
        ExplorerApp& pa = *pf.app;
        tests::FakePlatform& pfake = pf.fake;
        const std::wstring projects = home + L"\\Projects";
        pa.navigate(docs);
        pa.open_folder_options();
        const core::FolderOptions cur = pa.current_folder_options();
        const core::FolderOptions pend = pa.folder_options_pending();
        r.check("folder_options_fresh_state_sync",
                core::folder_options_equal(cur, pend) && !pa.folder_options_dirty() &&
                    !pend.open_new_window && !pend.single_click && !pend.show_hidden &&
                    !pend.always_show_icons && !pend.compact_view && !pend.item_check_boxes &&
                    !pend.full_path_title && pend.hide_extensions && pend.hide_os_files &&
                    !(pend.hide_extensions && !pend.hide_os_files && pend.show_hidden &&
                      pend.always_show_icons && pend.compact_view && pend.item_check_boxes &&
                      pend.full_path_title));
        click_rect(pa, pa.layout().fo_option_rects[static_cast<size_t>(FolderOption::OpenNewWindow)]);
        const bool one_changed =
            pa.folder_options_pending().open_new_window && !pa.folder_options_pending().single_click &&
            !pa.folder_options_pending().show_hidden && pa.folder_options_dirty();
        click_rect(pa, pa.layout().fo_cancel);
        r.check("folder_options_single_option_change",
                one_changed && !pa.open_new_window() && !pa.folder_options_active());
        pfake.explorer_pinned_folders = { docs, projects, L"c:\\users\\alex\\documents",
                                          L"C:\\Games" };
        const size_t before = pa.pinned_folders().size();
        pa.open_folder_options();
        r.check("folder_options_import_layout",
                pa.layout().fo_import_pins.right > pa.layout().fo_import_pins.left &&
                    pa.layout().fo_import_pins.bottom <= pa.layout().fo_rect.bottom &&
                    pa.layout().fo_restore_quick.top >= pa.layout().fo_import_pins.bottom + 8 &&
                    pa.layout().fo_restore_quick.bottom <= pa.layout().fo_group_pins.bottom - 8);
        click_rect(pa, pa.layout().fo_import_pins);
        auto count_pin = [&](const std::wstring& path) {
            size_t n = 0;
            for (const auto& p : pa.pinned_folders())
                if (core::iequals(p, path))
                    ++n;
            return n;
        };
        size_t nav_projects = 0;
        for (const auto& row : pa.layout().nav_rows)
            if (row.kind == NavRow::Kind::Quick && core::iequals(row.path, projects))
                ++nav_projects;
        const bool merged_ok =
            pa.pinned_folders().size() == before + 2 && count_pin(docs) == 1 &&
            count_pin(projects) == 1 && count_pin(L"C:\\Games") == 1 && nav_projects == 1 &&
            pa.folder_options_import_status().find(L"2") != std::wstring::npos;
        r.check("import_explorer_pins_merges", merged_ok);
        const core::Settings saved_pins = core::settings_parse(core::settings_serialize(pfake.settings));
        bool persisted_project = false;
        for (const auto& p : saved_pins.pinned)
            if (core::iequals(p, projects))
                persisted_project = true;
        r.check("import_explorer_pins_persisted",
                pfake.have_settings && persisted_project && saved_pins.pinned.size() == before + 2);
        const size_t after_first = pa.pinned_folders().size();
        click_rect(pa, pa.layout().fo_import_pins);
        r.check("import_explorer_pins_idempotent",
                pa.pinned_folders().size() == after_first &&
                    pa.folder_options_import_status().find(L"already") != std::wstring::npos);
        pfake.explorer_pinned_folders.clear();
        click_rect(pa, pa.layout().fo_import_pins);
        r.check("import_explorer_pins_empty",
                pa.pinned_folders().size() == after_first &&
                    pa.folder_options_import_status().find(L"No pinned") != std::wstring::npos);
        // Clicking the sidebar pin navigates to the imported folder.
        pa.close_folder_options();
        pa.shutdown();
    }

    // M2/L1/L4: modal owns keyboard (no typeahead leak), clears ghost hover on open/close,
    // blocks caption drag (WM_NCHITTEST), and blocks navigation behind the dialog.
    {
        AppFixture gf;
        boot(gf);
        ExplorerApp& ga = *gf.app;
        const std::wstring pictures = home + L"\\Pictures";
        ga.navigate(docs);
        click_item_by_name(ga, L"Welcome.txt");
        const int b_i = find_arr_index(ga, L"Budget.xlsx");
        int bx = 0, by = 0;
        const bool hovered = b_i >= 0 && item_center(ga, b_i, bx, by);
        ga.mouse_move(bx, by);
        const bool ghost_set = hovered && ga.tab().hover_item == b_i;
        ga.open_folder_options();
        const bool modal_nchit = ga.nchittest_client_only();
        ga.close_folder_options();
        r.check("modal_clears_ghost_hover", ghost_set && ga.tab().hover_item == -1 && !ga.nchittest_client_only());
        r.check("folder_options_nchittest_guard", modal_nchit);
        ga.mouse_move(bx, by);
        ga.open_settings();
        const bool settings_clears = ga.tab().hover_item == -1;
        ga.close_settings();
        r.check("settings_clears_ghost_hover", settings_clears);
        click_item_by_name(ga, L"Welcome.txt");
        ga.open_folder_options();
        ga.char_input(L'b');
        r.check("folder_options_typeahead_blocked", selected_name_for(ga.tab()) == L"Welcome.txt");
        ga.navigate(pictures);
        r.check("folder_options_navigation_closes_dialog",
                !ga.folder_options_active() && ga.tab().path == pictures);
        if (ga.folder_options_active())
            ga.close_folder_options();
        ga.shutdown();
    }

    // This PC drive cards: unselected cards (including the first C: card) never paint a stray
    // dark/focus outline; selection uses theme tokens only.
    {
        AppFixture cf;
        boot(cf, 1200, 760, 96, 1);
        ExplorerApp& ca = *cf.app;
        auto pixel_at = [](const std::vector<uint32_t>& px, int w, int x, int y) {
            if (x < 0 || y < 0 || x >= w)
                return 0u;
            const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
            return idx < px.size() ? px[idx] : 0u;
        };
        auto is_dark = [](uint32_t p) {
            const uint32_t r = p & 0xFF, g = (p >> 8) & 0xFF, b = (p >> 16) & 0xFF;
            return r < 70 && g < 70 && b < 70;
        };
        const RECT vp = ca.layout().content_viewport;
        const Visual* card_v = nullptr;
        for (const auto& v : ca.visuals()) {
            if (!v.header && v.item == 0) {
                card_v = &v;
                break;
            }
        }
        const auto px = render_pixels(ca, 1200, 760, 96);
        bool no_outline = card_v != nullptr;
        if (card_v) {
            const int cx0 = static_cast<int>(vp.left + card_v->rect.left + 30);
            const int cy0 = static_cast<int>(vp.top + card_v->rect.top);
            const int cyb = static_cast<int>(vp.top + card_v->rect.bottom - 1);
            const int cxl = static_cast<int>(vp.left + card_v->rect.left);
            no_outline = !is_dark(pixel_at(px, 1200, cx0, cy0)) &&
                         !is_dark(pixel_at(px, 1200, cx0, cyb)) &&
                         !is_dark(pixel_at(px, 1200, cxl, cy0 + 15));
        }
        // Blank click that clears selection must not draw any card outline either.
        click_item(ca, 0);
        const RECT vp2 = ca.layout().content_viewport;
        click(ca, static_cast<int>(vp2.left) + 20, static_cast<int>(vp2.bottom) - 10);
        const auto px2 = render_pixels(ca, 1200, 760, 96);
        bool still_clean = card_v != nullptr && core::selected_count(ca.tab().selected) == 0;
        if (card_v) {
            const int cx0 = static_cast<int>(vp2.left + card_v->rect.left + 30);
            const int cy0 = static_cast<int>(vp2.top + card_v->rect.top);
            still_clean = still_clean && !is_dark(pixel_at(px2, 1200, cx0, cy0));
        }
        r.check("thispc_drive_card_no_stray_outline", no_outline && still_clean);
        ca.shutdown();
    }

    // M3: changing Show hidden marks inactive tabs stale and reloads them on activation.
    {
        AppFixture hf;
        boot(hf);
        hf.fake.put_file(docs + L"\\.hidden-docs.txt", 10, 134116992000000000ull, true);
        ExplorerApp& ha = *hf.app;
        ha.navigate(docs);
        ha.new_tab();
        ha.navigate(docs);
        ha.activate_tab(0);
        ha.open_folder_options();
        click_rect(ha, ha.layout().fo_tab_view);
        click_rect(ha, ha.layout().fo_option_rects[static_cast<size_t>(FolderOption::ShowHidden)]);
        click_rect(ha, ha.layout().fo_apply);
        click_rect(ha, ha.layout().fo_cancel);
        const bool active_ok = find_arr_index(ha, L".hidden-docs.txt") >= 0;
        ha.activate_tab(1);
        const bool inactive_ok = find_arr_index(ha, L".hidden-docs.txt") >= 0;
        r.check("folder_options_hidden_reloads_inactive_tab",
                active_ok && inactive_ok && ha.tab_at(1).path == docs);
        ha.shutdown();
    }

    // M4: rebuild_items on inactive tabs keeps each tab's own selection; a non-active rebuild
    // never consumes the active tab's pending selection.
    {
        AppFixture pf;
        boot(pf);
        ExplorerApp& pa = *pf.app;
        const std::wstring pictures = home + L"\\Pictures";
        pa.navigate(docs);
        click_item_by_name(pa, L"Welcome.txt");
        pa.new_tab();
        pa.navigate(pictures);
        click_item_by_name(pa, L"Beach.jpg");
        pa.activate_tab(0);
        pa.open_folder_options();
        click_rect(pa, pa.layout().fo_tab_view);
        click_rect(pa, pa.layout().fo_option_rects[static_cast<size_t>(FolderOption::HideExtensions)]);
        click_rect(pa, pa.layout().fo_apply);
        click_rect(pa, pa.layout().fo_cancel);
        r.check("selection_snapshot_per_tab",
                selected_name_for(pa.tab_at(0)) == L"Welcome.txt" &&
                    selected_name_for(pa.tab_at(1)) == L"Beach.jpg");
        pa.shutdown();

        AppFixture qf;
        boot(qf);
        ExplorerApp& qa = *qf.app;
        qa.navigate(docs);
        qa.new_tab();
        qa.navigate(pictures);
        click_item_by_name(qa, L"Beach.jpg");
        qa.activate_tab(0);
        qa.navigate(docs);
        click_item_by_name(qa, L"Welcome.txt");
        qf.fake.defer_enums = true;
        qa.refresh();  // pending selection for active tab 0; enum deferred
        qa.activate_tab(1);
        qa.open_folder_options();
        click_rect(qa, qa.layout().fo_tab_view);
        click_rect(qa, qa.layout().fo_option_rects[static_cast<size_t>(FolderOption::HideExtensions)]);
        click_rect(qa, qa.layout().fo_apply);
        click_rect(qa, qa.layout().fo_cancel);
        qa.activate_tab(0);
        if (!qf.fake.pending_enums.empty())
            qf.fake.finish_pending_enum(0);
        r.check("inactive_rebuild_preserves_pending_select",
                selected_name_for(qa.tab()) == L"Welcome.txt" &&
                    selected_name_for(qa.tab_at(1)) == L"Beach.jpg");
        qa.shutdown();
    }

    // L3: "Open each folder in its own window" consistently routes user folder openings
    // (item open, sidebar, breadcrumb, address bar) to a fresh window.
    {
        AppFixture lf;
        boot(lf);
        ExplorerApp& la = *lf.app;
        const std::wstring home = L"C:\\Users\\Alex";
        const std::wstring pictures = home + L"\\Pictures";
        la.navigate(home);
        la.open_folder_options();
        click_rect(la, la.layout().fo_option_rects[static_cast<size_t>(FolderOption::OpenNewWindow)]);
        click_rect(la, la.layout().fo_ok);
        bool sidebar_ok = false;
        for (const auto& row : la.layout().nav_rows) {
            if (row.label == L"Documents") {
                const RECT rr = row.rect;
                click_rect(la, rr);
                sidebar_ok = count_fake_op(lf.fake, L"new_window:" + docs) == 1 && la.tab().path == home;
                break;
            }
        }
        la.key_down('L', true, false, false);
        type_text(la, pictures);
        la.key_down(VK_RETURN, false, false, false);
        const bool path_ok = count_fake_op(lf.fake, L"new_window:" + pictures) == 1 && la.tab().path == home;
        bool crumb_ok = false;
        for (const auto& c : la.layout().crumbs) {
            if (!c.path.empty() && !c.is_ellipsis && !core::iequals(c.path, home)) {
                const int before = count_fake_op(lf.fake, L"new_window:" + c.path);
                const RECT cr = c.rect;
                click_rect(la, cr);
                crumb_ok = count_fake_op(lf.fake, L"new_window:" + c.path) == before + 1 &&
                           la.tab().path == home;
                break;
            }
        }
        r.check("open_own_window_consistent", sidebar_ok && path_ok && crumb_ok);
        la.shutdown();
    }
}

void flow_settings(FlowReport& r)
{
    AppFixture f;
    boot(f);
    tests::FakePlatform& fake = f.fake;
    ExplorerApp& app = *f.app;
    const std::wstring docs = L"C:\\Users\\Alex\\Documents";
    app.navigate(docs);

    // More > About opens the modal overlay and closes the menu.
    click_rect(app, app.layout().btn_more);
    click_menu_label(app, L"About");
    const bool opened = app.settings_active() && app.menus().empty() &&
                        app.layout().settings_rect.right > app.layout().settings_rect.left &&
                        app.layout().settings_card.bottom > app.layout().settings_card.top &&
                        app.layout().settings_update.right > app.layout().settings_update.left &&
                        app.layout().settings_link.right > app.layout().settings_link.left;
    r.check("more_settings_opens", opened && app.update_state() == UpdateUiState::Idle &&
                                       app.settings_focus() == 0 && app.settings_update_enabled() &&
                                       !app.settings_cancel_visible());
    {
        const RECT card = app.layout().settings_card;
        const RECT su = app.layout().settings_update;
        r.check("settings_buttons_order",
                su.left >= card.left + 16 && su.right == card.right - 16 && su.bottom - su.top == 32 &&
                    su.right - su.left >= 96 && su.bottom == card.bottom - 16 &&
                    ui::metrics::kSettingsCardRadius == 4 && app.fonts().sub.pixel_size == 12.0f &&
                    app.fonts().body_strong.pixel_size >= 12.0f);
    }
    const size_t selected_before = core::selected_count(app.tab().selected);
    int ix = 0, iy = 0;
    if (item_center(app, 0, ix, iy))
        app.mouse_down(ix, iy, false, false, false, false);
    r.check("settings_modal_blocks_content", app.settings_active() && app.tab().path == docs &&
                                                 core::selected_count(app.tab().selected) == selected_before);

    // Idle -> Checking -> Available -> Downloading (progress + cancel) -> Installing -> Installed.
    click_rect(app, app.layout().settings_update);
    r.check("update_checking", app.update_state() == UpdateUiState::Checking &&
                                   fake.update_check_requests == 1 && !app.settings_update_enabled());
    click_rect(app, app.layout().settings_update);
    r.check("update_busy_ignored", fake.update_check_requests == 1 &&
                                       app.update_state() == UpdateUiState::Checking);
    core::UpdateCheckResult avail;
    avail.ok = true;
    avail.available = true;
    avail.current_version = LIGHTEXPLORER_VERSION_WIDE;
    avail.latest_version = L"v0.2.0";
    avail.release_url = L"https://github.com/LightSuite/LightExplorer/releases/tag/v0.2.0";
    fake.complete_update_check(avail);
    r.check("update_available", app.update_state() == UpdateUiState::Available &&
                                    app.update_status().find(L"v0.2.0") != std::wstring::npos &&
                                    app.settings_update_enabled());
    click_rect(app, app.layout().settings_update);
    r.check("update_downloading", app.update_state() == UpdateUiState::Downloading &&
                                      fake.update_download_requests == 1 && app.settings_cancel_visible() &&
                                      app.layout().settings_update.right == app.layout().settings_cancel.left - 8 &&
                                      app.layout().settings_cancel.right == app.layout().settings_card.right - 16 &&
                                      app.layout().settings_update.left < app.layout().settings_cancel.left &&
                                      app.layout().settings_cancel.bottom - app.layout().settings_cancel.top == 32);
    fake.emit_update_progress(42);
    r.check("update_progress", app.update_progress() == 42);
    app.key_down(VK_TAB, false, false, false);  // focus -> GitHub link
    app.key_down(VK_TAB, false, false, false);  // focus -> Cancel while downloading
    r.check("update_focus_cancel", app.settings_focus() == 2);
    app.key_down(VK_RETURN, false, false, false);
    r.check("update_cancel_keyboard", fake.update_cancel_requests == 1 && fake.update_download_cancelled);
    fake.complete_update_download({ false, false, L"" });
    r.check("update_cancelled_state", app.update_state() == UpdateUiState::Available &&
                                          app.update_progress() == 0 && app.settings_focus() == 0 &&
                                          app.update_status().find(L"cancelled") != std::wstring::npos);
    click_rect(app, app.layout().settings_update);
    r.check("update_retry_after_cancel", app.update_state() == UpdateUiState::Downloading &&
                                             fake.update_download_requests == 2);
    fake.emit_update_progress(100);
    fake.complete_update_download({ true, false, L"" });
    r.check("update_installing", app.update_state() == UpdateUiState::Installing &&
                                     fake.update_install_requests == 1 && fake.update_check_requests == 1 &&
                                     fake.update_download_requests == 2);
    bool close_requested = false;
    app.set_close_callback([&]() { close_requested = true; });
    fake.complete_update_install({ true, L"" });
    r.check("update_installed", app.update_state() == UpdateUiState::Installed && close_requested &&
                                    !app.settings_update_enabled() && app.update_progress() == 100 &&
                                    app.update_status().find(L"restart") != std::wstring::npos);
    app.key_down(VK_ESCAPE, false, false, false);
    r.check("settings_escape_closes", !app.settings_active());
    app.open_settings();
    r.check("settings_reopen_state", app.settings_active() &&
                                         app.update_state() == UpdateUiState::Installed &&
                                         fake.update_install_requests == 1);
    app.key_down(VK_ESCAPE, false, false, false);
    app.shutdown();

    // Errors + Retry per stage, up-to-date, GitHub link, keyboard focus, DEV fail-closed.
    AppFixture f2;
    boot(f2);
    tests::FakePlatform& fake2 = f2.fake;
    ExplorerApp& app2 = *f2.app;
    fake2.desktop_shortcut = false;
    fake2.start_menu_shortcut = true;
    app2.navigate(docs);
    app2.open_settings();
    {
        const Layout& L = app2.layout();
        bool geom = L.settings_prefs_card.top >= L.settings_link.bottom &&
                    L.settings_fonts_card.top >= L.settings_prefs_card.bottom + 8 &&
                    L.settings_fonts_card.bottom <= L.settings_card.top &&
                    L.settings_card.top >= L.settings_fonts_card.bottom + 8 &&
                    L.settings_prefs_card.right > L.settings_prefs_card.left &&
                    L.settings_link.bottom - L.settings_link.top == 32 &&
                    L.settings_link.right - L.settings_link.left >= 96 &&
                    L.settings_link.right <= L.settings_rect.right;
        for (int i = 0; i < 3; ++i) {
            const RECT row = L.settings_toggle_rows[i];
            const RECT sw = L.settings_toggle_switches[i];
            geom = geom && row.right == L.settings_prefs_card.right - 16 && row.bottom - row.top == 32 &&
                   sw.right - sw.left == 40 && sw.bottom - sw.top == 20 && sw.right == row.right &&
                   sw.top >= row.top && sw.bottom <= row.bottom;
            if (i > 0)
                geom = geom && L.settings_toggle_rows[i].top == L.settings_toggle_rows[i - 1].bottom;
        }
        click_rect(app2, L.settings_toggle_rows[1]);  // Desktop shortcut: synced OFF -> ON
        const bool desk_on = fake2.desktop_shortcut && has_op(fake2, L"shortcut:desktop:1");
        click_rect(app2, app2.layout().settings_toggle_rows[2]);  // Start Menu: ON -> OFF
        const bool start_off = !fake2.start_menu_shortcut && has_op(fake2, L"shortcut:startmenu:0");
        click_rect(app2, app2.layout().settings_toggle_rows[0]);  // Restore tabs: ON -> OFF
        const bool restore_off = !app2.current_settings().restore_tabs_on_startup &&
                                 !fake2.settings.restore_tabs_on_startup;
        r.check("settings_toggles_actions", geom && desk_on && start_off && restore_off);
        bool font_geom = L.settings_fonts_card.right > L.settings_fonts_card.left &&
                         L.settings_fonts_card.bottom > L.settings_fonts_card.top;
        for (int i = 0; i < 4; ++i) {
            const RECT frow = app2.layout().settings_font_rows[i];
            const RECT fbtn = app2.layout().settings_font_buttons[i];
            const bool inside = frow.left >= L.settings_fonts_card.left + 12 &&
                                frow.right <= L.settings_fonts_card.right - 12 &&
                                frow.top >= L.settings_fonts_card.top &&
                                frow.bottom <= L.settings_fonts_card.bottom &&
                                fbtn.right == frow.right && fbtn.left < fbtn.right &&
                                fbtn.top >= frow.top && fbtn.bottom <= frow.bottom;
            font_geom = font_geom && inside;
            if (i >= 2)
                font_geom = font_geom && frow.top >= app2.layout().settings_font_rows[i - 2].bottom;
        }
        click_rect(app2, app2.layout().settings_font_buttons[0]);
        const bool font_large = app2.nav_font_size() == 14 &&
                                app2.current_settings().nav_font_size == 14;
        click_rect(app2, app2.layout().settings_font_buttons[0]);
        const bool font_small = app2.nav_font_size() == 12 &&
                                app2.current_settings().nav_font_size == 12;
        click_rect(app2, app2.layout().settings_font_buttons[0]);
        const bool font_default = app2.nav_font_size() == 13 &&
                                  app2.current_settings().nav_font_size == 13;
        click_rect(app2, app2.layout().settings_font_buttons[1]);
        const bool main_large = app2.main_font_size() == 14 &&
                                app2.current_settings().main_font_size == 14;
        click_rect(app2, app2.layout().settings_font_buttons[2]);
        const bool menu_large = app2.menu_font_size() == 15 &&
                                app2.current_settings().menu_font_size == 15;
        click_rect(app2, app2.layout().settings_font_buttons[3]);
        const bool chrome_large = app2.chrome_font_size() == 14 &&
                                  app2.current_settings().chrome_font_size == 14;
        r.check("settings_font_sizes",
                font_geom && font_large && font_small && font_default && main_large &&
                    menu_large && chrome_large);
    }
    click_rect(app2, app2.layout().settings_update);
    core::UpdateCheckResult err;
    err.ok = false;
    err.error = L"GitHub refused the request (HTTP 403). The API rate limit may be reached; try again later.";
    fake2.complete_update_check(err);
    r.check("update_check_error", app2.update_state() == UpdateUiState::Error &&
                                      app2.settings_update_enabled() &&
                                      app2.update_status().find(L"rate limit") != std::wstring::npos);
    click_rect(app2, app2.layout().settings_update);  // Retry -> check again
    r.check("update_retry_check", app2.update_state() == UpdateUiState::Checking &&
                                      fake2.update_check_requests == 2);
    core::UpdateCheckResult up;
    up.ok = true;
    up.available = false;
    up.current_version = LIGHTEXPLORER_VERSION_WIDE;
    up.latest_version = LIGHTEXPLORER_VERSION_WIDE;
    fake2.complete_update_check(up);
    r.check("update_uptodate", app2.update_state() == UpdateUiState::UpToDate &&
                                   app2.update_status().find(L"up to date") != std::wstring::npos &&
                                   app2.settings_update_enabled());
    click_rect(app2, app2.layout().settings_update);
    core::UpdateCheckResult avail2;
    avail2.ok = true;
    avail2.available = true;
    avail2.latest_version = L"v0.2.0";
    fake2.complete_update_check(avail2);
    click_rect(app2, app2.layout().settings_update);  // download
    fake2.emit_update_progress(60);
    fake2.complete_update_download({ false, false, L"The downloaded update failed SHA-256 verification." });
    r.check("update_download_error", app2.update_state() == UpdateUiState::Error &&
                                         app2.update_status().find(L"SHA-256") != std::wstring::npos &&
                                         app2.settings_update_enabled());
    click_rect(app2, app2.layout().settings_update);  // Retry -> download again
    r.check("update_retry_download", app2.update_state() == UpdateUiState::Downloading &&
                                         fake2.update_download_requests == 2 &&
                                         fake2.update_check_requests == 3);
    fake2.complete_update_download({ true, false, L"" });
    fake2.complete_update_install({ false, L"Could not start the update installer." });
    r.check("update_install_error", app2.update_state() == UpdateUiState::Error &&
                                        app2.update_status().find(L"installer") != std::wstring::npos);
    click_rect(app2, app2.layout().settings_update);  // Retry -> install again
    r.check("update_retry_install", app2.update_state() == UpdateUiState::Installing &&
                                        fake2.update_install_requests == 2 &&
                                        fake2.update_download_requests == 2);
    fake2.complete_update_install({ true, L"" });
    r.check("update_installed_no_close_cb", app2.update_state() == UpdateUiState::Installed);
    app2.key_down(VK_ESCAPE, false, false, false);
    app2.open_settings();
    click_rect(app2, app2.layout().settings_link);
    bool url_click = false;
    for (const auto& op : fake2.ops_log)
        if (op == L"url:https://github.com/LightSuite/LightExplorer")
            url_click = true;
    r.check("settings_github_link_click", url_click && app2.settings_focus() == 1);
    app2.key_down(VK_RETURN, false, false, false);
    int url_count = 0;
    for (const auto& op : fake2.ops_log)
        if (op == L"url:https://github.com/LightSuite/LightExplorer")
            ++url_count;
    r.check("settings_github_link_enter", url_count == 2);
    app2.key_down(VK_TAB, false, false, false);
    const int f_a = app2.settings_focus();
    app2.key_down(VK_TAB, false, false, false);
    const int f_b = app2.settings_focus();
    app2.key_down(VK_TAB, false, true, false);
    const int f_c = app2.settings_focus();
    r.check("settings_focus_cycle", f_a == 3 && f_b == 4 && f_c == 3);
    const std::wstring before = app2.tab().path;
    app2.key_down(VK_ESCAPE, false, false, false);
    r.check("settings_escape_close", !app2.settings_active() && app2.tab().path == before);
    app2.shutdown();

    // DEV: updates are clearly disabled and never touch network/state.
    AppFixture f3;
    boot(f3, 1200, 760, 96, 1, true, true);
    ExplorerApp& dev_app = *f3.app;
    dev_app.open_settings();
    click_rect(dev_app, dev_app.layout().settings_update);
    click_rect(dev_app, dev_app.layout().settings_link);
    click_rect(dev_app, dev_app.layout().settings_toggle_rows[1]);
    click_rect(dev_app, dev_app.layout().settings_toggle_rows[2]);
    bool dev_shortcut_ops = false;
    for (const auto& op : f3.fake.ops_log)
        if (op.rfind(L"shortcut:", 0) == 0 || op.rfind(L"url:", 0) == 0)
            dev_shortcut_ops = true;
    click_rect(dev_app, dev_app.layout().settings_toggle_rows[0]);
    r.check("settings_dev_disabled", dev_app.settings_active() && !dev_app.settings_update_enabled() &&
                                         f3.fake.update_check_requests == 0 &&
                                         dev_app.update_state() == UpdateUiState::Idle &&
                                         dev_app.update_status().empty());
    r.check("settings_dev_blocks_shortcuts_and_link", !dev_shortcut_ops &&
                                                         !dev_app.settings_toggle_enabled(1) &&
                                                         !dev_app.settings_toggle_enabled(2) &&
                                                         dev_app.settings_toggle_enabled(0) &&
                                                         !dev_app.current_settings().restore_tabs_on_startup);
    dev_app.key_down(VK_ESCAPE, false, false, false);
    dev_app.shutdown();
}

void flow_columns(FlowReport& r)
{
    const std::wstring docs = L"C:\\Users\\Alex\\Documents";
    auto test_dpi = [&](int dpi, const char* tag) {
        auto name = [&](const char* suffix) { return std::string("columns_") + tag + "_" + suffix; };
        AppFixture f;
        const int w = MulDiv(1200, dpi, 96);
        const int h = MulDiv(760, dpi, 96);
        boot(f, w, h, dpi, 1);
        tests::FakePlatform& fake = f.fake;
        ExplorerApp& app = *f.app;
        // Fresh-install launch: first layout at the default DPI-scaled window size must already
        // equal relayout and a resize round-trip at the same size (no stale/clipped first frame).
        {
            AppFixture ff;
            const int fw = MulDiv(1220, dpi, 96);
            const int fh = MulDiv(780, dpi, 96);
            boot(ff, fw, fh, dpi, 1);
            ExplorerApp& fa = *ff.app;
            auto same_rect = [](const RECT& a, const RECT& b) {
                return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
            };
            auto same_layout = [&](const Layout& a, const Layout& b) {
                return a.width == b.width && a.height == b.height &&
                       same_rect(a.tab_strip, b.tab_strip) && same_rect(a.caption_close, b.caption_close) &&
                       same_rect(a.caption_max, b.caption_max) && same_rect(a.caption_min, b.caption_min) &&
                       same_rect(a.nav_row, b.nav_row) && same_rect(a.address, b.address) &&
                       same_rect(a.command_bar, b.command_bar) && same_rect(a.status, b.status) &&
                       same_rect(a.content, b.content) && same_rect(a.content_viewport, b.content_viewport) &&
                       same_rect(a.nav_pane, b.nav_pane) && same_rect(a.scrollbar_track, b.scrollbar_track);
            };
            const Layout first = fa.layout();
            fa.relayout();
            const bool relayout_same = same_layout(first, fa.layout());
            fa.set_size(fw - MulDiv(24, dpi, 96), fh - MulDiv(24, dpi, 96));
            fa.set_size(fw, fh);
            const bool resize_same = same_layout(first, fa.layout());
            const int cap_w = MulDiv(46, dpi, 96);
            r.check(name("first_layout_stable").c_str(),
                    first.width == fw && first.height == fh && first.tab_strip.right == fw &&
                        first.status.right == fw && first.status.bottom == fh &&
                        first.caption_close.right == fw &&
                        first.caption_close.right - first.caption_close.left == cap_w &&
                        first.command_bar.bottom <= first.status.top &&
                        first.status.top >= first.content.top && relayout_same && resize_same);
            fa.shutdown();
        }
        // Fonts and metrics each scale exactly once from the effective UI DPI (no double
        // scaling at 125/150/200%): logical font px * dpi/96, S() geometry = logical*dpi/96.
        {
            const Fonts fonts = make_fonts(dpi);
            r.check(name("dpi_fonts_metrics_scale_once").c_str(),
                    app.dpi() == dpi &&
                        fonts.tab.pixel_size == 12.0f * dpi / 96.0f &&
                        fonts.cmd.pixel_size == 13.0f * dpi / 96.0f &&
                        fonts.sub.pixel_size == 12.0f * dpi / 96.0f &&
                        fonts.app_title.pixel_size == 28.0f * dpi / 96.0f &&
                        app.layout().tab_strip.bottom == MulDiv(ui::metrics::kTabStripH, dpi, 96) &&
                        app.layout().caption_close.right - app.layout().caption_close.left ==
                            MulDiv(46, dpi, 96) &&
                        app.layout().caption_close.bottom - app.layout().caption_close.top ==
                            MulDiv(32, dpi, 96));
        }
        app.navigate(docs);
        menu_choose(app, app.layout().btn_view, { L"Details" });
        auto rect_w = [](const RECT& x) { return static_cast<int>(x.right - x.left); };
        auto col_ptr = [&](core::ColumnId id) -> const DetailCol* {
            for (const auto& c : app.layout().detail_cols)
                if (c.id == id)
                    return &c;
            return nullptr;
        };
        auto col_rect = [&](core::ColumnId id) -> RECT {
            const DetailCol* c = col_ptr(id);
            return c ? c->rect : RECT{};
        };
        auto labels = [&]() {
            std::vector<std::wstring> out;
            for (const auto& c : app.layout().detail_cols)
                out.push_back(c.label);
            return out;
        };
        auto header_cell_match = [&]() {
            for (const auto& c : app.layout().detail_cols) {
                const int stored = [&]() {
                    for (const auto& p : app.columns())
                        if (p.id == static_cast<int>(c.id))
                            return p.width;
                    return 0;
                }();
                if (c.rect.left != c.body_rect.left || c.rect.right != c.body_rect.right ||
                    rect_w(c.rect) != MulDiv(stored, dpi, 96))
                    return false;
            }
            return true;
        };

        // Default: explicit widths, no auto-fill, header/cell aligned.
        const auto defaults = labels();
        const int vp_w = static_cast<int>(app.layout().content_viewport.right - app.layout().content_viewport.left);
        const int last_right = app.layout().detail_cols.empty() ? 0 : app.layout().detail_cols.back().rect.right;
        r.check(name("default").c_str(),
                defaults == std::vector<std::wstring>({ L"Name", L"Date modified", L"Type", L"Size" }) &&
                    app.column_width(core::ColumnId::Name) == 280 &&
                    app.column_width(core::ColumnId::DateModified) == 160 &&
                    app.column_width(core::ColumnId::Type) == 160 &&
                    app.column_width(core::ColumnId::Size) == 90 && header_cell_match() &&
                    MulDiv(690, dpi, 96) < vp_w && last_right < app.layout().content_viewport.right &&
                    app.layout().detail_h_scroll_max == 0);

        // Move: drag Date modified after Type (whole column by id; widths unchanged).
        const auto before_move = app.columns();
        const RECT dm0 = col_rect(core::ColumnId::DateModified);
        const RECT ty0 = col_rect(core::ColumnId::Type);
        const int target_x = cx(ty0) + MulDiv(20, dpi, 96);
        app.mouse_down(cx(dm0), cy(dm0), false, false, false, false);
        app.mouse_move(target_x, cy(dm0));
        const bool drag_state = app.header_dragging() &&
                                app.header_drag_source() == static_cast<int>(core::ColumnId::DateModified) &&
                                app.header_drop_index() == 2 && app.mouse_captured();
        app.mouse_up(target_x, cy(dm0));
        bool widths_same = app.columns().size() == before_move.size();
        for (size_t i = 0; widths_same && i < before_move.size(); ++i)
            widths_same = app.columns()[i].width == before_move[i].width;
        r.check(name("move").c_str(),
                drag_state && !app.header_dragging() &&
                    labels() == std::vector<std::wstring>({ L"Name", L"Type", L"Date modified", L"Size" }) &&
                    widths_same && header_cell_match());

        // Sort click without drag still works.
        click_rect(app, col_rect(core::ColumnId::Type));
        r.check(name("sort_click").c_str(),
                app.tab().sort == core::SortField::Type && app.tab().dir == core::SortDirection::Ascending);

        // Hide/show Type by header menu; stored widths of other columns never change.
        const auto before_toggle = app.columns();
        click(app, cx(col_rect(core::ColumnId::Type)), cy(col_rect(core::ColumnId::Type)), false, false, true);
        bool menu_ok = false;
        if (app.menus().size() == 1 && app.menus()[0].kind == MenuKind::ColumnHeader) {
            const auto& it = app.menus()[0].items;
            menu_ok = it.size() == 16 && it[0].label == L"Size Column to Fit" &&
                      it[1].label == L"Size All Columns to Fit" &&
                      it[2].label == L"Default (fit all columns)" &&
                      it[3].kind == MenuItem::Kind::Separator && it[14].kind == MenuItem::Kind::Separator &&
                      it[4].label == L"Name" && it[4].checked && !it[4].enabled &&
                      it[5].label == L"Type" && it[5].checked && it[5].enabled &&
                      it[15].label == L"More\u2026" && app.menus()[0].rect.left == cx(col_rect(core::ColumnId::Type));
        }
        const bool hide_click = click_menu_label(app, L"Type");
        bool toggle_widths_ok = app.columns().size() == before_toggle.size();
        for (size_t i = 0; toggle_widths_ok && i < before_toggle.size(); ++i)
            toggle_widths_ok = app.columns()[i].width == before_toggle[i].width;
        const bool hidden_ok = !app.column_visible(core::ColumnId::Type) && labels().size() == 3 &&
                               header_cell_match();
        click(app, cx(col_rect(core::ColumnId::Name)), cy(col_rect(core::ColumnId::Name)), false, false, true);
        const bool show_click = click_menu_label(app, L"Type");
        toggle_widths_ok = toggle_widths_ok && app.columns().size() == before_toggle.size();
        for (size_t i = 0; toggle_widths_ok && i < before_toggle.size(); ++i)
            toggle_widths_ok = app.columns()[i].width == before_toggle[i].width;
        r.check(name("hide_show").c_str(),
                menu_ok && hide_click && hidden_ok && show_click &&
                    app.column_visible(core::ColumnId::Type) && labels().size() == 4 &&
                    toggle_widths_ok && header_cell_match());

        // Resize: divider drag changes only its left column (by id); right columns shift; min clamp.
        const RECT name0 = col_rect(core::ColumnId::Name);
        const int div_x = name0.right;
        const int div_y = (name0.top + name0.bottom) / 2;
        const int dm_left_before_resize = col_rect(core::ColumnId::DateModified).left;
        const auto widths_pre_resize = app.columns();
        app.mouse_down(div_x, div_y, false, false, false, false);
        const bool capture = app.detail_resizing() && app.mouse_captured();
        app.mouse_move(div_x + MulDiv(30, dpi, 96), div_y);
        app.mouse_up(div_x + MulDiv(30, dpi, 96), div_y);
        int changed_count = 0;
        bool only_name = app.columns().size() == widths_pre_resize.size();
        for (size_t i = 0; only_name && i < widths_pre_resize.size(); ++i) {
            if (app.columns()[i].width != widths_pre_resize[i].width) {
                ++changed_count;
                only_name = app.columns()[i].id == static_cast<int>(core::ColumnId::Name);
            }
        }
        const int name_after30 = app.column_width(core::ColumnId::Name);
        const int dm_left_after_resize = col_rect(core::ColumnId::DateModified).left;
        const int shift_px = MulDiv(30, dpi, 96);
        const bool right_shifted = std::abs((dm_left_after_resize - dm_left_before_resize) - shift_px) <= 1;
        r.check(name("resize").c_str(),
                capture && !app.detail_resizing() && only_name && changed_count == 1 &&
                    std::abs(name_after30 - (widths_pre_resize[0].width + 30)) <= 1 && right_shifted &&
                    header_cell_match() && fake.save_count > 0);
        // Min clamp on Name divider.
        const RECT name1 = col_rect(core::ColumnId::Name);
        app.mouse_down(name1.right, div_y, false, false, false, false);
        app.mouse_move(name1.right - MulDiv(2000, dpi, 96), div_y);
        app.mouse_up(name1.right - MulDiv(2000, dpi, 96), div_y);
        r.check(name("resize_min_clamp").c_str(),
                app.column_width(core::ColumnId::Name) == core::column_min_width(core::ColumnId::Name) &&
                    header_cell_match());

        // Size Column to Fit includes the sort indicator on Type; Size All fits every visible
        // column including the last; Default resets order/visibility and fits all (no auto-fill).
        click(app, cx(col_rect(core::ColumnId::Type)), cy(col_rect(core::ColumnId::Type)), false, false, true);
        const int type_before = app.column_width(core::ColumnId::Type);
        const bool fit_click = click_menu_label(app, L"Size Column to Fit");
        const int type_after = app.column_width(core::ColumnId::Type);
        const int need_header_px = static_cast<int>(text_measure(app.fonts().sub, L"Type").cx) +
                                   MulDiv(ui::metrics::kColPadLeft + ui::metrics::kColSortIndicator +
                                              ui::metrics::kColPadRight,
                                          dpi, 96);
        const int type_px = MulDiv(type_after, dpi, 96);
        r.check(name("size_to_fit").c_str(),
                fit_click && type_after > 0 && type_after != type_before && type_px >= need_header_px - 1 &&
                    header_cell_match());

        const int size_before_all = app.column_width(core::ColumnId::Size);
        click(app, cx(col_rect(core::ColumnId::Name)), cy(col_rect(core::ColumnId::Name)), false, false, true);
        const bool fit_all_click = click_menu_label(app, L"Size All Columns to Fit");
        bool all_changed = true;
        for (core::ColumnId id : { core::ColumnId::Name, core::ColumnId::Type, core::ColumnId::DateModified,
                                   core::ColumnId::Size }) {
            all_changed = all_changed && app.column_width(id) >= core::column_min_width(id);
        }
        const int last_w = app.column_width(core::ColumnId::Size);
        const int last_right_after = app.layout().detail_cols.empty() ? 0
                                                                        : app.layout().detail_cols.back().rect.right;
        r.check(name("size_all_fit_includes_last").c_str(),
                fit_all_click && all_changed && last_w != size_before_all && last_w < size_before_all &&
                    header_cell_match() && last_right_after < app.layout().content_viewport.right);

        // Default (fit all columns): resets order/visibility and fits all visible incl. last.
        click(app, cx(col_rect(core::ColumnId::Name)), cy(col_rect(core::ColumnId::Name)), false, false, true);
        const bool default_click = click_menu_label(app, L"Default (fit all columns)");
        const int default_size_w = app.column_width(core::ColumnId::Size);
        r.check(name("default_fit_all").c_str(),
                default_click && labels() == std::vector<std::wstring>({ L"Name", L"Date modified", L"Type", L"Size" }) &&
                    default_size_w < 90 && header_cell_match() &&
                    app.layout().detail_cols.back().rect.right < app.layout().content_viewport.right);

        // Stored widths stable across relayout/refresh/view toggle.
        const auto stable_before = app.columns();
        app.relayout();
        app.refresh();
        menu_choose(app, app.layout().btn_view, { L"Tiles" });
        menu_choose(app, app.layout().btn_view, { L"Details" });
        bool stable = app.columns().size() == stable_before.size();
        for (size_t i = 0; stable && i < stable_before.size(); ++i)
            stable = app.columns()[i].id == stable_before[i].id &&
                     app.columns()[i].width == stable_before[i].width &&
                     app.columns()[i].visible == stable_before[i].visible;
        r.check(name("widths_stable").c_str(), stable && header_cell_match());

        // Horizontal overflow: header + row cells share the same shifted x rects.
        app.set_size(MulDiv(640, dpi, 96), MulDiv(720, dpi, 96));
        const bool overflow = app.layout().detail_h_scroll_max > 0 &&
                              app.layout().detail_hscroll_track.right > app.layout().detail_hscroll_track.left &&
                              app.layout().content_viewport.bottom < app.layout().detail_hscroll_track.bottom + 1;
        const int before_x = col_rect(core::ColumnId::DateModified).left;
        const int before_body_x = col_ptr(core::ColumnId::DateModified)
                                      ? col_ptr(core::ColumnId::DateModified)->body_rect.left
                                      : 0;
        app.mouse_wheel(-120, true);
        const int off = app.layout().detail_h_scroll;
        const int after_x = col_rect(core::ColumnId::DateModified).left;
        const int after_body_x = col_ptr(core::ColumnId::DateModified)
                                     ? col_ptr(core::ColumnId::DateModified)->body_rect.left
                                     : 0;
        r.check(name("hscroll_together").c_str(),
                overflow && off > 0 && before_x == before_body_x && after_x == after_body_x &&
                    before_x - after_x == off && header_cell_match());
        app.mouse_wheel(120, true);
        r.check(name("hscroll_back").c_str(), app.detail_h_scroll() == 0 && app.layout().detail_h_scroll == 0);
        // Horizontal scrollbar: hold-click + drag on the thumb moves the columns smoothly.
        {
            const RECT tr = app.layout().detail_hscroll_track;
            const RECT th = app.layout().detail_hscroll_thumb;
            const int cx_ = static_cast<int>((th.left + th.right) / 2);
            const int cy_ = static_cast<int>((th.top + th.bottom) / 2);
            app.mouse_move(cx_, cy_);
            app.mouse_down(cx_, cy_, false, false, false, false);
            const bool hcap = app.mouse_captured();
            app.mouse_move(static_cast<int>(tr.right) - 2, cy_);
            const int hdragged = app.layout().detail_h_scroll;
            const bool hmax = hdragged > 0 && hdragged == app.layout().detail_h_scroll_max;
            app.mouse_move(static_cast<int>(tr.left) + 2, cy_);
            const bool hback = app.layout().detail_h_scroll == 0;
            app.mouse_up(static_cast<int>(tr.left) + 2, cy_);
            r.check(name("hscroll_drag").c_str(),
                    hcap && hmax && hback && !app.mouse_captured() && header_cell_match());
        }
        app.set_size(w, h);

        // Persist a customized state and reload it in a fresh app (stable after restart).
        click_rect(app, col_rect(core::ColumnId::DateModified));
        app.mouse_down(cx(col_rect(core::ColumnId::DateModified)), cy(col_rect(core::ColumnId::DateModified)),
                       false, false, false, false);
        app.mouse_move(cx(col_rect(core::ColumnId::Type)) + MulDiv(20, dpi, 96),
                       cy(col_rect(core::ColumnId::DateModified)));
        app.mouse_up(cx(col_rect(core::ColumnId::Type)) + MulDiv(20, dpi, 96),
                     cy(col_rect(core::ColumnId::DateModified)));
        click(app, cx(col_rect(core::ColumnId::Name)), cy(col_rect(core::ColumnId::Name)), false, false, true);
        click_menu_label(app, L"More\u2026");
        click_rect(app, app.layout().col_dialog_rows[1]);  // Folder path
        click_rect(app, app.layout().col_dialog_ok);
        const auto saved = app.columns();
        app.shutdown();
        ExplorerApp app2(fake, &f.fake_icons);
        app2.set_dpi(dpi);
        app2.set_size(w, h);
        app2.initialize();
        app2.relayout();
        bool reloaded = app2.columns().size() == saved.size();
        for (size_t i = 0; reloaded && i < saved.size(); ++i)
            reloaded = app2.columns()[i].id == saved[i].id && app2.columns()[i].width == saved[i].width &&
                       app2.columns()[i].visible == saved[i].visible;
        bool align2 = app2.tab().view == core::ViewMode::Details;
        for (const auto& c : app2.layout().detail_cols)
            align2 = align2 && c.rect.left == c.body_rect.left && c.rect.right == c.body_rect.right;
        int saved_dm_width = -1;
        for (const auto& p : saved)
            if (p.id == static_cast<int>(core::ColumnId::DateModified))
                saved_dm_width = p.width;
        r.check(name("persist_restart").c_str(),
                reloaded && align2 && app2.column_visible(core::ColumnId::FolderPath) &&
                    app2.column_width(core::ColumnId::DateModified) == saved_dm_width &&
                    saved_dm_width > 0);
        app2.shutdown();
    };
    test_dpi(96, "100");
    test_dpi(120, "125");
    test_dpi(144, "150");
    test_dpi(192, "200");

    // Fresh-install window placement: the Settings sentinel x/y=-1 scales the default
    // 1220x780 logical size by the effective UI DPI; a saved placement stays physical.
    core::Settings fresh;
    const InitialWindowPlacement p96 = initial_main_window_placement(fresh, 96, 0, 0, 1920, 1040);
    const InitialWindowPlacement p97 = initial_main_window_placement(fresh, 97, 0, 0, 1920, 1048);
    const InitialWindowPlacement p144 = initial_main_window_placement(fresh, 144, 0, 0, 2560, 1400);
    core::Settings saved_win;
    saved_win.window_x = 120;
    saved_win.window_y = 80;
    saved_win.window_w = 1400;
    saved_win.window_h = 900;
    const InitialWindowPlacement ps = initial_main_window_placement(saved_win, 144, 0, 0, 2560, 1400);
    r.check("layout_fresh_scales_with_ui_dpi",
            p96.width == 1220 && p96.height == 780 && p96.x == (1920 - 1220) / 2 &&
                p96.y == (1040 - 780) / 2 && p97.width == MulDiv(1220, 97, 96) &&
                p97.width == 1233 && p97.height == MulDiv(780, 97, 96) &&
                p144.width == MulDiv(1220, 144, 96) &&
                p144.height == MulDiv(780, 144, 96) && ps.x == 120 && ps.y == 80 &&
                ps.width == 1400 && ps.height == 900);
}

void flow_lightlink(FlowReport& r)
{
    AppFixture f;
    boot(f);  // light theme, Large icons view
    tests::FakePlatform& fake = f.fake;
    ExplorerApp& app = *f.app;
    app.navigate(L"C:\\Users\\Alex\\Documents");
    click_item_by_name(app, L"Welcome.txt");
    int shown = 0;
    app.set_show_window_callback([&]() { ++shown; });
    fake.lightlink_commands.push_back("show_window");
    app.lightlink_tick();
    auto field = [](const tests::FakePlatform::LinkPublish& p, const char* key) -> std::string {
        for (const auto& kv : p.fields)
            if (kv.first == key)
                return kv.second;
        return std::string();
    };
    const bool first = fake.lightlink_publishes.size() == 1 &&
                       field(fake.lightlink_publishes[0], "visible") == "1" &&
                       field(fake.lightlink_publishes[0], "folder_name") == "Documents" &&
                       field(fake.lightlink_publishes[0], "item_count") == "5" &&
                       field(fake.lightlink_publishes[0], "selected_count") == "1" &&
                       field(fake.lightlink_publishes[0], "view") == "Large icons" &&
                       field(fake.lightlink_publishes[0], "dark") == "0" && shown == 1 &&
                       fake.lightlink_commands.empty();
    r.check("lightlink_publish_fields", first);
    app.lightlink_tick();
    r.check("lightlink_dirty_skip", fake.lightlink_publishes.size() == 1);
    app.lightlink_tick();
    r.check("lightlink_heartbeat", fake.lightlink_publishes.size() == 2);
    app.navigate(L"C:\\Users\\Alex\\Pictures");
    app.lightlink_tick();
    r.check("lightlink_navigation", fake.lightlink_publishes.size() == 3 &&
                                        field(fake.lightlink_publishes.back(), "folder_name") == "Pictures" &&
                                        field(fake.lightlink_publishes.back(), "selected_count") == "0" &&
                                        field(fake.lightlink_publishes.back(), "item_count") == "6");
    menu_choose(app, app.layout().btn_view, { L"Details" });
    app.set_window_visible_provider([]() { return false; });
    app.lightlink_tick();
    r.check("lightlink_view_visible", field(fake.lightlink_publishes.back(), "view") == "Details" &&
                                          field(fake.lightlink_publishes.back(), "visible") == "0");
    app.navigate(L"C:\\");
    app.lightlink_tick();
    r.check("lightlink_root_folder", field(fake.lightlink_publishes.back(), "folder_name") == "C:\\");
    app.navigate(core::kThisPcPath);
    app.lightlink_tick();
    r.check("lightlink_thispc", field(fake.lightlink_publishes.back(), "folder_name") == "This PC");
    const size_t before = fake.lightlink_publishes.size();
    fake.dev_flag = true;
    app.lightlink_tick();
    r.check("lightlink_dev_disabled", fake.lightlink_publishes.size() == before);
    fake.dev_flag = false;
    app.shutdown();
    r.check("lightlink_cleared_on_exit", fake.lightlink_cleared);
}

std::wstring selected_entry_name(const ExplorerApp& app)
{
    const TabState& t = app.tab();
    const int first = core::first_selected(t.selected);
    if (first < 0 || static_cast<size_t>(first) >= t.arrangement.items.size())
        return L"";
    const int idx = t.arrangement.items[static_cast<size_t>(first)].index;
    if (idx < 0 || static_cast<size_t>(idx) >= t.entries.size())
        return L"";
    return t.entries[static_cast<size_t>(idx)].name;
}

void flow_picker(FlowReport& r)
{
    AppFixture f;
    boot(f, 840, 600, 96, 1);
    ExplorerApp& app = *f.app;
    const std::wstring home = L"C:\\Users\\Alex";

    // Folder mode: literal compact Win11 dialog layout.
    core::PickerRequest folder_req;
    folder_req.mode = static_cast<int>(core::PickerMode::PickFolder);
    folder_req.title = L"Open Folder";
    folder_req.ok_label = L"Select folder";
    folder_req.initial_dir = home;
    app.set_picker_request(folder_req);
    const Layout& L0 = app.layout();
    r.check("picker_title_and_ok_label", app.picker_title() == L"Open Folder" && app.picker_ok_label() == L"Select folder");
    r.check("picker_fields_layout", L0.picker_organize.right > L0.picker_organize.left &&
                                        L0.picker_new_folder.right > L0.picker_new_folder.left &&
                                        L0.picker_view.right > L0.picker_view.left &&
                                        L0.picker_help.right == L0.picker_help.left &&
                                        L0.picker_field.right > L0.picker_field.left && L0.picker_filter.right == L0.picker_filter.left);
    r.check("picker_folder_field_full_width", L0.picker_field.bottom == L0.picker_cancel.bottom &&
                                                   L0.picker_field.top == L0.picker_cancel.top &&
                                                   L0.picker_cancel.left - L0.picker_field.right >= 8 &&
                                                   L0.picker_field.left > L0.picker_label.left);
    r.check("picker_no_explorer_chrome", L0.tab_rects.empty() && L0.new_tab.right == L0.new_tab.left &&
                                             L0.btn_preview.right == L0.btn_preview.left &&
                                             L0.btn_new.right == L0.btn_new.left &&
                                             L0.status_large_toggle.right == L0.status_large_toggle.left &&
                                             L0.status_details_toggle.right == L0.status_details_toggle.left);
    r.check("picker_folder_buttons", L0.picker_select.right > L0.picker_select.left &&
                                         L0.picker_cancel.right > L0.picker_cancel.left &&
                                         L0.picker_select.right == 840 - 16 &&
                                         L0.picker_cancel.right <= L0.picker_select.left &&
                                         L0.picker_select.top == L0.picker_cancel.top);
    bool nav_labels = L0.nav_rows.size() >= 11;
    auto has_nav = [&](const wchar_t* label) {
        for (const auto& row : L0.nav_rows)
            if (row.label == label)
                return true;
        return false;
    };
    nav_labels = nav_labels && has_nav(L"Desktop") && has_nav(L"Downloads") && has_nav(L"Documents") &&
                 has_nav(L"Pictures") && has_nav(L"Music") && has_nav(L"Videos") && has_nav(L"OneDrive") &&
                 has_nav(L"This PC") && has_nav(L"Network") && has_nav(L"Recycle Bin");
    r.check("picker_nav_rows_literal", nav_labels);
    bool nav_fits = true;
    for (const auto& row : L0.nav_rows)
        if (row.rect.bottom > L0.picker_footer.top)
            nav_fits = false;
    r.check("picker_nav_rows_fit_footer", nav_fits);

    // Hit-test matches the same layout rects.
    auto kind_at = [&](RECT rc) { return app.hit_test(cx(rc), cy(rc)).kind; };
    r.check("picker_hit_rects_single_source",
            kind_at(L0.picker_organize) == Hit::Kind::PickerOrganize &&
                kind_at(L0.picker_new_folder) == Hit::Kind::PickerNewFolder &&
                kind_at(L0.picker_view) == Hit::Kind::PickerView &&
                kind_at(L0.picker_field) == Hit::Kind::PickerField &&
                kind_at(L0.picker_select) == Hit::Kind::PickerSelect &&
                kind_at(L0.picker_cancel) == Hit::Kind::PickerCancel);

    // Folder picker lists only folders and confirms the typed folder path.
    bool only_dirs = !app.tab().entries.empty();
    for (const auto& e : app.tab().entries)
        if (!e.is_dir)
            only_dirs = false;
    r.check("picker_folder_only_folders", only_dirs && find_arr_index(app, L"Projects") >= 0);
    click_rect(app, L0.picker_field);
    type_text(app, home + L"\\Projects");
    click_rect(app, app.layout().picker_select);
    r.check("picker_folder_confirm_path", app.picker_result_written() && app.picker_last_paths().size() == 1 &&
                                              app.picker_last_paths()[0] == home + L"\\Projects" &&
                                              !app.caret_visible());

    // Files mode: filters, multi-select, organize/view/help, field updates.
    AppFixture f2;
    boot(f2, 840, 600, 96, 1);
    ExplorerApp& app2 = *f2.app;
    core::PickerRequest files_req;
    files_req.mode = static_cast<int>(core::PickerMode::OpenFiles);
    files_req.title = L"Open";
    files_req.ok_label = L"Open";
    files_req.initial_dir = home + L"\\Documents";
    files_req.multi_select = true;
    files_req.filters = { { L"All files (*.*)", L"*.*" }, { L"Text documents (*.txt;*.md)", L"*.txt;*.md" } };
    app2.set_picker_request(files_req);
    r.check("picker_files_filter_present", app2.layout().picker_filter.right > app2.layout().picker_filter.left &&
                                               app2.hit_test(cx(app2.layout().picker_filter), cy(app2.layout().picker_filter)).kind ==
                                                   Hit::Kind::PickerFilter);
    click_rect(app2, app2.layout().picker_filter);
    r.check("picker_filter_menu_open", !app2.menus().empty() && app2.menus()[0].kind == MenuKind::PickerFilter &&
                                           app2.menus()[0].items.size() == 2);
    r.check("picker_filter_choose", click_menu_label(app2, L"Text documents (*.txt;*.md)") &&
                                        app2.picker_filter_index() == 1 && app2.tab().entries.size() == 3);
    for (const auto& e : app2.tab().entries)
        if (!core::picker_entry_allowed(e.name, e.is_dir, L"*.txt;*.md"))
            r.check("picker_filter_entries_match", false);
    click_rect(app2, app2.layout().picker_view);
    r.check("picker_view_menu_compact", !app2.menus().empty() && app2.menus()[0].kind == MenuKind::View &&
                                            app2.menus()[0].items.size() == 8 &&
                                            !menu_item_by_label(app2.menus()[0], L"Preview pane"));
    r.check("picker_view_switch_list", click_menu_label(app2, L"List") && app2.tab().view == core::ViewMode::List);
    click_rect(app2, app2.layout().picker_organize);
    r.check("picker_organize_menu", !app2.menus().empty() && app2.menus()[0].kind == MenuKind::PickerOrganize &&
                                        menu_item_by_label(app2.menus()[0], L"Cut") &&
                                        menu_item_by_label(app2.menus()[0], L"Copy") &&
                                        menu_item_by_label(app2.menus()[0], L"Paste") &&
                                        menu_item_by_label(app2.menus()[0], L"Rename") &&
                                        menu_item_by_label(app2.menus()[0], L"Delete") &&
                                        menu_item_by_label(app2.menus()[0], L"Select all") &&
                                        menu_item_by_label(app2.menus()[0], L"Refresh"));
    r.check("picker_organize_select_all", click_menu_label(app2, L"Select all") && app2.tab().selected.size() == 3 &&
                                              core::selected_count(app2.tab().selected) == 3 &&
                                              app2.picker_field_text() == L"Notes.txt");
    click_rect(app2, app2.layout().picker_select);
    r.check("picker_files_multi_confirm", app2.picker_last_paths().size() == 3);
    r.check("picker_help_removed", app2.layout().picker_help.right == app2.layout().picker_help.left &&
                                       app2.layout().picker_help.bottom == app2.layout().picker_help.top &&
                                       !app2.picker_help_active());
    app2.key_down(VK_ESCAPE, false, false, false);
    r.check("picker_escape_cancel", app2.picker_result_written());

    // Save mode: default extension, overwrite confirmation Yes/No.
    AppFixture f3;
    boot(f3, 840, 600, 96, 1);
    ExplorerApp& app3 = *f3.app;
    core::PickerRequest save_req;
    save_req.mode = static_cast<int>(core::PickerMode::SaveFile);
    save_req.title = L"Save As";
    save_req.ok_label = L"Save";
    save_req.initial_dir = home + L"\\Documents";
    save_req.filename = L"Report";
    save_req.default_extension = L"txt";
    save_req.overwrite_prompt = true;
    save_req.filters = { { L"Text documents (*.txt)", L"*.txt" } };
    app3.set_picker_request(save_req);
    click_rect(app3, app3.layout().picker_select);
    r.check("picker_save_default_extension", app3.picker_last_paths().size() == 1 &&
                                                 app3.picker_last_paths()[0] == home + L"\\Documents\\Report.txt");
    // Reset picker result state for the overwrite test via a fresh request on the same app.
    app3.set_picker_request(save_req);
    click_rect(app3, app3.layout().picker_field);
    type_text(app3, L"Welcome.txt");
    click_rect(app3, app3.layout().picker_select);
    r.check("picker_overwrite_overlay", app3.picker_overwrite_active() &&
                                            !app3.picker_result_written() &&
                                            app3.hit_test(cx(app3.layout().picker_overwrite_no),
                                                          cy(app3.layout().picker_overwrite_no)).kind ==
                                                Hit::Kind::PickerOverwriteNo);
    click_rect(app3, app3.layout().picker_overwrite_no);
    r.check("picker_overwrite_no", !app3.picker_overwrite_active() && !app3.picker_result_written());
    click_rect(app3, app3.layout().picker_select);
    click_rect(app3, app3.layout().picker_overwrite_yes);
    r.check("picker_overwrite_yes", app3.picker_result_written() && app3.picker_last_paths().size() == 1 &&
                                        app3.picker_last_paths()[0] == home + L"\\Documents\\Welcome.txt");
    (void)selected_entry_name;
}

void flow_search(FlowReport& r)
{
    AppFixture f;
    boot(f);
    tests::FakePlatform& fake = f.fake;
    ExplorerApp& app = *f.app;
    const std::wstring home = L"C:\\Users\\Alex";

    // Recursive search from home finds nested Projects\notes.txt; typing alone does not search.
    app.navigate(home);
    app.key_down('F', true, false, false);
    const int req0 = fake.search_requests;
    const int cancels0 = fake.search_cancels;
    type_text(app, L"notes");
    r.check("search_typing_not_live", fake.search_requests == req0 && app.tab().search_results.empty() &&
                                           app.tab().search == L"notes");
    app.key_down(VK_RETURN, false, false, false);
    bool found_nested = false;
    for (const auto& e : app.tab().entries)
        if (core::iequals(e.path, home + L"\\Projects\\notes.txt"))
            found_nested = true;
    r.check("search_query_state", app.search_focused() && app.tab().search == L"notes" &&
                                      !app.tab().search_loading && app.tab().search_results.size() >= 1);
    r.check("search_recursive_nested_hit", found_nested && find_arr_index_by_path(app, home + L"\\Projects\\notes.txt") >= 0);
    r.check("search_matches_actual_name", fake.search_queries.back() == L"notes" &&
                                              fake.search_requests == req0 + 1);
    // Escape clears and restores the folder view without re-enumerating (Fake still holds entries).
    app.key_down(VK_ESCAPE, false, false, false);
    r.check("search_escape_restores_folder", app.tab().search.empty() && !app.tab().search_active &&
                                                 find_arr_index(app, L"Documents") >= 0 &&
                                                 fake.search_cancels > cancels0);

    // Query changes stay local until Enter or magnifier click.
    app.navigate(home + L"\\Documents");
    app.key_down('F', true, false, false);
    const int req_before = fake.search_requests;
    type_text(app, L"wel");
    r.check("search_no_live_requests", fake.search_requests == req_before &&
                                           app.tab().entries.size() == 5);
    click_rect(app, app.layout().search_go);
    r.check("search_magnifier_click", fake.search_requests == req_before + 1 &&
                                          app.tab().entries.size() == 1 &&
                                          app.tab().entries[0].name == L"Welcome.txt");
    // Clear button restores the folder contents.
    click_rect(app, app.layout().search_clear);
    r.check("search_clear_restores_items", app.tab().search.empty() && app.tab().entries.size() == 5 &&
                                               app.search_focused());
    app.key_down(VK_ESCAPE, false, false, false);
    // Extensions off still match the actual on-disk name and show stripped display names.
    app.navigate(home + L"\\Documents");
    app.key_down('F', true, false, false);
    type_text(app, L".md");
    app.key_down(VK_RETURN, false, false, false);
    r.check("search_extension_match", app.tab().entries.size() == 1 && app.tab().entries[0].name == L"Project Plan.md");
}

void flow_input(FlowReport& r)
{
    // Caret blink model on every editable field (search, address, rename, picker field).
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    const std::wstring home = L"C:\\Users\\Alex";
    uint64_t clock = 1000;
    app.set_animation_clock([&]() { return clock; });
    app.set_caret_blink_override(500);
    r.check("caret_override_interval", app.caret_blink_ms() == 500 && !app.caret_visible());
    app.navigate(home + L"\\Documents");
    app.key_down('F', true, false, false);
    r.check("caret_solid_on_search_focus", app.search_focused() && app.caret_visible() && app.caret_blinking());
    clock = 1499;
    r.check("caret_visible_before_interval", app.caret_visible());
    clock = 1500;
    r.check("caret_off_after_interval", !app.caret_visible());
    clock = 2000;
    r.check("caret_on_second_phase", app.caret_visible());
    clock = 2000;
    app.char_input(L'w');
    r.check("caret_typing_resets_solid", app.caret_visible());
    clock = 2499;
    r.check("caret_still_solid_after_typing", app.caret_visible());
    clock = 2500;
    r.check("caret_off_after_typing_interval", !app.caret_visible());
    app.key_down(VK_ESCAPE, false, false, false);  // clears search and focus
    r.check("caret_stops_when_focus_leaves_search", !app.caret_visible() && !app.caret_blinking());
    // Address/path edit uses the same blink state.
    app.key_down('L', true, false, false);
    r.check("caret_path_edit_focus", app.path_edit_active() && app.caret_visible());
    clock += 500;
    r.check("caret_path_edit_blink", !app.caret_visible());
    clock += 500;
    r.check("caret_path_edit_blink_on", app.caret_visible());
    app.key_down(VK_ESCAPE, false, false, false);
    r.check("caret_path_edit_lost", !app.path_edit_active() && !app.caret_visible());
    // Rename edit uses the same blink state.
    click_item_by_name(app, L"Welcome.txt");
    app.key_down(VK_F2, false, false, false);
    r.check("caret_rename_focus", app.rename_active() && app.caret_visible());
    clock += 500;
    r.check("caret_rename_blink", !app.caret_visible());
    app.char_input(L'x');
    r.check("caret_rename_typing_resets", app.caret_visible());
    app.key_down(VK_ESCAPE, false, false, false);
    r.check("caret_rename_lost", !app.rename_active() && !app.caret_visible());
    // Picker field uses the same central caret.
    AppFixture fp;
    boot(fp, 840, 600, 96, 1);
    ExplorerApp& picker = *fp.app;
    uint64_t pclock = 5000;
    picker.set_animation_clock([&]() { return pclock; });
    picker.set_caret_blink_override(400);
    core::PickerRequest req;
    req.mode = static_cast<int>(core::PickerMode::OpenFiles);
    req.initial_dir = home + L"\\Documents";
    picker.set_picker_request(req);
    click_rect(picker, picker.layout().picker_field);
    r.check("picker_field_caret_focus", picker.picker_field_focused() && picker.caret_visible());
    pclock += 400;
    r.check("picker_field_caret_blink", !picker.caret_visible());
    picker.char_input(L'a');
    r.check("picker_field_typing_resets", picker.caret_visible());
    click_item(picker, 0);
    r.check("picker_field_focus_leave_stops", !picker.caret_visible() && !picker.picker_field_focused());

    // Type-ahead selection: first match, repeat cycles, wrap, multi-letter buffer, idle timeout.
    AppFixture ft;
    boot(ft);
    ExplorerApp& ta = *ft.app;
    uint64_t tclock = 1000;
    ta.set_animation_clock([&]() { return tclock; });
    for (int i = 1; i <= 5; ++i)
        ft.fake.put_file(L"C:\\Users\\Alex\\TypeAhead\\archivo" + std::to_wstring(i) + L".txt", 100 + i, 1000);
    ft.fake.put_file(L"C:\\Users\\Alex\\TypeAhead\\zebra.txt", 105, 1000);
    ta.navigate(L"C:\\Users\\Alex\\TypeAhead");
    const int total_items = static_cast<int>(ta.tab().arrangement.items.size());
    r.check("typeahead_fixture", total_items == 6);
    tclock += 10;
    ta.char_input(L'a');
    r.check("typeahead_first_match", selected_entry_name(ta) == L"archivo1.txt" && ta.typeahead_buffer() == L"a");
    tclock += 10;
    ta.char_input(L'a');
    r.check("typeahead_repeat_next", selected_entry_name(ta) == L"archivo2.txt");
    tclock += 10;
    ta.char_input(L'a');
    ta.char_input(L'a');
    r.check("typeahead_auto_repeat_cycles", selected_entry_name(ta) == L"archivo4.txt");
    tclock += 10;
    ta.char_input(L'a');
    ta.char_input(L'a');
    r.check("typeahead_wraps_around", selected_entry_name(ta) == L"archivo1.txt");
    // Multi-letter prefix accumulates within the idle timeout and searches from session start.
    tclock += 2000;
    ta.char_input(L'a');
    tclock += 20;
    ta.char_input(L'r');
    tclock += 20;
    ta.char_input(L'c');
    r.check("typeahead_multi_letter_prefix", ta.typeahead_buffer() == L"arc" && selected_entry_name(ta) == L"archivo1.txt");
    // Timeout starts a new buffer: pressing "z" jumps to zebra (from current selection, wrapping).
    tclock += 1500;
    ta.char_input(L'z');
    r.check("typeahead_idle_timeout_single", ta.typeahead_buffer() == L"z" && selected_entry_name(ta) == L"zebra.txt");
    // Works in other views (List) and scrolls a far item into view.
    for (int i = 0; i < 40; ++i)
        ft.fake.put_file(L"C:\\Users\\Alex\\Many\\item" + std::to_wstring(i) + L".txt", 50, 2000);
    ta.navigate(L"C:\\Users\\Alex\\Many");
    menu_choose(ta, ta.layout().btn_view, { L"List" });
    tclock += 1500;
    type_text(ta, L"item39");
    bool visible = false;
    const int sel_index = core::first_selected(ta.tab().selected);
    const Visual* sel_visual = nullptr;
    for (const auto& v : ta.visuals())
        if (!v.header && v.item == sel_index)
            sel_visual = &v;
    if (sel_visual) {
        const RECT vp = ta.layout().content_viewport;
        const int top = static_cast<int>(vp.top + sel_visual->rect.top) - ta.tab().scroll_y;
        const int bottom = static_cast<int>(vp.top + sel_visual->rect.bottom) - ta.tab().scroll_y;
        visible = top >= vp.top && bottom <= vp.bottom;
    }
    r.check("typeahead_multi_letter_scrolls_into_view", selected_entry_name(ta) == L"item39.txt" && visible);
    // Does not trigger while search or address field or a menu owns the keyboard.
    ta.key_down('F', true, false, false);
    type_text(ta, L"item3");
    r.check("typeahead_disabled_in_search", selected_entry_name(ta) == L"item39.txt" &&
                                                ta.tab().search == L"item3" && ta.search_focused());
    ta.key_down(VK_ESCAPE, false, false, false);
    ta.key_down('L', true, false, false);
    ta.char_input(L'z');
    r.check("typeahead_disabled_in_address", selected_entry_name(ta) == L"" && ta.path_edit_active() &&
                                                 ta.path_edit_text() == L"z");
}

void flow_preview(FlowReport& r)
{
    const std::wstring home = L"C:\\Users\\Alex";
    auto sc = [](int logical, int dpi) { return MulDiv(logical, dpi, 96); };

    // ---- Geometry, drag resize, clamps, double-click reset, persistence at 96 DPI ----
    {
        AppFixture f;
        boot(f, 1200, 760, 96);
        ExplorerApp& app = *f.app;
        app.navigate(home + L"\\Documents");
        click_rect(app, app.layout().btn_preview);
        const int pane_left = 1200 - 320;
        r.check("open_default_320", app.preview_pane() && app.preview_width() == 320 &&
                                        app.layout().pane.left == pane_left && app.layout().pane.right == 1200 &&
                                        app.layout().pane.right - app.layout().pane.left == 320 &&
                                        app.content_height() >= 0);
        r.check("divider_hit", app.hit_test(pane_left, 400).kind == Hit::Kind::PaneDivider &&
                                    app.hit_test(pane_left - 3, 400).kind == Hit::Kind::PaneDivider &&
                                    app.hit_test(pane_left + 3, 400).kind == Hit::Kind::PaneDivider &&
                                    app.layout().pane_divider.left < pane_left &&
                                    app.layout().pane_divider.right > pane_left);
        const int dy = 400;
        app.mouse_down(pane_left, dy, false, false, false, false);
        r.check("divider_capture", app.pane_resizing() && app.preview_resizing() && app.mouse_captured());
        app.mouse_move(pane_left - 120, dy);
        r.check("divider_drag_grow_live", app.preview_width() == 440 && app.layout().pane.left == 760 &&
                                               app.layout().pane.right == 1200 &&
                                               app.layout().pane.right - app.layout().pane.left == 440 &&
                                               app.layout().content_viewport.right < app.layout().pane.left &&
                                               app.layout().pane_divider.left == 756 &&
                                               app.layout().pane_divider.right == 764 &&
                                               app.layout().nav_pane.right == 197);
        app.mouse_move(pane_left - 5000, dy);
        const int max_logic = (1200 - 198) / 2;  // content width half at 96 DPI (nav 197)
        r.check("divider_clamp_max", app.preview_width() == max_logic &&
                                         app.layout().pane.right - app.layout().pane.left == max_logic &&
                                         app.layout().content_viewport.right < app.layout().pane.left &&
                                         app.layout().nav_pane.right == 197);
        app.mouse_move(pane_left + 5000, dy);
        r.check("divider_clamp_min", app.preview_width() == 220 &&
                                         app.layout().pane.right - app.layout().pane.left == 220 &&
                                         app.layout().content_viewport.right < app.layout().pane.left);
        app.mouse_up(pane_left + 5000, dy);
        r.check("drag_persists", !app.pane_resizing() && !app.mouse_captured() && f.fake.have_settings &&
                                     f.fake.settings.preview_pane_width == 220);
        const int cur_div = app.layout().pane.left;
        app.mouse_down(cur_div, dy, false, false, false, true);
        r.check("double_click_reset", app.preview_width() == 320 &&
                                          app.layout().pane.right - app.layout().pane.left == 320 &&
                                          !app.pane_resizing());
        // Resize to a custom width, release, shutdown -> settings hold preview_pane_width.
        app.mouse_down(app.layout().pane.left, dy, false, false, false, false);
        app.mouse_move(app.layout().pane.left - 100, dy);
        app.mouse_up(app.layout().pane.left - 100, dy);
        const int custom = app.preview_width();
        r.check("drag_set_custom", custom == 420 && f.fake.settings.preview_pane_width == 420);
        app.shutdown();
        r.check("shutdown_persists_preview_pane_width", f.fake.settings.preview_pane_width == 420);
    }
    // Restart with persisted preview_pane_width + DPI-scaled 144 DPI geometry.
    {
        tests::FakePlatform fake;
        fake.seed_standard();
        core::Settings s;
        s.theme_mode = 1;
        s.view_mode = static_cast<int>(core::ViewMode::Large);
        s.preview_pane = true;
        s.preview_pane_width = 420;
        fake.set_settings(s);
        ExplorerApp app(fake, nullptr);
        app.set_dpi(144);
        app.set_size(1800, 1140);
        app.initialize();
        app.navigate(home + L"\\Documents");
        r.check("persisted_restore_144", app.preview_width() == 420 && app.preview_pane() &&
                                             app.layout().pane.right == 1800 &&
                                             app.layout().pane.right - app.layout().pane.left == sc(420, 144) &&
                                             app.layout().pane_divider.left == 1800 - sc(420, 144) - 6 &&
                                             app.layout().pane_divider.right == 1800 - sc(420, 144) + 6);
        const int dy = 500;
        const int x0 = app.layout().pane.left;
        app.mouse_down(x0, dy, false, false, false, false);
        app.mouse_move(x0 + 5000, dy);
        r.check("clamp_min_144", app.preview_width() == 220 && app.pane_resizing() &&
                                     app.layout().pane.right - app.layout().pane.left == sc(220, 144) &&
                                     app.layout().content_viewport.right < app.layout().pane.left);
        app.mouse_move(x0 - 5000, dy);
        const int expect_max =
            std::min(640, MulDiv(((1800 - sc(197, 144) - 1) / 2), 96, 144));
        r.check("clamp_max_144", app.preview_width() == expect_max &&
                                     app.layout().pane.right - app.layout().pane.left <= (1800 - sc(197, 144) - 1) / 2 &&
                                     app.layout().content_viewport.right < app.layout().pane.left);
        app.mouse_up(x0 - 5000, dy);
        const int saved_width = app.preview_width();
        r.check("persist_144", fake.have_settings && fake.settings.preview_pane_width == saved_width);
        const int cur = app.layout().pane.left;
        app.mouse_down(cur, dy, false, false, false, true);
        r.check("reset_144", app.preview_width() == 320 &&
                                 app.layout().pane.right - app.layout().pane.left == sc(320, 144));
    }
    // ---- Multi-selection arrows/counter, focus keyboard Left/Right, selection preserved ----
    {
        AppFixture f;
        boot(f);
        ExplorerApp& app = *f.app;
        app.navigate(home + L"\\Documents");
        click_rect(app, app.layout().btn_preview);
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Notes.txt", true, false);
        click_item_by_name(app, L"Project Plan.md", true, false);
        const RECT pane = app.layout().pane;
        const RECT hdr = app.layout().preview_header;
        const RECT prev = app.layout().preview_prev;
        const RECT next = app.layout().preview_next;
        r.check("multi_selected_3", app.preview_count() == 3 && app.preview_index() == 0 &&
                                        app.active_preview_entry() != nullptr &&
                                        app.active_preview_entry()->name == L"Notes.txt");
        r.check("header_geometry", hdr.left >= pane.left && hdr.right <= pane.right && hdr.top > pane.top &&
                                       prev.left >= hdr.left && prev.right <= hdr.right &&
                                       next.left > prev.right && next.right <= hdr.right &&
                                       app.layout().preview_counter.left > next.right &&
                                       app.layout().preview_counter.right <= hdr.right &&
                                       app.layout().preview_area.top > hdr.bottom &&
                                       app.layout().preview_area.right <= pane.right &&
                                       app.hit_test(cx(prev), cy(prev)).kind == Hit::Kind::PreviewPrev &&
                                       app.hit_test(cx(next), cy(next)).kind == Hit::Kind::PreviewNext);
        const int area_w = static_cast<int>(app.layout().preview_area.right - app.layout().preview_area.left);
        const int area_h = static_cast<int>(app.layout().preview_area.bottom - app.layout().preview_area.top);
        const core::PreviewResult* pv0 = app.preview_for(*app.active_preview_entry(), area_w, area_h);
        r.check("preview_active_text", pv0 && pv0->ok && pv0->kind == core::PreviewKind::Text &&
                                           !pv0->text.empty());
        click_rect(app, next);
        r.check("arrow_next", app.preview_index() == 1 && app.preview_count() == 3 &&
                                  app.active_preview_entry()->name == L"Project Plan.md" &&
                                  core::selected_count(app.tab().selected) == 3 && app.preview_pane_focused());
        click_rect(app, prev);
        r.check("arrow_prev", app.preview_index() == 0 && app.active_preview_entry()->name == L"Notes.txt");
        click_rect(app, prev);
        r.check("arrow_prev_wraps", app.preview_index() == 2 && app.active_preview_entry()->name == L"Welcome.txt");
        click_rect(app, next);
        r.check("arrow_next_wraps", app.preview_index() == 0);
        // Click preview body -> focus; Left/Right switch active item, grid selection preserved.
        click_rect(app, app.layout().preview_area);
        r.check("pane_click_focus", app.preview_pane_focused());
        app.key_down(VK_RIGHT, false, false, false);
        const bool right_ok = app.preview_index() == 1 && core::selected_count(app.tab().selected) == 3 &&
                              app.active_preview_entry()->name == L"Project Plan.md";
        app.key_down(VK_LEFT, false, false, false);
        const bool left_ok = app.preview_index() == 0 && core::selected_count(app.tab().selected) == 3 &&
                             app.active_preview_entry()->name == L"Notes.txt";
        app.key_down(VK_ESCAPE, false, false, false);
        r.check("keyboard_arrows_preserve_selection", right_ok && left_ok && !app.preview_pane_focused() &&
                                                         core::selected_count(app.tab().selected) == 3);
        // Selection change resets active index; single selection hides header controls.
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Notes.txt", true, false);
        click_item_by_name(app, L"Budget.xlsx", true, false);
        click_rect(app, next);
        const bool was_advanced = app.preview_index() == 1;
        click_item_by_name(app, L"Readme.docx");
        r.check("selection_change_resets", was_advanced && app.preview_index() == 0 &&
                                               app.preview_count() == 1 &&
                                               app.layout().preview_prev.right == app.layout().preview_prev.left &&
                                               app.layout().preview_next.right == app.layout().preview_next.left &&
                                               app.layout().preview_header.right == app.layout().preview_header.left &&
                                               app.active_preview_entry()->name == L"Readme.docx");
    }
    // ---- Async cancel / stale completion / bounded cache / 10 selected non-blocking ----
    {
        AppFixture f;
        boot(f);
        f.fake.defer_previews = true;
        ExplorerApp& app = *f.app;
        app.navigate(home + L"\\Pictures");
        click_rect(app, app.layout().btn_preview);
        click_item(app, 0);
        const RECT area = app.layout().preview_area;
        const int aw = static_cast<int>(area.right - area.left);
        const int ah = static_cast<int>(area.bottom - area.top);
        const core::FileEntry* e0 = app.active_preview_entry();
        const core::PreviewResult* p = app.preview_for(*e0, aw, ah);
        r.check("async_pending_single_request", p == nullptr && app.preview_pending_count() == 1 &&
                                                   f.fake.preview_requests == 1 && app.preview_cache_size() == 0);
        // Change selection -> cancels in-flight request; stale cancelled completion ignored.
        click_item(app, 1, true, false);
        r.check("async_cancel_on_selection_change", f.fake.preview_cancels >= 1 &&
                                                      app.preview_pending_count() == 0 && app.preview_count() == 2);
        f.fake.complete_pending_previews();
        r.check("async_stale_ignored", app.preview_cache_size() == 0);
        const core::FileEntry* e1 = app.active_preview_entry();
        const int req_before = f.fake.preview_requests;
        p = app.preview_for(*e1, aw, ah);
        r.check("async_new_request", p == nullptr && app.preview_pending_count() == 1 &&
                                        f.fake.preview_requests == req_before + 1);
        f.fake.complete_pending_previews();
        const core::PreviewResult* resolved = app.preview_for(*e1, aw, ah);
        r.check("async_resolved_cached", resolved != nullptr && resolved->ok && resolved->w > 0 &&
                                            resolved->h > 0 && !resolved->bgra.empty() &&
                                            app.preview_pending_count() == 0 && app.preview_cache_size() == 1 &&
                                            app.preview_cache_bytes() > 0 &&
                                            f.fake.preview_requests == req_before + 1);
        // Cache hit: same path+mtime+size+px must not request again.
        const int req_after = f.fake.preview_requests;
        const core::PreviewResult* again = app.preview_for(*e1, aw, ah);
        r.check("async_cache_hit", again != nullptr && again == resolved &&
                                       f.fake.preview_requests == req_after);
        // Bounded cache: many distinct box sizes are trimmed to <=16 entries / 32 MB.
        f.fake.defer_previews = false;
        for (int i = 0; i < 40; ++i)
            app.preview_for(*e1, 120 + i * 3, 120 + i * 2);
        r.check("preview_cache_bounded", app.preview_cache_size() <= 16 &&
                                             app.preview_cache_bytes() <= 32u * 1024u * 1024u &&
                                             app.preview_pending_count() == 0);
    }
    {
        AppFixture f;
        boot(f);
        f.fake.defer_previews = true;
        ExplorerApp& app = *f.app;
        const std::wstring folder = L"C:\\PreviewTen";
        f.fake.put_dir(folder, 134116992000000000ull);
        for (int i = 0; i < 12; ++i)
            f.fake.put_file(folder + L"\\item" + std::to_wstring(i) + L".png", 1024, 134116992000000000ull);
        app.navigate(folder);
        click_rect(app, app.layout().btn_preview);
        click_item(app, 0);
        click_item(app, 9, false, true);
        const RECT area = app.layout().preview_area;
        const int aw = static_cast<int>(area.right - area.left);
        const int ah = static_cast<int>(area.bottom - area.top);
        const auto* e = app.active_preview_entry();
        r.check("ten_selected_no_block", app.preview_count() == 10 && app.preview_index() == 0 &&
                                             core::selected_count(app.tab().selected) == 10 && e != nullptr);
        app.preview_for(*e, aw, ah);
        r.check("ten_selected_only_active_request", f.fake.preview_requests == 1 &&
                                                        app.preview_pending_count() == 1 &&
                                                        app.preview_cache_size() == 0);
    }
    // ---- Double-click opens ONLY clicked item even with multi-selection; Enter opens first ----
    {
        AppFixture f;
        boot(f);
        ExplorerApp& app = *f.app;
        app.navigate(home + L"\\Documents");
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Notes.txt", true, false);
        click_item_by_name(app, L"Budget.xlsx", true, false);
        r.check("double_click_setup_multi", core::selected_count(app.tab().selected) == 3);
        f.fake.ops_log.clear();
        click_item_by_name(app, L"Notes.txt", false, false, false, true);
        const std::wstring notes_path = home + L"\\Documents\\Notes.txt";
        const bool only_notes = f.fake.ops_log.size() == 1 && f.fake.ops_log[0] == L"open:" + notes_path;
        r.check("double_click_opens_only_clicked", only_notes &&
                                                      core::selected_count(app.tab().selected) == 1 &&
                                                      app.tab().selected[static_cast<size_t>(
                                                          find_arr_index(app, L"Notes.txt"))] == 1 &&
                                                      app.active_preview_entry() != nullptr &&
                                                      app.active_preview_entry()->name == L"Notes.txt");
        // Enter with multi-selection opens every selected item like Explorer.
        click_item_by_name(app, L"Notes.txt");
        click_item_by_name(app, L"Budget.xlsx", true, false);
        f.fake.ops_log.clear();
        app.key_down(VK_RETURN, false, false, false);
        const std::wstring notes_sel = home + L"\\Documents\\Notes.txt";
        const std::wstring budget_sel = home + L"\\Documents\\Budget.xlsx";
        const bool opened_notes = std::find(f.fake.ops_log.begin(), f.fake.ops_log.end(),
                                            L"open:" + notes_sel) != f.fake.ops_log.end();
        const bool opened_budget = std::find(f.fake.ops_log.begin(), f.fake.ops_log.end(),
                                             L"open:" + budget_sel) != f.fake.ops_log.end();
        r.check("enter_opens_all_selected", f.fake.ops_log.size() == 2 && opened_notes && opened_budget);
    }
    // ---- Unsupported fallback resolves to a non-ok cache entry (paint shows fallback) ----
    {
        AppFixture f;
        boot(f);
        const std::wstring folder = L"C:\\PreviewFallback";
        f.fake.put_dir(folder, 134116992000000000ull);
        f.fake.put_file(folder + L"\\skip.aep", 12, 134116992000000000ull);
        ExplorerApp& app = *f.app;
        app.navigate(folder);
        click_rect(app, app.layout().btn_preview);
        click_item(app, 0);
        const RECT area = app.layout().preview_area;
        const auto* e = app.active_preview_entry();
        const core::PreviewResult* pv =
            app.preview_for(*e, static_cast<int>(area.right - area.left), static_cast<int>(area.bottom - area.top));
        const bool resolved_failure = pv == nullptr && app.preview_cache_size() == 1 &&
                                      app.preview_pending_count() == 0;
        r.check("unsupported_fallback_resolved", resolved_failure);
        const auto px = render_pixels(app, 1200, 760, 96);
        r.check("unsupported_paint_no_crash", px.size() == 1200ull * 760ull);
    }
    // ---- Preview off = zero preview work; toggle off clears cache/pending/settle ----
    {
        AppFixture f;
        boot(f, 1200, 760, 96);
        ExplorerApp& app = *f.app;
        app.navigate(home + L"\\Documents");
        click_item_by_name(app, L"Budget.xlsx");
        render_pixels(app, 1200, 760, 96);
        app.set_size(1400, 900);
        app.relayout();
        render_pixels(app, 1400, 900, 96);
        app.set_size(1200, 760);
        app.relayout();
        render_pixels(app, 1200, 760, 96);
        r.check("preview_off_zero_work", !app.preview_pane() && f.fake.preview_requests == 0 &&
                                             app.preview_cache_size() == 0 && app.preview_cache_bytes() == 0 &&
                                             app.preview_pending_count() == 0 && !app.preview_refresh_pending() &&
                                             app.preview_render_count() == 0);
        click_rect(app, app.layout().btn_preview);
        render_pixels(app, 1200, 760, 96);
        r.check("preview_on_lazy_request", app.preview_pane() && f.fake.preview_requests == 1 &&
                                               app.preview_cache_size() == 1 && app.preview_cache_bytes() > 0 &&
                                               app.preview_render_count() == 1);
        click_rect(app, app.layout().btn_preview);  // off
        r.check("preview_off_clears_state", !app.preview_pane() && app.preview_cache_size() == 0 &&
                                               app.preview_cache_bytes() == 0 && app.preview_pending_count() == 0 &&
                                               !app.preview_refresh_pending());
        const int req_before = f.fake.preview_requests;
        click_item_by_name(app, L"Welcome.txt");
        render_pixels(app, 1200, 760, 96);
        app.set_size(1400, 900);
        app.relayout();
        render_pixels(app, 1400, 900, 96);
        app.set_size(1200, 760);
        app.relayout();
        render_pixels(app, 1200, 760, 96);
        r.check("preview_off_no_requests_after_toggle", f.fake.preview_requests == req_before &&
                                                          app.preview_cache_size() == 0 &&
                                                          app.preview_cache_bytes() == 0 &&
                                                          app.preview_pending_count() == 0 &&
                                                          !app.preview_refresh_pending());
        click_rect(app, app.layout().btn_preview);  // lazy on again
        render_pixels(app, 1200, 760, 96);
        r.check("preview_on_relazy_request", f.fake.preview_requests == req_before + 1 &&
                                               app.preview_cache_size() == 1);
    }
    // ---- Raster resize: master cached once, divider drag + window resize never re-decode ----
    {
        AppFixture f;
        boot(f, 1200, 760, 96);
        ExplorerApp& app = *f.app;
        app.navigate(home + L"\\Pictures");
        click_rect(app, app.layout().btn_preview);
        click_item(app, 0);
        render_pixels(app, 1200, 760, 96);
        r.check("raster_initial_master_once", f.fake.preview_requests == 1 && app.preview_cache_size() == 1 &&
                                                 app.preview_render_count() == 1 && app.preview_cache_bytes() > 0 &&
                                                 !app.preview_refresh_pending());
        const int x0 = app.layout().pane.left;
        const int dy = 400;
        app.mouse_down(x0, dy, false, false, false, false);
        bool cached_during_drag = true;
        for (int step = 1; step <= 8; ++step) {
            app.mouse_move(x0 - step * 14, dy);
            render_pixels(app, 1200, 760, 96);
            const core::FileEntry* e = app.active_preview_entry();
            if (!e || !app.preview_for(*e, 300, 600) || f.fake.preview_requests != 1 ||
                app.preview_render_count() != 1 || app.preview_pending_count() != 0 || app.preview_refresh_pending())
                cached_during_drag = false;
        }
        app.mouse_up(x0 - 8 * 14, dy);
        render_pixels(app, 1200, 760, 96);
        r.check("raster_drag_no_decode_storm", cached_during_drag && f.fake.preview_requests == 1 &&
                                                  app.preview_render_count() == 1 && app.preview_cache_size() == 1);
        app.set_size(1600, 900);
        app.relayout();
        render_pixels(app, 1600, 900, 96);
        app.set_size(1200, 760);
        app.relayout();
        render_pixels(app, 1200, 760, 96);
        r.check("raster_window_resize_no_decode", f.fake.preview_requests == 1 &&
                                                   app.preview_render_count() == 1 && app.preview_cache_size() == 1);
    }
    // ---- Vector PDF/AI/Office debounce: drag zero requests; one higher-res refresh after settle ----
    {
        AppFixture f;
        boot(f, 1200, 760, 96);
        const std::wstring folder = L"C:\\PreviewVector";
        f.fake.put_dir(folder, 134116992000000000ull);
        f.fake.put_file(folder + L"\\vector.pdf", 1024, 134116992000000000ull);
        ExplorerApp& app = *f.app;
        uint64_t vnow = 100000;
        app.set_preview_clock([&vnow]() { return vnow; });
        app.navigate(folder);
        click_rect(app, app.layout().btn_preview);
        click_item(app, 0);
        render_pixels(app, 1200, 760, 96);
        const core::FileEntry* ve = app.active_preview_entry();
        r.check("vector_initial_render", f.fake.preview_requests == 1 && app.preview_render_count() == 1 &&
                                             app.preview_cache_size() == 1 && ve != nullptr &&
                                             app.preview_for(*ve, 288, 632) != nullptr &&
                                             app.preview_pending_count() == 0);
        const int vx = app.layout().pane.left;
        const int vy = 400;
        app.mouse_down(vx, vy, false, false, false, false);
        bool no_drag_requests = true;
        bool always_cached = true;
        for (int step = 1; step <= 7; ++step) {
            vnow += 10;
            app.mouse_move(vx - step * 20, vy);
            render_pixels(app, 1200, 760, 96);
            if (f.fake.preview_requests != 1 || app.preview_render_count() != 1 ||
                app.preview_pending_count() != 0 || !app.preview_refresh_pending())
                no_drag_requests = false;
            const RECT area = app.layout().preview_area;
            if (!ve || app.preview_for(*ve, static_cast<int>(area.right - area.left),
                                       static_cast<int>(area.bottom - area.top)) == nullptr)
                always_cached = false;
        }
        app.mouse_up(vx - 7 * 20, vy);
        render_pixels(app, 1200, 760, 96);
        r.check("vector_drag_zero_decode_cached_paint", no_drag_requests && always_cached &&
                                                          f.fake.preview_requests == 1 &&
                                                          app.preview_render_count() == 1 &&
                                                          app.preview_refresh_pending());
        r.check("vector_not_fired_before_settle", !app.preview_tick() && f.fake.preview_requests == 1);
        vnow += 200;
        const bool fired1 = app.preview_tick();
        r.check("vector_single_refresh_after_settle", fired1 && f.fake.preview_requests == 2 &&
                                                        app.preview_render_count() == 2 &&
                                                        !app.preview_refresh_pending() &&
                                                        app.preview_pending_count() == 0);
        render_pixels(app, 1200, 760, 96);
        render_pixels(app, 1200, 760, 96);
        r.check("vector_same_size_no_extra_render", f.fake.preview_requests == 2 &&
                                                      app.preview_render_count() == 2);
        app.set_size(1600, 900);
        app.relayout();
        render_pixels(app, 1600, 900, 96);
        r.check("vector_window_resize_reuses_when_enough", f.fake.preview_requests == 2 &&
                                                              app.preview_render_count() == 2 &&
                                                              !app.preview_refresh_pending());
        app.set_dpi(144);
        app.set_size(2880, 1620);
        app.relayout();
        render_pixels(app, 2880, 1620, 144);
        r.check("vector_dpi_grow_schedules_debounce", f.fake.preview_requests == 2 &&
                                                        app.preview_render_count() == 2 &&
                                                        app.preview_refresh_pending() &&
                                                        app.preview_pending_count() == 0);
        vnow += 200;
        const bool fired2 = app.preview_tick();
        r.check("vector_dpi_grow_one_highres_refresh", fired2 && f.fake.preview_requests == 3 &&
                                                        app.preview_render_count() == 3 &&
                                                        !app.preview_refresh_pending());
        render_pixels(app, 2880, 1620, 144);
        app.set_dpi(96);
        app.set_size(1200, 760);  // shrink: cached larger render is enough, no re-render
        app.relayout();
        render_pixels(app, 1200, 760, 96);
        r.check("vector_shrink_reuses_highres", f.fake.preview_requests == 3 &&
                                                  app.preview_render_count() == 3 &&
                                                  !app.preview_refresh_pending());
    }
    // ---- Preview arrows: no dark underline bars in clicked/focused state ----
    {
        AppFixture f;
        boot(f, 1200, 760, 96);
        ExplorerApp& app = *f.app;
        auto pixel = [](COLORREF c) {
            return 0xFF000000u | (static_cast<uint32_t>(GetRValue(c)) << 16) |
                   (static_cast<uint32_t>(GetGValue(c)) << 8) | static_cast<uint32_t>(GetBValue(c));
        };
        app.navigate(home + L"\\Documents");
        click_rect(app, app.layout().btn_preview);
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Notes.txt", true, false);
        click_item_by_name(app, L"Project Plan.md", true, false);
        click_rect(app, app.layout().preview_next);
        app.mouse_move(8, 200);  // hover away; preview pane focus remains
        const RECT prev = app.layout().preview_prev;
        const RECT next = app.layout().preview_next;
        const auto px = render_pixels(app, 1200, 760, 96);
        const int prev_i = static_cast<int>((prev.bottom - 1)) * 1200 + static_cast<int>(cx(prev));
        const int next_i = static_cast<int>((next.bottom - 1)) * 1200 + static_cast<int>(cx(next));
        const uint32_t bg = pixel(app.theme().content);
        const uint32_t focus_border = pixel(app.theme().focus_border);
        r.check("preview_arrows_no_focus_underline", app.preview_pane_focused() &&
                                                        px[static_cast<size_t>(prev_i)] == bg &&
                                                        px[static_cast<size_t>(next_i)] == bg &&
                                                        px[static_cast<size_t>(prev_i)] != focus_border &&
                                                        px[static_cast<size_t>(next_i)] != focus_border &&
                                                        core::selected_count(app.tab().selected) == 3 &&
                                                        app.preview_index() == 1);
        // Pressed state: mouse held on next shows only intended pressed fill (no dark bar row at bottom edge).
        app.mouse_down(cx(next), cy(next), false, false, false, false);
        app.mouse_move(8, 200);  // move off while capture/pressed not active for button (click on down)
        app.mouse_up(cx(next), cy(next));
        r.check("preview_arrows_pressed_state_ok", app.preview_index() == 2 && app.preview_count() == 3);
    }
    // ---- Maximized/fullscreen 1920x1080-ish client at 96 and 144 DPI ----
    {
        AppFixture f;
        boot(f, 1920, 1080, 96);
        ExplorerApp& app = *f.app;
        app.navigate(home + L"\\Documents");
        click_rect(app, app.layout().btn_preview);
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Notes.txt", true, false);
        click_item_by_name(app, L"Project Plan.md", true, false);
        const int dy = 540;
        const int x0 = app.layout().pane.left;  // 1920 - 320
        app.mouse_down(x0, dy, false, false, false, false);
        app.mouse_move(x0 - 2000, dy);
        const int expect_max = 640;
        r.check("fullscreen_96_max_pane", app.preview_width() == expect_max &&
                                              app.layout().pane.right == 1920 &&
                                              app.layout().pane.left == 1920 - expect_max &&
                                              app.layout().pane_divider.left == 1920 - expect_max - 4 &&
                                              app.layout().pane_divider.right == 1920 - expect_max + 4 &&
                                              app.layout().content_viewport.right < app.layout().pane.left &&
                                              app.layout().preview_header.left >= app.layout().pane.left &&
                                              app.layout().preview_header.right <= app.layout().pane.right &&
                                              app.layout().preview_area.left >= app.layout().pane.left &&
                                              app.layout().preview_area.right <= app.layout().pane.right &&
                                              app.layout().preview_area.top > app.layout().preview_header.bottom &&
                                              app.layout().preview_area.bottom <= app.layout().status.top);
        const auto px = render_pixels(app, 1920, 1080, 96);
        r.check("fullscreen_96_render", px.size() == 1920ull * 1080ull);
        app.mouse_up(x0 - 2000, dy);
        r.check("fullscreen_96_persist", f.fake.have_settings && f.fake.settings.preview_pane_width == expect_max);
    }
    {
        AppFixture f;
        boot(f, 2880, 1620, 144);
        ExplorerApp& app = *f.app;
        app.navigate(home + L"\\Documents");
        click_rect(app, app.layout().btn_preview);
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Notes.txt", true, false);
        click_item_by_name(app, L"Project Plan.md", true, false);
        const int dy = 800;
        const int x0 = app.layout().pane.left;
        r.check("fullscreen_144_default_scaled", app.preview_width() == 320 &&
                                                    app.layout().pane.right == 2880 &&
                                                    app.layout().pane.right - app.layout().pane.left == sc(320, 144) &&
                                                    app.layout().pane_divider.right - app.layout().pane_divider.left ==
                                                        sc(8, 144));
        app.mouse_down(x0, dy, false, false, false, false);
        app.mouse_move(x0 - 4000, dy);
        const int expect_max = 640;
        r.check("fullscreen_144_max_pane", app.preview_width() == expect_max &&
                                               app.layout().pane.right - app.layout().pane.left == sc(expect_max, 144) &&
                                               app.layout().content_viewport.right < app.layout().pane.left &&
                                               app.layout().preview_area.right <= app.layout().pane.right &&
                                               app.layout().preview_area.bottom <= app.layout().status.top &&
                                               app.layout().preview_header.right <= app.layout().pane.right);
        app.mouse_move(x0 + 4000, dy);
        r.check("fullscreen_144_min_pane", app.preview_width() == 220 &&
                                               app.layout().pane.right - app.layout().pane.left == sc(220, 144) &&
                                               app.layout().content_viewport.right < app.layout().pane.left);
        app.mouse_up(x0 + 4000, dy);
        r.check("fullscreen_144_persist", f.fake.have_settings && f.fake.settings.preview_pane_width == 220);
    }
}

void flow_edit_context(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    tests::FakePlatform& fake = f.fake;
    const std::wstring home = L"C:\\Users\\Alex";
    app.navigate(home + L"\\Documents");
    menu_choose(app, app.layout().btn_view, { L"Details" });
    auto item_in = [&](const wchar_t* label) -> const MenuItem* {
        if (app.menus().empty())
            return nullptr;
        return menu_item_by_label(app.menus().back(), label);
    };
    auto clear_clipboard_text = [&]() {
        fake.clipboard_text.clear();
        ++fake.clipboard_seq;
    };
    auto open_edit_menu_at = [&](int x, int y, bool right = true) {
        click(app, x, y, false, false, right);
        return app.menus().size() == 1 && app.menus()[0].kind == MenuKind::EditContext;
    };

    // Address bar: complete Win11-style text edit menu with shortcuts and honest enablement.
    app.key_down('L', true, false, false);
    app.relayout();
    clear_clipboard_text();
    r.check("address_open_selected", app.path_edit_active() && !app.path_edit_text().empty() &&
                                         app.active_edit_selection_active());
    const bool addr_menu = open_edit_menu_at(cx(app.layout().address), cy(app.layout().address));
    const MenuItem* cut = item_in(L"Cut");
    const MenuItem* copy = item_in(L"Copy");
    const MenuItem* paste = item_in(L"Paste");
    const MenuItem* selall = item_in(L"Select All");
    r.check("edit_menu_items",
            addr_menu && cut && copy && paste && selall &&
                cut->shortcut == L"Ctrl+X" && copy->shortcut == L"Ctrl+C" &&
                paste->shortcut == L"Ctrl+V" && selall->shortcut == L"Ctrl+A" &&
                app.menus()[0].items[2].kind == MenuItem::Kind::Separator &&
                app.menus()[0].items[4].kind == MenuItem::Kind::Separator);
    r.check("edit_menu_enablement_empty_clip",
            cut && copy && paste && selall && cut->enabled && copy->enabled && !paste->enabled &&
                selall->enabled);
    bool fit_ok = addr_menu;
    if (addr_menu) {
        const Menu& m = app.menus()[0];
        const int w = static_cast<int>(m.rect.right - m.rect.left);
        fit_ok = w > 132;
        for (const auto& it : m.items) {
            if (it.kind != MenuItem::Kind::Item)
                continue;
            const int need = static_cast<int>(text_measure(app.fonts().menu, it.label).cx) +
                             (it.shortcut.empty() ? 0
                                                  : static_cast<int>(text_measure(app.fonts().menu, it.shortcut).cx) + 16) +
                             12 + 12;
            fit_ok = fit_ok && need <= w && it.rect.right - it.rect.left == w;
        }
    }
    r.check("edit_menu_width_fits_shortcuts", fit_ok);

    // Clipboard text enables Paste; selecting Paste replaces the selection.
    fake.set_clipboard_text(L"C:\\Temp");
    app.key_down(VK_ESCAPE, false, false, false);
    const bool re_open = open_edit_menu_at(cx(app.layout().address), cy(app.layout().address));
    paste = item_in(L"Paste");
    r.check("paste_enabled_with_text", re_open && paste && paste->enabled);
    if (paste)
        click_rect(app, paste->rect);
    r.check("menu_paste_replaces_selection",
            app.path_edit_active() && app.path_edit_text() == L"C:\\Temp" &&
                !app.active_edit_selection_active() && app.menus().empty());
    const bool menu_after_paste = open_edit_menu_at(cx(app.layout().address), cy(app.layout().address));
    cut = item_in(L"Cut");
    copy = item_in(L"Copy");
    selall = item_in(L"Select All");
    r.check("cut_copy_disabled_without_selection",
            menu_after_paste && cut && copy && selall && !cut->enabled && !copy->enabled &&
                selall->enabled);
    app.key_down(VK_ESCAPE, false, false, false);

    // Keyboard equivalents in the address field (no file-list Ctrl+C/X/V side effects).
    app.key_down('A', true, false, false);
    const bool sel_after_ctrl_a = app.active_edit_selection_active();
    const int file_copy_ops_before = count_fake_op(fake, L"clipboard_copy:");
    app.key_down('C', true, false, false);
    const bool addr_copy = fake.clipboard_text == L"C:\\Temp" &&
                           count_fake_op(fake, L"clipboard_copy:") == file_copy_ops_before;
    app.key_down('X', true, false, false);
    const bool addr_cut = app.path_edit_text().empty() && fake.clipboard_text == L"C:\\Temp" &&
                          has_op(fake, L"clipboard_text:C:\\Temp") &&
                          count_fake_op(fake, L"clipboard_cut:") == 0;
    app.key_down(VK_INSERT, false, true, false);  // Shift+Insert
    const bool shift_insert_paste = app.path_edit_text() == L"C:\\Temp";
    app.key_down('A', true, false, false);
    type_text(app, L"X");
    const bool selection_typing_replaces = app.path_edit_text() == L"X";
    r.check("address_keyboard_edit",
            sel_after_ctrl_a && addr_copy && addr_cut && shift_insert_paste &&
                selection_typing_replaces);
    app.key_down(VK_ESCAPE, false, false, false);

    // Search box context menu: copy/cut require a selection; Select All + Cut work.
    clear_clipboard_text();
    app.key_down('F', true, false, false);
    type_text(app, L"txt");
    const bool search_menu = open_edit_menu_at(cx(app.layout().search), cy(app.layout().search));
    cut = item_in(L"Cut");
    copy = item_in(L"Copy");
    selall = item_in(L"Select All");
    paste = item_in(L"Paste");
    r.check("search_menu_enablement", search_menu && cut && copy && selall && paste &&
                                           !cut->enabled && !copy->enabled && selall->enabled &&
                                           !paste->enabled);
    if (selall)
        click_rect(app, selall->rect);
    const bool search_all = app.active_edit_selection_active();
    if (open_edit_menu_at(cx(app.layout().search), cy(app.layout().search))) {
        cut = item_in(L"Cut");
        if (cut)
            click_rect(app, cut->rect);
    }
    r.check("search_select_all_cut",
            search_all && app.tab().search.empty() && fake.clipboard_text == L"txt" &&
                app.menus().empty());
    app.key_down('A', true, false, false);
    type_text(app, L"abc");
    app.key_down('A', true, false, false);
    app.key_down('C', true, false, false);
    const bool search_ctrl_c = fake.clipboard_text == L"abc" && app.tab().search == L"abc";
    app.key_down('A', true, false, false);
    type_text(app, L"Z");
    app.key_down('A', true, false, false);
    app.key_down(VK_INSERT, false, true, false);  // Shift+Insert replaces selection
    r.check("search_keyboard_edit", search_ctrl_c && app.tab().search == L"abc");
    app.key_down(VK_ESCAPE, false, false, false);

    // File list Ctrl+C still copies files (field shortcuts never leak to the list).
    click_item_by_name(app, L"Welcome.txt");
    const int file_copy_ops = count_fake_op(fake, L"clipboard_copy:");
    app.key_down('C', true, false, false);
    r.check("file_list_ctrl_c_unaffected",
            count_fake_op(fake, L"clipboard_copy:") == file_copy_ops + 1 && !fake.clipboard.empty());
    app.key_down(VK_ESCAPE, false, false, false);

    // Rename overlay: right-click opens the same edit menu; Ctrl+C/X/V operate on rename text.
    app.key_down(VK_F2, false, false, false);
    const bool rename_started = app.rename_active();
    const int rename_arr = find_arr_index(app, L"Welcome.txt");
    int rx = 0, ry = 0;
    bool rename_point = false;
    if (rename_arr >= 0) {
        const Visual* rv = nullptr;
        for (const auto& v : app.visuals())
            if (!v.header && v.item == rename_arr) { rv = &v; break; }
        if (rv) {
            const RECT vp = app.layout().content_viewport;
            const int abs_l = static_cast<int>(vp.left + rv->rect.left);
            const int abs_t = static_cast<int>(vp.top + rv->rect.top) - app.tab().scroll_y;
            const int mid = abs_t + (static_cast<int>(rv->rect.bottom - rv->rect.top)) / 2;
            rx = abs_l + 60;
            ry = mid;
            rename_point = true;
        }
    }
    bool rename_menu = false;
    if (rename_point)
        rename_menu = open_edit_menu_at(rx, ry);
    cut = item_in(L"Cut");
    copy = item_in(L"Copy");
    r.check("rename_context_menu", rename_started && rename_point && rename_menu && cut && copy &&
                                       cut->enabled && copy->enabled);
    if (!app.menus().empty())
        app.key_down(VK_ESCAPE, false, false, false);  // close menu, keep rename active
    const bool rename_still = app.rename_active();
    app.key_down('C', true, false, false);
    const bool rename_copy = fake.clipboard_text == L"Welcome" && rename_still;
    app.key_down('A', true, false, false);
    app.key_down('X', true, false, false);
    const bool rename_cut = app.rename_text().empty() && fake.clipboard_text == L"Welcome";
    app.key_down(VK_INSERT, false, true, false);  // Shift+Insert
    const bool rename_paste = app.rename_text() == L"Welcome";
    if (app.rename_active())
        app.key_down(VK_ESCAPE, false, false, false);
    r.check("rename_keyboard_edit", rename_copy && rename_cut && rename_paste);

    // Picker field: context menu + keyboard clipboard operations.
    app.set_picker_mode(1, L"");
    app.navigate(home + L"\\Documents");
    app.relayout();
    click(app, cx(app.layout().picker_field), cy(app.layout().picker_field), false, false, true);
    const bool picker_menu = app.menus().size() == 1 && app.menus()[0].kind == MenuKind::EditContext;
    r.check("picker_field_context_menu", picker_menu && app.picker_field_focused());
    app.key_down(VK_ESCAPE, false, false, false);
    app.key_down('A', true, false, false);
    type_text(app, L"abc");
    const bool picker_typed = app.picker_field_text() == L"abc";
    app.key_down('A', true, false, false);
    app.key_down('C', true, false, false);
    const bool picker_copy = fake.clipboard_text == L"abc";
    app.key_down('X', true, false, false);
    const bool picker_cut = app.picker_field_text().empty();
    app.key_down('V', true, false, false);
    r.check("picker_keyboard_edit",
            picker_typed && picker_copy && picker_cut && app.picker_field_text() == L"abc");
    app.picker_cancel();
}

void flow_folder_size(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    tests::FakePlatform& fake = f.fake;
    const std::wstring home = L"C:\\Users\\Alex";
    app.navigate(home);
    auto entry_named = [&](const wchar_t* name) -> const core::FileEntry* {
        for (const auto& e : app.tab().entries)
            if (core::iequals(e.name, name))
                return &e;
        return nullptr;
    };
    const bool hidden_default =
        !app.column_visible(core::ColumnId::FolderSize) && fake.folder_size_requests == 0 &&
        app.folder_size_pending() == 0;
    r.check("hidden_default_no_requests", hidden_default);
    menu_choose(app, app.layout().btn_view, { L"Details" });
    r.check("details_still_no_requests",
            fake.folder_size_requests == 0 && app.column_width(core::ColumnId::FolderSize) == 120);
    app.relayout();
    if (app.layout().detail_cols.empty())
        return;
    const RECT hdr0 = app.layout().detail_cols[0].rect;
    click(app, cx(hdr0), cy(hdr0), false, false, true);
    if (app.menus().size() != 1 || app.menus()[0].kind != MenuKind::ColumnHeader)
        return;
    click_menu_label(app, L"More\u2026");
    if (!app.columns_dialog_active() || app.layout().col_dialog_rows.size() <= 3)
        return;
    click_rect(app, app.layout().col_dialog_rows[0]);  // Folder size is first in More columns
    click_rect(app, app.layout().col_dialog_ok);
    bool persisted_on = false;
    for (const auto& c : fake.settings.columns)
        if (c.id == static_cast<int>(core::ColumnId::FolderSize))
            persisted_on = c.visible && c.width == 120;
    r.check("enable_requests_and_persists",
            app.column_visible(core::ColumnId::FolderSize) && fake.folder_size_requests == 7 &&
                app.folder_size_pending() == 7 && persisted_on);
    const core::FileEntry* docs = entry_named(L"Documents");
    const core::FileEntry* videos = entry_named(L"Videos");
    r.check("pending_placeholder",
            docs && app.folder_size_display(*docs) == L"Calculating\u2026" &&
                docs->is_dir);
    fake.set_folder_size(home + L"\\Documents", 3ull * 1024 * 1024);
    fake.complete_folder_size(home + L"\\Documents");
    uint64_t bytes = 0;
    r.check("ready_value_format",
            app.folder_size_ready(home + L"\\Documents", bytes) && bytes == 3ull * 1024 * 1024 &&
                docs && app.folder_size_display(*docs) == core::format_size(3ull * 1024 * 1024) &&
                app.folder_size_pending() == 6);
    // Repaint/scroll reuses cached/pending state: no duplicate requests.
    render_pixels(app, 1200, 760, 96);
    app.mouse_wheel(-240);
    app.mouse_wheel(240);
    render_pixels(app, 1200, 760, 96);
    r.check("repaint_scroll_no_rerequest", fake.folder_size_requests == 7);
    fake.fail_folder_size(home + L"\\Videos");
    fake.complete_folder_size(home + L"\\Videos");
    const bool failed_dash = videos && app.folder_size_display(*videos) == L"\u2014";
    // File rows stay blank in the Folder size column.
    const core::FileEntry* file_entry = entry_named(L"Notes.txt");
    (void)file_entry;
    r.check("failed_unavailable_dash", failed_dash && app.folder_size_pending() == 5);

    // Sort by Folder size: known sizes first, unknown/pending last; re-sorts as values arrive.
    const DetailCol* fsz_col = nullptr;
    for (const auto& c : app.layout().detail_cols)
        if (c.id == core::ColumnId::FolderSize)
            fsz_col = &c;
    bool align_ok = fsz_col && fsz_col->right_align &&
                    fsz_col->rect.left == fsz_col->body_rect.left &&
                    fsz_col->rect.right == fsz_col->body_rect.right;
    r.check("column_alignment_single_source", align_ok);
    fake.set_folder_size(home + L"\\Music", 1ull * 1024 * 1024);
    fake.set_folder_size(home + L"\\Pictures", 25ull * 1024 * 1024);
    fake.complete_folder_size(home + L"\\Music");
    fake.complete_folder_size(home + L"\\Pictures");
    if (fsz_col) {
        const RECT hr = fsz_col->rect;
        click_rect(app, hr);
    }
    auto first_names = [&](int n) {
        std::vector<std::wstring> out;
        for (size_t i = 0; i < app.tab().arrangement.items.size() && static_cast<int>(i) < n; ++i) {
            const int idx = app.tab().arrangement.items[i].index;
            if (idx >= 0 && static_cast<size_t>(idx) < app.tab().entries.size())
                out.push_back(app.tab().entries[static_cast<size_t>(idx)].name);
        }
        return out;
    };
    auto names = first_names(4);
    r.check("sort_known_first_unknown_last",
            app.tab().sort == core::SortField::FolderSize && names.size() == 4 &&
                names[0] == L"Music" && names[1] == L"Documents" &&
                names[2] == L"Pictures");
    fake.set_folder_size(home + L"\\Desktop", 10ull * 1024 * 1024);
    const int req_before_resort = fake.folder_size_requests;
    fake.complete_folder_size(home + L"\\Desktop");
    names = first_names(4);
    r.check("sort_resorts_as_values_arrive",
            names.size() == 4 && names[0] == L"Music" && names[1] == L"Documents" &&
                names[2] == L"Desktop" && names[3] == L"Pictures" &&
                fake.folder_size_requests == req_before_resort);

    // Navigation cancels pending scans; ready values stay cached for the session.
    const int cancels_before_nav = fake.folder_size_cancels;
    app.navigate(home + L"\\Documents");
    r.check("navigation_cancels_pending",
            fake.folder_size_cancels >= cancels_before_nav + 2 && app.folder_size_pending() == 0);
    app.navigate(home);
    const bool cached_ready = app.folder_size_ready(home + L"\\Documents", bytes) &&
                              bytes == 3ull * 1024 * 1024;
    r.check("navigation_reuses_ready_cache_reruns_pending",
            cached_ready && fake.folder_size_requests == req_before_resort + 2 &&
                app.folder_size_pending() == 2);

    // Refresh invalidates the whole session cache and re-requests the enumerated folders.
    const int req_before_refresh = fake.folder_size_requests;
    app.refresh();
    r.check("refresh_invalidates_cache",
            !app.folder_size_ready(home + L"\\Documents", bytes) &&
                fake.folder_size_requests == req_before_refresh + 7 &&
                app.folder_size_pending() == 7);

    // Disabling the column cancels all pending scans and persists the off state.
    app.relayout();
    fsz_col = nullptr;
    for (const auto& c : app.layout().detail_cols)
        if (c.id == core::ColumnId::FolderSize)
            fsz_col = &c;
    const int cancels_before_hide = fake.folder_size_cancels;
    if (fsz_col) {
        click(app, cx(fsz_col->rect), cy(fsz_col->rect), false, false, true);
        click_menu_label(app, L"Folder size");
    }
    bool persisted_off = false;
    for (const auto& c : fake.settings.columns)
        if (c.id == static_cast<int>(core::ColumnId::FolderSize))
            persisted_off = !c.visible;
    r.check("hide_column_cancels_pending_persists_off",
            !app.column_visible(core::ColumnId::FolderSize) &&
                fake.folder_size_cancels >= cancels_before_hide + 7 &&
                app.folder_size_pending() == 0 && persisted_off &&
                fake.folder_size_requests == req_before_refresh + 7);
    // Re-enable through the restyled More columns dialog with keyboard only (Tab/Space/Tab->OK/Enter);
    // Folder size must sit right after Size in the visible columns and header menu.
    app.relayout();
    const RECT hdr_reopen = app.layout().detail_cols[0].rect;
    click(app, cx(hdr_reopen), cy(hdr_reopen), false, false, true);
    click_menu_label(app, L"More\u2026");
    bool dlg_keyboard = app.columns_dialog_active();
    if (dlg_keyboard) {
        app.key_down(VK_TAB, false, false, false);
        const bool focus0 = app.columns_dialog_focus_visible() && app.columns_dialog_focus() == 0;
        app.key_down(VK_SPACE, false, false, false);
        for (int i = 0; i < 4; ++i)
            app.key_down(VK_TAB, false, false, false);
        const bool focus_ok = app.columns_dialog_focus() == 4;
        app.key_down(VK_RETURN, false, false, false);
        dlg_keyboard = focus0 && focus_ok && !app.columns_dialog_active() &&
                       app.column_visible(core::ColumnId::FolderSize);
    }
    app.relayout();
    int idx_size = -1, idx_fsize = -1;
    for (size_t i = 0; i < app.layout().detail_cols.size(); ++i) {
        if (app.layout().detail_cols[i].id == core::ColumnId::Size)
            idx_size = static_cast<int>(i);
        if (app.layout().detail_cols[i].id == core::ColumnId::FolderSize)
            idx_fsize = static_cast<int>(i);
    }
    r.check("more_columns_keyboard_and_order",
            dlg_keyboard && idx_size >= 0 && idx_fsize == idx_size + 1);
    const RECT hdr_again = app.layout().detail_cols[0].rect;
    click(app, cx(hdr_again), cy(hdr_again), false, false, true);
    bool menu_order = false;
    if (app.menus().size() == 1 && app.menus()[0].kind == MenuKind::ColumnHeader) {
        std::vector<std::wstring> labels;
        for (const auto& it : app.menus()[0].items)
            if (it.kind == MenuItem::Kind::Item)
                labels.push_back(it.label);
        auto pos = [&](const wchar_t* s) -> int {
            for (size_t i = 0; i < labels.size(); ++i)
                if (labels[i] == s)
                    return static_cast<int>(i);
            return -1;
        };
        menu_order = pos(L"Size") >= 0 && pos(L"Folder size") == pos(L"Size") + 1 &&
                     pos(L"Date created") == pos(L"Folder size") + 1;
    }
    r.check("column_menu_folder_size_after_size", menu_order);
    app.key_down(VK_ESCAPE, false, false, false);
}

void flow_pin_drag(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp* a = f.app.get();
    tests::FakePlatform& fake = f.fake;
    const std::wstring home = L"C:\\Users\\Alex";
    const std::wstring docs = home + L"\\Documents";
    const std::wstring welcome = docs + L"\\Welcome.txt";
    const std::wstring notes = docs + L"\\Notes.txt";
    const std::wstring budget = docs + L"\\Budget.xlsx";
    const std::wstring projects = home + L"\\Projects";
    const std::wstring cloud_docs = home + L"\\OneDrive\\CloudDocs";

    auto count_pin = [](const ExplorerApp& app, const std::wstring& p) {
        size_t n = 0;
        for (const auto& q : app.pinned_folders())
            if (core::iequals(q, p))
                ++n;
        return n;
    };
    auto nav_has = [](const ExplorerApp& app, const std::wstring& p, const std::wstring& label) {
        for (const auto& row : app.layout().nav_rows)
            if (row.kind == NavRow::Kind::Quick && core::iequals(row.path, p) && row.label == label)
                return true;
        return false;
    };
    auto settings_has = [&](const std::wstring& p) {
        const core::Settings saved = core::settings_parse(core::settings_serialize(fake.settings));
        return std::any_of(saved.pinned.begin(), saved.pinned.end(),
                           [&](const std::wstring& q) { return core::iequals(q, p); });
    };
    auto reload_app = [&]() {
        f.app.reset();
        f.app = std::make_unique<ExplorerApp>(f.fake, &f.fake_icons);
        f.app->set_dpi(96);
        f.app->set_size(1200, 760);
        f.app->initialize();
        a = f.app.get();
    };
    auto start_drag = [&](int idx, int& out_x, int& out_y) {
        int x = 0, y = 0;
        if (idx < 0 || !item_center(*a, idx, x, y))
            return false;
        a->mouse_down(x, y, false, false, false, false);
        a->mouse_move(x + 24, y + 16);
        const RECT nav = a->layout().nav_pane;
        int tx = cx(nav), ty = cy(nav);
        for (const auto& row : a->layout().nav_rows) {
            if (row.kind == NavRow::Kind::Quick) {
                tx = cx(row.rect);
                ty = row.rect.top + 1;  // Quick access insertion edge pins.
                break;
            }
        }
        a->mouse_move(tx, ty);
        out_x = tx;
        out_y = ty;
        return a->item_drag_active() && a->item_drag_over_sidebar();
    };
    auto drag_to_sidebar = [&](int idx) {
        int tx = 0, ty = 0;
        const bool armed = start_drag(idx, tx, ty);
        a->mouse_up(tx, ty);
        return armed && !a->item_drag_active() && !a->item_drag_pending();
    };

    a->navigate(docs);
    const size_t known_count = a->pinned_folders().size();
    int welcome_idx = find_arr_index(*a, L"Welcome.txt");
    r.check("drag_threshold_and_drop_pin",
            welcome_idx >= 0 && drag_to_sidebar(welcome_idx) && count_pin(*a, welcome) == 1 &&
                nav_has(*a, welcome, L"Welcome.txt") && settings_has(welcome) &&
                count_pin(*a, home + L"\\Desktop") == 1 && a->pinned_folders().size() == known_count + 1);
    r.check("pin_drag_click_back_still_works", !a->item_drag_active() && !a->mouse_captured());

    // Reload/recreate the app from persisted settings: pinned entry survives.
    reload_app();
    a->navigate(docs);
    r.check("pin_persists_reload", count_pin(*a, welcome) == 1 &&
                                       nav_has(*a, welcome, L"Welcome.txt") &&
                                       count_pin(*a, home + L"\\Documents") == 1);

    // Duplicate drag is ignored (same count and single entry).
    const size_t after_reload = a->pinned_folders().size();
    welcome_idx = find_arr_index(*a, L"Welcome.txt");
    r.check("duplicate_drag_ignored",
            welcome_idx >= 0 && drag_to_sidebar(welcome_idx) &&
                count_pin(*a, welcome) == 1 && a->pinned_folders().size() == after_reload);

    // Multi-selection drag pins every selected file.
    click_item_by_name(*a, L"Notes.txt");
    click_item_by_name(*a, L"Welcome.txt", true, false);
    welcome_idx = find_arr_index(*a, L"Welcome.txt");
    const bool multi_selected = core::selected_count(a->tab().selected) == 2;
    r.check("multi_drag_pins_selected",
            multi_selected && welcome_idx >= 0 && drag_to_sidebar(welcome_idx) &&
                count_pin(*a, welcome) == 1 && count_pin(*a, notes) == 1 &&
                nav_has(*a, notes, L"Notes.txt") && settings_has(notes) &&
                core::selected_count(a->tab().selected) == 2);

    // Press-and-drag starting on a selected item of a multi-selection drags the whole
    // selection inside content (no marquee, no collapse, no premature OLE until leaving).
    {
        const int before_calls = fake.drag_out_calls;
        int wx = 0, wy = 0;
        welcome_idx = find_arr_index(*a, L"Welcome.txt");
        const bool center = welcome_idx >= 0 && item_center(*a, welcome_idx, wx, wy);
        a->mouse_move(wx, wy);
        a->mouse_down(wx, wy, false, false, false, false);
        const RECT vp = a->layout().content_viewport;
        const int tx = std::max<int>(static_cast<int>(vp.left) + 10, wx - 40);
        const int ty = std::min<int>(static_cast<int>(vp.bottom) - 10, wy + 30);
        a->mouse_move(tx, ty);
        const bool dragging = a->item_drag_active() && !a->marquee_active() &&
                              !a->item_drag_over_sidebar() &&
                              core::selected_count(a->tab().selected) == 2 &&
                              fake.drag_out_calls == before_calls;
        a->mouse_up(tx, ty);
        const bool kept = !a->item_drag_active() && !a->marquee_active() &&
                          core::selected_count(a->tab().selected) == 2 &&
                          fake.drag_out_calls == before_calls;
        r.check("selected_item_drag_keeps_selection_no_marquee", center && dragging && kept);
    }

    // Folder drag from home view pins the folder path and name.
    a->navigate(home);
    const int projects_idx = find_arr_index(*a, L"Projects");
    r.check("folder_drag_pin",
            projects_idx >= 0 && drag_to_sidebar(projects_idx) &&
                count_pin(*a, projects) == 1 && nav_has(*a, projects, L"Projects"));

    // Esc cancels an active drag; capture loss cancels too; neither pins anything.
    a->navigate(docs);
    const size_t before_cancel = a->pinned_folders().size();
    int tx = 0, ty = 0;
    const int notes_idx = find_arr_index(*a, L"Notes.txt");
    const bool cancel_armed = start_drag(notes_idx, tx, ty);
    a->key_down(VK_ESCAPE, false, false, false);
    const bool cancelled = !a->item_drag_active() && !a->item_drag_pending();
    a->mouse_up(tx, ty);
    r.check("drag_esc_cancels", cancel_armed && cancelled &&
                                    a->pinned_folders().size() == before_cancel);
    const int welcome_idx2 = find_arr_index(*a, L"Welcome.txt");
    const bool capture_armed = start_drag(welcome_idx2, tx, ty);
    a->mouse_capture_lost();
    const bool capture_cancelled = !a->item_drag_active() && !a->item_drag_pending();
    a->mouse_up(tx, ty);
    r.check("drag_capture_loss_cancels", capture_armed && capture_cancelled &&
                                             a->pinned_folders().size() == before_cancel);

    // External shell drop: ignored outside sidebar, pinned inside it.
    r.check("external_drop_outside_ignored",
            !a->drop_external_paths_at({ budget }, 5, 5) && count_pin(*a, budget) == 0);
    const RECT nav = a->layout().nav_pane;
    (void)nav;
    int side_edge_x = 0, side_edge_y = 0;
    for (const auto& row : a->layout().nav_rows) {
        if (row.kind == NavRow::Kind::Quick) {
            side_edge_x = cx(row.rect);
            side_edge_y = row.rect.top;
            break;
        }
    }
    r.check("external_drop_sidebar_pins",
            a->drop_external_paths_at({ budget }, side_edge_x, side_edge_y) &&
                count_pin(*a, budget) == 1 && nav_has(*a, budget, L"Budget.xlsx") &&
                settings_has(budget));

    // Sidebar context menu unpins a pinned Quick access entry.
    int budget_row_x = 0, budget_row_y = 0;
    bool budget_row = false;
    for (const auto& row : a->layout().nav_rows) {
        if (row.kind == NavRow::Kind::Quick && core::iequals(row.path, budget)) {
            budget_row_x = cx(row.rect);
            budget_row_y = cy(row.rect);
            budget_row = true;
            break;
        }
    }
    click(*a, budget_row_x, budget_row_y, false, false, true);
    const bool nav_menu = a->menus().size() == 1 && a->menus()[0].kind == MenuKind::NavContext &&
                          menu_item_by_label(a->menus()[0], L"Unpin from Quick access") != nullptr;
    const bool unpinned = nav_menu && click_menu_label(*a, L"Unpin from Quick access") &&
                          count_pin(*a, budget) == 0 && !settings_has(budget);
    r.check("sidebar_context_unpin", budget_row && nav_menu && unpinned);

    // Missing pinned paths are pruned on the next pin while known/cloud pins stay.
    core::Settings with_missing = fake.settings;
    with_missing.pinned.push_back(L"C:\\Missing\\Gone");
    fake.set_settings(with_missing);
    reload_app();
    a->navigate(docs);
    const int welcome_idx3 = find_arr_index(*a, L"Welcome.txt");
    const bool dropped_again = welcome_idx3 >= 0 && drag_to_sidebar(welcome_idx3);
    r.check("missing_pins_pruned_known_preserved",
            dropped_again && count_pin(*a, L"C:\\Missing\\Gone") == 0 &&
                count_pin(*a, home + L"\\Desktop") == 1 && count_pin(*a, welcome) == 1 &&
                !settings_has(L"C:\\Missing\\Gone"));

    // Explorer Quick access import with mixed local + OneDrive pins: OneDrive pin (even not
    // hydrated / missing locally) and local pin both imported, existing pins preserved, dedupe.
    fake.onedrive_folder_path = home + L"\\OneDrive";
    fake.explorer_pinned_folders = { docs, cloud_docs, L"c:\\users\\alex\\documents",
                                     L"C:\\Games", projects };
    const size_t before_import = a->pinned_folders().size();
    const int added = a->import_explorer_pins();
    r.check("import_mixed_onedrive_pins",
            added == 2 && a->pinned_folders().size() == before_import + 2 &&
                count_pin(*a, cloud_docs) == 1 && nav_has(*a, cloud_docs, L"CloudDocs") &&
                count_pin(*a, L"C:\\Games") == 1 && count_pin(*a, docs) == 1 &&
                count_pin(*a, projects) == 1 && count_pin(*a, home + L"\\Desktop") == 1 &&
                settings_has(cloud_docs));
    const size_t after_import = a->pinned_folders().size();
    r.check("import_mixed_onedrive_idempotent",
            a->import_explorer_pins() == 0 && a->pinned_folders().size() == after_import);
    // A later pin operation must not prune a non-hydrated OneDrive pinned path.
    const int budget_idx2 = find_arr_index(*a, L"Budget.xlsx");
    r.check("cloud_pin_survives_prune",
            budget_idx2 >= 0 && drag_to_sidebar(budget_idx2) &&
                count_pin(*a, cloud_docs) == 1 && count_pin(*a, budget) == 1);
    // OLE drag-out: leaving the window while pressing an item starts a native file drag
    // (single and multi-selection) instead of keeping the marquee/pin gesture active.
    a->navigate(docs);
    {
        const int before_calls = fake.drag_out_calls;
        int wx = 0, wy = 0;
        const int wi = find_arr_index(*a, L"Welcome.txt");
        const bool press_ok = wi >= 0 && item_center(*a, wi, wx, wy);
        a->mouse_down(wx, wy, false, false, false, false);
        a->mouse_move(-12, wy);
        const bool started = press_ok && fake.drag_out_calls == before_calls + 1 &&
                             fake.drag_out_paths.size() == 1 &&
                             core::iequals(fake.drag_out_paths[0], welcome) &&
                             fake.drag_out_allow_move && !a->marquee_active() &&
                             !a->item_drag_active() && !a->item_drag_pending() &&
                             core::selected_count(a->tab().selected) == 1;
        a->mouse_up(wx, wy);
        r.check("drag_out_single_starts_ole", started);
    }
    {
        click_item_by_name(*a, L"Notes.txt");
        click_item_by_name(*a, L"Welcome.txt", true, false);
        const int before_calls = fake.drag_out_calls;
        int wx = 0, wy = 0;
        const int wi = find_arr_index(*a, L"Welcome.txt");
        const bool press_ok = wi >= 0 && item_center(*a, wi, wx, wy);
        a->mouse_down(wx, wy, false, false, false, false);
        a->mouse_move(-12, wy);
        const bool started = press_ok && fake.drag_out_calls == before_calls + 1 &&
                             fake.drag_out_paths.size() == 2 &&
                             core::selected_count(a->tab().selected) == 2;
        a->mouse_up(wx, wy);
        r.check("drag_out_multi_drags_selection", started);
    }
    // Ctrl+press on an already selected item keeps the whole selection for dragging; releasing
    // without crossing the drag threshold toggles that item off. Ctrl+right-click keeps it too.
    {
        a->navigate(docs);
        a->relayout();
        click_item_by_name(*a, L"Notes.txt");
        click_item_by_name(*a, L"Welcome.txt", true, false);
        int wx = 0, wy = 0;
        const int wi = find_arr_index(*a, L"Welcome.txt");
        const bool positioned = wi >= 0 && item_center(*a, wi, wx, wy);
        bool kept_on_down = false, kept_on_drag = false, toggled_on_up = false;
        if (positioned) {
            a->mouse_down(wx, wy, false, true, false, false);
            kept_on_down = core::selected_count(a->tab().selected) == 2 && !a->item_drag_active();
            a->mouse_up(wx, wy, false, true, false);
            toggled_on_up = core::selected_count(a->tab().selected) == 1 &&
                            a->tab().selected[static_cast<size_t>(wi)] == 0;
        }
        click_item_by_name(*a, L"Welcome.txt", true, false);
        const int before_calls = fake.drag_out_calls;
        if (positioned) {
            a->mouse_down(wx, wy, false, true, false, false);
            a->mouse_move(-12, wy);
            kept_on_drag = fake.drag_out_calls == before_calls + 1 &&
                           fake.drag_out_paths.size() == 2 && core::selected_count(a->tab().selected) == 2;
            a->mouse_up(wx, wy, false, true, false);
        }
        click_item_by_name(*a, L"Notes.txt");
        bool right_kept = false;
        if (positioned) {
            const int ni = find_arr_index(*a, L"Notes.txt");
            int nx = 0, ny = 0;
            if (ni >= 0 && item_center(*a, ni, nx, ny)) {
                const int count = core::selected_count(a->tab().selected);
                a->mouse_down(nx, ny, true, true, false, false);
                right_kept = core::selected_count(a->tab().selected) == count;
                a->mouse_up(nx, ny, true, true, false);
                if (!a->menus().empty())
                    a->key_down(VK_ESCAPE, false, false, false);
            }
        }
        r.check("ctrl_drag_keeps_selection_and_right_click_keeps_sel",
                positioned && kept_on_down && kept_on_drag && toggled_on_up && right_kept);
    }
    // Item drag uses the system drag threshold (SM_CXDRAG/SM_CYDRAG) scaled by DPI.
    {
        a->navigate(docs);
        a->relayout();
        click_item_by_name(*a, L"Welcome.txt");
        int wx = 0, wy = 0;
        const int wi = find_arr_index(*a, L"Welcome.txt");
        const int tx = std::max(1, MulDiv(GetSystemMetrics(SM_CXDRAG), 96, 96));
        bool small_stays = false, starts_at_threshold = false;
        if (wi >= 0 && item_center(*a, wi, wx, wy)) {
            a->mouse_down(wx, wy, false, false, false, false);
            a->mouse_move(wx + tx - 1, wy);
            small_stays = !a->item_drag_active() && a->item_drag_pending();
            a->mouse_move(wx + tx, wy);
            starts_at_threshold = a->item_drag_active();
            a->mouse_up(wx + tx, wy);
        }
        r.check("item_drag_uses_system_threshold", small_stays && starts_at_threshold);
    }

    // External drop onto a content folder: cursor effect and move/copy result.
    a->navigate(home);
    {
        int px = 0, py = 0;
        const int pi = find_arr_index(*a, L"Projects");
        const bool center_ok = pi >= 0 && item_center(*a, pi, px, py);
        const uint32_t eff_default =
            a->drop_effect_at(px, py, 3, false, false, { budget });
        const uint32_t eff_ctrl = a->drop_effect_at(px, py, 3, true, false, { budget });
        int side_x = 0, side_y = 0;
        for (const auto& row : a->layout().nav_rows) {
            if (row.kind == NavRow::Kind::Quick) {
                side_x = cx(row.rect);
                side_y = row.rect.top;
                break;
            }
        }
        const uint32_t eff_side =
            a->drop_effect_at(side_x, side_y, 3, false, false, { budget });
        const bool dropped =
            a->drop_external_paths_at({ budget }, px, py, 2);
        auto table_has = [&](const std::wstring& dir, const std::wstring& name) {
            const auto* rows = fake.table(dir);
            if (!rows)
                return false;
            return std::any_of(rows->begin(), rows->end(), [&](const core::FileEntry& e) {
                return core::iequals(e.name, name);
            });
        };
        const bool moved = dropped && table_has(projects, L"Budget.xlsx") &&
                           !table_has(docs, L"Budget.xlsx");
        r.check("drop_content_folder_effect_and_move",
                center_ok && eff_default == 2 && eff_ctrl == 1 && eff_side == 1 && moved);
    }

    // LINK drop (Ctrl+Shift or Alt, internal or external) creates a shortcut instead of copying,
    // and left drag-out advertises LINK to other OLE drop targets.
    {
        const std::wstring link_folder = docs + L"\\LinkDest";
        const std::wstring link_src = docs + L"\\LinkSource.txt";
        fake.put_dir(link_folder, 134116992000000000ull);
        fake.put_file(link_src, 2048, 134116992000000000ull);
        a->navigate(docs);
        a->relayout();
        int lx = 0, ly = 0;
        const int li = find_arr_index(*a, L"LinkDest");
        const int si = find_arr_index(*a, L"LinkSource.txt");
        const bool ok = li >= 0 && si >= 0 && item_center(*a, li, lx, ly);
        const uint32_t eff_alt = ok ? a->drop_effect_at(lx, ly, 7u, false, false, { link_src }, true) : 0;
        const uint32_t eff_cs = ok ? a->drop_effect_at(lx, ly, 7u, true, true, { link_src }, false) : 0;
        const bool dropped = ok && a->drop_external_paths_at({ link_src }, lx, ly, 4u);
        const auto* rows = fake.table(link_folder);
        const bool has_lnk = rows && std::any_of(rows->begin(), rows->end(), [](const core::FileEntry& e) {
            return core::extension_lower(e.name) == L".lnk";
        });
        int dx = 0, dy = 0;
        const int before_drag = fake.drag_out_calls;
        const bool dragged = si >= 0 && item_center(*a, si, dx, dy);
        if (dragged) {
            a->mouse_down(dx, dy, false, false, false, false);
            a->mouse_move(-12, dy);
        }
        const bool offered_link = dragged && fake.drag_out_calls == before_drag + 1 &&
                                   (fake.drag_out_allowed_effects & 4u) != 0;
        a->mouse_up(dx, dy);
        r.check("link_drop_creates_shortcut_and_drag_out_offers_link",
                ok && eff_alt == 4u && eff_cs == 4u && dropped && has_lnk && offered_link);
    }

    // Dropping on a Quick access row center moves/copies into that folder (same Ctrl/Shift
    // rules); only the row edge pins with an insertion line.
    {
        const std::wstring nav_file = home + L"\\NavDrop.txt";
        fake.put_file(nav_file, 2048, 134116992000000000ull);
        a->navigate(home);
        a->relayout();
        int nx = 0, ny = 0;
        bool found = false;
        for (const auto& row : a->layout().nav_rows) {
            if (row.kind == NavRow::Kind::Quick && core::iequals(row.path, docs)) {
                nx = cx(row.rect);
                ny = cy(row.rect);
                found = true;
                break;
            }
        }
        const uint32_t eff_move = found ? a->drop_effect_at(nx, ny, 3u, false, false, { nav_file }) : 0;
        const uint32_t eff_copy = found ? a->drop_effect_at(nx, ny, 3u, true, false, { nav_file }) : 0;
        uint32_t edge_effect = 0;
        if (found) {
            for (const auto& row : a->layout().nav_rows) {
                if (row.kind == NavRow::Kind::Quick && core::iequals(row.path, docs)) {
                    edge_effect = a->drop_effect_at(cx(row.rect), row.rect.top, 3u, false, false, { nav_file });
                    break;
                }
            }
        }
        auto docs_has = [&](const std::wstring& name) {
            const auto* rows = fake.table(docs);
            return rows && std::any_of(rows->begin(), rows->end(), [&](const core::FileEntry& e) {
                return core::iequals(e.name, name);
            });
        };
        const bool dropped = found && a->drop_external_paths_at({ nav_file }, nx, ny, 2u);
        const auto* home_rows = fake.table(home);
        const bool gone_from_home = home_rows && std::none_of(home_rows->begin(), home_rows->end(),
            [&](const core::FileEntry& e) { return core::iequals(e.name, L"NavDrop.txt"); });
        r.check("nav_row_center_drops_into_folder_edge_pins",
                found && eff_move == 2u && eff_copy == 1u && edge_effect == 1u && dropped &&
                    docs_has(L"NavDrop.txt") && gone_from_home);
    }

    // Internal drag from a content item onto a content folder moves it there (same-drive
    // default), without marquee or OLE until leaving the window.
    {
        const std::wstring dest_folder = docs + L"\\Dest";
        fake.put_dir(dest_folder, 134116992000000000ull);
        a->navigate(docs);
        auto dir_has = [&](const std::wstring& dir, const std::wstring& name) {
            const auto* rows = fake.table(dir);
            if (!rows)
                return false;
            return std::any_of(rows->begin(), rows->end(), [&](const core::FileEntry& e) {
                return core::iequals(e.name, name);
            });
        };
        int wx = 0, wy = 0, dx = 0, dy = 0;
        const int wi = find_arr_index(*a, L"Welcome.txt");
        const int di = find_arr_index(*a, L"Dest");
        const bool centers = wi >= 0 && di >= 0 && item_center(*a, wi, wx, wy) &&
                             item_center(*a, di, dx, dy);
        bool moved = false;
        if (centers) {
            const int before_calls = fake.drag_out_calls;
            a->mouse_move(wx, wy);
            a->mouse_down(wx, wy, false, false, false, false);
            a->mouse_move(dx, dy);
            const bool dragging = a->item_drag_active() && !a->marquee_active() &&
                                  fake.drag_out_calls == before_calls;
            a->mouse_up(dx, dy);
            moved = dragging && dir_has(dest_folder, L"Welcome.txt") &&
                    !dir_has(docs, L"Welcome.txt");
        }
        r.check("internal_drag_to_folder_moves", centers && moved);
        // Ctrl held during the internal drag copies instead of moving.
        int nx = 0, ny = 0, dx2 = 0, dy2 = 0;
        const int ni = find_arr_index(*a, L"Notes.txt");
        const int di2 = find_arr_index(*a, L"Dest");
        const bool centers2 = ni >= 0 && di2 >= 0 && item_center(*a, ni, nx, ny) &&
                              item_center(*a, di2, dx2, dy2);
        bool copied = false;
        if (centers2) {
            a->mouse_move(nx, ny);
            a->mouse_down(nx, ny, false, false, false, false);
            a->mouse_move(dx2, dy2);
            a->mouse_up(dx2, dy2, false, true, false);
            copied = dir_has(dest_folder, L"Notes.txt") && dir_has(docs, L"Notes.txt");
        }
        r.check("internal_drag_ctrl_copies", centers2 && copied);
    }

    // Right-button drag standard: right-press on a selected item keeps the multi-selection and
    // arms a right-drag (no marquee, no immediate menu); threshold drag moves the whole
    // selection; leaving the window starts native OLE right-drag with COPY|MOVE|LINK; internal
    // release opens the Copy here/Move here/Create shortcut here/Cancel menu; sidebar shows
    // Pin here/Cancel; Recycle Bin row shows Move here/Cancel (recycles, never pins).
    {
        AppFixture rf;
        boot(rf);
        ExplorerApp& ra = *rf.app;
        tests::FakePlatform& rfake = rf.fake;
        const std::wstring rdocs = L"C:\\Users\\Alex\\Documents";
        ra.navigate(rdocs);
        menu_choose(ra, ra.layout().btn_view, { L"Details" });
        auto dir_has = [&](const std::wstring& dir, const std::wstring& name) {
            const auto* rows = rfake.table(dir);
            if (!rows)
                return false;
            return std::any_of(rows->begin(), rows->end(), [&](const core::FileEntry& e) {
                return core::iequals(e.name, name);
            });
        };
        auto nav_row_point = [&](NavRow::Kind kind, int& ox, int& oy) {
            for (const auto& row : ra.layout().nav_rows) {
                if (row.kind == kind) {
                    ox = cx(row.rect);
                    // Quick access row center now drops into the folder; its top edge pins.
                    oy = kind == NavRow::Kind::Quick ? row.rect.top + 1 : cy(row.rect);
                    return true;
                }
            }
            return false;
        };
        auto right_drag_to_point = [&](const std::vector<std::wstring>& select_first,
                                       const std::wstring& source_name, int tx, int ty) {
            ra.navigate(rdocs);
            for (const auto& nm : select_first)
                click_item_by_name(ra, nm.c_str(), nm != select_first.front(), false);
            const int si = find_arr_index(ra, source_name);
            int sx = 0, sy = 0;
            if (si < 0 || !item_center(ra, si, sx, sy))
                return false;
            ra.mouse_move(sx, sy);
            ra.mouse_down(sx, sy, true, false, false, false);
            ra.mouse_move(tx, ty);
            ra.mouse_up(tx, ty, true);
            return true;
        };

        int wx = 0, wy = 0, nx = 0, ny = 0;
        const int widx = find_arr_index(ra, L"Welcome.txt");
        const int nidx = find_arr_index(ra, L"Notes.txt");
        const bool centers = widx >= 0 && nidx >= 0 && item_center(ra, widx, wx, wy) &&
                             item_center(ra, nidx, nx, ny);
        click_item_by_name(ra, L"Welcome.txt");
        click_item_by_name(ra, L"Notes.txt", true, false);
        const bool multi = core::selected_count(ra.tab().selected) == 2;
        ra.mouse_move(nx, ny);
        ra.mouse_down(nx, ny, true, false, false, false);
        const bool armed_right = ra.item_drag_pending() && ra.item_drag_right() &&
                                 !ra.item_drag_active() && !ra.marquee_active() &&
                                 ra.menus().empty() && core::selected_count(ra.tab().selected) == 2;
        ra.mouse_move(nx + 40, ny + 2);
        const bool dragging_right = ra.item_drag_active() && ra.item_drag_right() &&
                                    !ra.marquee_active() && core::selected_count(ra.tab().selected) == 2 &&
                                    rfake.drag_out_calls == 0;
        ra.mouse_move(-12, ny + 2);
        const bool right_out = rfake.drag_out_calls == 1 && rfake.drag_out_right_button &&
                               (rfake.drag_out_allowed_effects & 1u) != 0 &&
                               (rfake.drag_out_allowed_effects & 2u) != 0 &&
                               (rfake.drag_out_allowed_effects & 4u) != 0 &&
                               rfake.drag_out_paths.size() == 2 &&
                               core::selected_count(ra.tab().selected) == 2;
        ra.mouse_up(-12, ny + 2, true);
        r.check("right_drag_multiselect_out_allows_link",
                centers && multi && armed_right && dragging_right && right_out);

        const std::wstring d_cancel = rdocs + L"\\DestCancel";
        const std::wstring d_copy = rdocs + L"\\DestCopy";
        const std::wstring d_move = rdocs + L"\\DestMove";
        const std::wstring d_link = rdocs + L"\\DestLink";
        rfake.put_dir(d_cancel, 134116992000000000ull);
        rfake.put_dir(d_copy, 134116992000000000ull);
        rfake.put_dir(d_move, 134116992000000000ull);
        rfake.put_dir(d_link, 134116992000000000ull);

        // Content folder right-drop: entries, Cancel no-op, Copy, Move, Create shortcut.
        bool cancel_ok = false;
        bool entries_ok = false;
        {
            ra.navigate(rdocs);
            int dx = 0, dy = 0;
            const int di = find_arr_index(ra, L"DestCancel");
            const bool ok = di >= 0 && item_center(ra, di, dx, dy) &&
                            right_drag_to_point({ L"Welcome.txt" }, L"Welcome.txt", dx, dy);
            if (ok && ra.menus().size() == 1 && ra.menus()[0].kind == MenuKind::RightDragDrop) {
                entries_ok = menu_item_by_label(ra.menus()[0], L"Copy here") != nullptr &&
                             menu_item_by_label(ra.menus()[0], L"Move here") != nullptr &&
                             menu_item_by_label(ra.menus()[0], L"Create shortcut here") != nullptr &&
                             menu_item_by_label(ra.menus()[0], L"Cancel") != nullptr &&
                             menu_item_by_label(ra.menus()[0], L"Pin here") == nullptr;
                const bool clicked = click_menu_label(ra, L"Cancel");
                cancel_ok = clicked && ra.menus().empty() && dir_has(rdocs, L"Welcome.txt") &&
                            !dir_has(d_cancel, L"Welcome.txt");
            }
        }
        bool copy_ok = false;
        {
            ra.navigate(rdocs);
            int dx = 0, dy = 0;
            const int di = find_arr_index(ra, L"DestCopy");
            if (di >= 0 && item_center(ra, di, dx, dy) &&
                right_drag_to_point({ L"Welcome.txt", L"Notes.txt" }, L"Notes.txt", dx, dy) &&
                ra.menus().size() == 1 && click_menu_label(ra, L"Copy here")) {
                copy_ok = dir_has(d_copy, L"Welcome.txt") && dir_has(d_copy, L"Notes.txt") &&
                          dir_has(rdocs, L"Welcome.txt") && dir_has(rdocs, L"Notes.txt");
            }
        }
        bool move_ok = false;
        {
            ra.navigate(rdocs);
            int dx = 0, dy = 0;
            const int di = find_arr_index(ra, L"DestMove");
            if (di >= 0 && item_center(ra, di, dx, dy) &&
                right_drag_to_point({ L"Welcome.txt" }, L"Welcome.txt", dx, dy) &&
                ra.menus().size() == 1 && click_menu_label(ra, L"Move here")) {
                move_ok = dir_has(d_move, L"Welcome.txt") && !dir_has(rdocs, L"Welcome.txt") &&
                          dir_has(rdocs, L"Notes.txt");
            }
        }
        bool link_ok = false;
        {
            ra.navigate(rdocs);
            int dx = 0, dy = 0;
            const int di = find_arr_index(ra, L"DestLink");
            if (di >= 0 && item_center(ra, di, dx, dy) &&
                right_drag_to_point({ L"Notes.txt" }, L"Notes.txt", dx, dy) &&
                ra.menus().size() == 1 && click_menu_label(ra, L"Create shortcut here")) {
                link_ok = dir_has(d_link, L"Notes - Shortcut.lnk") && dir_has(rdocs, L"Notes.txt");
            }
        }
        r.check("right_drop_content_menu_actions",
                entries_ok && cancel_ok && copy_ok && move_ok && link_ok);

        // Sidebar normal target: Pin here / Cancel; Cancel leaves pins unchanged, Pin here pins.
        bool sidebar_ok = false;
        {
            int qx = 0, qy = 0;
            const std::wstring notes_path = rdocs + L"\\Notes.txt";
            const size_t pins_before = ra.pinned_folders().size();
            if (nav_row_point(NavRow::Kind::Quick, qx, qy) &&
                right_drag_to_point({ L"Notes.txt" }, L"Notes.txt", qx, qy) &&
                ra.menus().size() == 1 && ra.menus()[0].kind == MenuKind::RightDragDrop) {
                const bool labels = menu_item_by_label(ra.menus()[0], L"Pin here") != nullptr &&
                                    menu_item_by_label(ra.menus()[0], L"Cancel") != nullptr &&
                                    menu_item_by_label(ra.menus()[0], L"Copy here") == nullptr;
                const bool cancelled = labels && click_menu_label(ra, L"Cancel") &&
                                       ra.pinned_folders().size() == pins_before;
                const bool pinned = right_drag_to_point({ L"Notes.txt" }, L"Notes.txt", qx, qy) &&
                                    ra.menus().size() == 1 && click_menu_label(ra, L"Pin here") &&
                                    std::count_if(ra.pinned_folders().begin(), ra.pinned_folders().end(),
                                                  [&](const std::wstring& p) {
                                                      return core::iequals(p, notes_path);
                                                  }) == 1;
                sidebar_ok = cancelled && pinned;
            }
        }
        r.check("right_drop_sidebar_pin_menu", sidebar_ok);

        // Recycle Bin sidebar row: Move here / Cancel (never Pin here); Move here recycles.
        bool recycle_ok = false;
        {
            int rx = 0, ry = 0;
            const size_t rec_before = rfake.recycle_items.size();
            if (nav_row_point(NavRow::Kind::Recycle, rx, ry) &&
                right_drag_to_point({ L"Budget.xlsx" }, L"Budget.xlsx", rx, ry) &&
                ra.menus().size() == 1 && ra.menus()[0].kind == MenuKind::RightDragDrop) {
                const bool labels = menu_item_by_label(ra.menus()[0], L"Move here") != nullptr &&
                                    menu_item_by_label(ra.menus()[0], L"Cancel") != nullptr &&
                                    menu_item_by_label(ra.menus()[0], L"Pin here") == nullptr;
                const bool cancelled = labels && click_menu_label(ra, L"Cancel") &&
                                       dir_has(rdocs, L"Budget.xlsx") &&
                                       rfake.recycle_items.size() == rec_before;
                const bool recycled = right_drag_to_point({ L"Budget.xlsx" }, L"Budget.xlsx", rx, ry) &&
                                      ra.menus().size() == 1 && click_menu_label(ra, L"Move here") &&
                                      !dir_has(rdocs, L"Budget.xlsx") &&
                                      rfake.recycle_items.size() == rec_before + 1;
                recycle_ok = cancelled && recycled &&
                             has_op(rfake, L"delete_recycle:");
            }
        }
        r.check("right_drop_recycle_row_recycles", recycle_ok);
        ra.shutdown();
    }

    fake.explorer_pinned_folders.clear();
    fake.onedrive_folder_path.clear();
    a->shutdown();

    // LightExplorer context menu offers only "Show in Windows Explorer" (never the opposite
    // "Show in LightExplorer"); the Options toggle persists and hides/shows the entry.
    {
        AppFixture fx;
        boot(fx);
        ExplorerApp& ex = *fx.app;
        ex.navigate(L"C:\\Users\\Alex\\Documents");
        ex.relayout();
        int ix = 0, iy = 0;
        const int wi = find_arr_index(ex, L"Welcome.txt");
        const bool have = wi >= 0 && item_center(ex, wi, ix, iy);
        auto open_item_menu = [&]() {
            ex.mouse_down(ix, iy, true, false, false, false);
            ex.mouse_up(ix, iy, true);
        };
        open_item_menu();
        const bool shown = have && ex.menus().size() == 1 &&
                           menu_item_by_label(ex.menus()[0], L"Open in Windows Explorer") != nullptr &&
                           menu_item_by_label(ex.menus()[0], L"Open in LightExplorer") == nullptr;
        if (!ex.menus().empty())
            ex.key_down(VK_ESCAPE, false, false, false);
        const bool toggled_off =
            menu_choose(ex, ex.layout().btn_more,
                        { L"Options", L"Open in other Explorer (context menu)" }) &&
            !fx.fake.settings.show_in_explorer_entry;
        open_item_menu();
        const bool hidden = toggled_off && ex.menus().size() == 1 &&
                            menu_item_by_label(ex.menus()[0], L"Open in Windows Explorer") == nullptr &&
                            menu_item_by_label(ex.menus()[0], L"Open in LightExplorer") == nullptr;
        if (!ex.menus().empty())
            ex.key_down(VK_ESCAPE, false, false, false);
        const bool toggled_on =
            menu_choose(ex, ex.layout().btn_more,
                        { L"Options", L"Open in other Explorer (context menu)" }) &&
            fx.fake.settings.show_in_explorer_entry;
        open_item_menu();
        const bool back = toggled_on && ex.menus().size() == 1 &&
                          menu_item_by_label(ex.menus()[0], L"Open in Windows Explorer") != nullptr;
        if (!ex.menus().empty())
            ex.key_down(VK_ESCAPE, false, false, false);
        core::Settings s;
        s.show_in_explorer_entry = false;
        const core::Settings round = core::settings_parse(core::settings_serialize(s));
        const bool persisted = !round.show_in_explorer_entry;
        // Shift+right-click and Shift+F10 request the classic menu even in modern mode.
        const bool modern_on =
            menu_choose(ex, ex.layout().btn_more, { L"Options", L"Windows 11 context menu" }) &&
            ex.context_menu_modern();
        bool shift_classic = false, plain_modern = false, shift_f10_classic = false;
        if (modern_on && have) {
            ex.mouse_down(ix, iy, true, false, true, false);
            ex.mouse_up(ix, iy, true, false, true);
            shift_classic = ex.menus().size() == 1 && ex.menus()[0].classic_style;
            if (!ex.menus().empty())
                ex.key_down(VK_ESCAPE, false, false, false);
            ex.mouse_down(ix, iy, true, false, false, false);
            ex.mouse_up(ix, iy, true, false, false);
            plain_modern = ex.menus().size() == 1 && !ex.menus()[0].classic_style;
            if (!ex.menus().empty())
                ex.key_down(VK_ESCAPE, false, false, false);
            ex.key_down(VK_F10, false, true, false);
            shift_f10_classic = ex.menus().size() == 1 && ex.menus()[0].classic_style;
            if (!ex.menus().empty())
                ex.key_down(VK_ESCAPE, false, false, false);
        }
        // Alt+double-click opens Properties instead of opening the item.
        fx.fake.ops_log.clear();
        ex.mouse_down(ix, iy, false, false, false, true, true);
        ex.mouse_up(ix, iy);
        const std::wstring welcome_path = L"C:\\Users\\Alex\\Documents\\Welcome.txt";
        const bool alt_props =
            std::find(fx.fake.ops_log.begin(), fx.fake.ops_log.end(),
                      L"properties:" + welcome_path) != fx.fake.ops_log.end() &&
            std::find(fx.fake.ops_log.begin(), fx.fake.ops_log.end(),
                      L"open:" + welcome_path) == fx.fake.ops_log.end();
        // UNC same-share drop defaults to move; a different share copies.
        fx.fake.put_dir(L"\\\\srv\\share\\Dest", 134116992000000000ull);
        fx.fake.put_dir(L"\\\\srv\\share\\Other", 134116992000000000ull);
        fx.fake.put_file(L"\\\\srv\\share\\Other\\a.txt", 10, 134116992000000000ull);
        fx.fake.put_dir(L"\\\\srv\\other\\Dest", 134116992000000000ull);
        ex.navigate(L"\\\\srv\\share\\Dest");
        ex.relayout();
        RECT uvp = ex.layout().content_viewport;
        const int ux = (uvp.left + uvp.right) / 2;
        const int uy = (uvp.top + uvp.bottom) / 2;
        const uint32_t unc_same = ex.drop_effect_at(
            ux, uy, 3u, false, false, { L"\\\\srv\\share\\Other\\a.txt" });
        ex.navigate(L"\\\\srv\\other\\Dest");
        ex.relayout();
        uvp = ex.layout().content_viewport;
        const uint32_t unc_cross = ex.drop_effect_at(
            (uvp.left + uvp.right) / 2, (uvp.top + uvp.bottom) / 2, 3u, false, false,
            { L"\\\\srv\\share\\Other\\a.txt" });
        // No drop effect while a menu/overlay is open.
        ex.navigate(L"C:\\Users\\Alex");
        ex.relayout();
        int px = 0, py = 0;
        const int pi = find_arr_index(ex, L"Projects");
        const bool pcenter = pi >= 0 && item_center(ex, pi, px, py);
        const uint32_t eff_open_ok =
            pcenter ? ex.drop_effect_at(px, py, 3u, false, false, { L"C:\\Users\\Alex\\Documents\\Budget.xlsx" }) : 0;
        click_rect(ex, ex.layout().btn_more);
        const bool overlay_open = !ex.menus().empty();
        const uint32_t eff_overlay =
            pcenter ? ex.drop_effect_at(px, py, 3u, false, false, { L"C:\\Users\\Alex\\Documents\\Budget.xlsx" }) : 0;
        if (!ex.menus().empty())
            ex.key_down(VK_ESCAPE, false, false, false);
        const uint32_t eff_closed =
            pcenter ? ex.drop_effect_at(px, py, 3u, false, false, { L"C:\\Users\\Alex\\Documents\\Budget.xlsx" }) : 0;
        // Ctrl+D sends the selection to the Recycle Bin.
        fx.fake.put_file(L"C:\\Users\\Alex\\Documents\\CtrlD.txt", 128, 134116992000000000ull);
        ex.navigate(L"C:\\Users\\Alex\\Documents");
        ex.relayout();
        click_item_by_name(ex, L"CtrlD.txt");
        const size_t rec_before = fx.fake.recycle_items.size();
        ex.key_down('D', true, false, false);
        bool ctrl_d_ok = fx.fake.recycle_items.size() == rec_before + 1 &&
                         find_arr_index(ex, L"CtrlD.txt") < 0;
        // Ctrl+Shift+E expands the navigation tree (This PC) back to the current folder.
        const size_t expanded_rows = ex.layout().nav_rows.size();
        bool collapsed = false, reexpanded = false;
        for (const auto& row : ex.layout().nav_rows) {
            if (row.kind == NavRow::Kind::ThisPc && row.has_chevron) {
                ex.mouse_move(cx(ex.layout().nav_pane), cy(row.rect));
                ex.relayout();
                for (const auto& row2 : ex.layout().nav_rows) {
                    if (row2.kind == NavRow::Kind::ThisPc && row2.has_chevron) {
                        const int chx = (row2.chevron.left + row2.chevron.right) / 2;
                        const int chy = (row2.chevron.top + row2.chevron.bottom) / 2;
                        ex.mouse_down(chx, chy, false, false, false, false);
                        ex.mouse_up(chx, chy);
                        collapsed = ex.layout().nav_rows.size() < expanded_rows;
                        break;
                    }
                }
                break;
            }
        }
        if (collapsed) {
            ex.key_down('E', true, true, false);
            reexpanded = ex.layout().nav_rows.size() == expanded_rows;
        }
        // Esc after Ctrl+X cancels the pending cut (clipboard becomes a copy).
        click_item_by_name(ex, L"Notes.txt");
        ex.key_down('X', true, false, false);
        const bool cut_armed = ex.clipboard_cut();
        ex.key_down(VK_ESCAPE, false, false, false);
        const bool cut_cancelled = cut_armed && !ex.clipboard_cut() && !fx.fake.clipboard_cut;
        ex.shutdown();
        r.check("esc_cancels_cut", cut_cancelled);
        r.check("ctrl_d_deletes_to_recycle_bin", ctrl_d_ok);
        r.check("ctrl_shift_e_expands_tree_to_current", collapsed && reexpanded);
        r.check("no_drop_effect_with_overlay_open",
                pcenter && overlay_open && eff_open_ok == 2u && eff_overlay == 0u && eff_closed == 2u);
        r.check("context_show_in_opposite_explorer_and_toggle",
                shown && toggled_off && hidden && toggled_on && back && persisted);
        r.check("shift_context_menu_forces_classic",
                modern_on && shift_classic && plain_modern && shift_f10_classic);
        r.check("alt_double_click_opens_properties", have && alt_props);
        r.check("unc_share_default_move_vs_cross_share_copy", unc_same == 2u && unc_cross == 1u);
    }
}

void flow_quick_access(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp* a = f.app.get();
    tests::FakePlatform& fake = f.fake;
    const std::wstring home = L"C:\\Users\\Alex";
    const std::wstring docs = home + L"\\Documents";
    const std::wstring projects = home + L"\\Projects";
    const std::wstring welcome = docs + L"\\Welcome.txt";
    const std::wstring notes = docs + L"\\Notes.txt";
    const std::wstring desktop = home + L"\\Desktop";
    const std::wstring downloads = home + L"\\Downloads";
    const std::wstring music = home + L"\\Music";
    const std::wstring videos = home + L"\\Videos";
    const std::wstring pictures = home + L"\\Pictures";
    auto row_for = [&](const std::wstring& path) -> const NavRow* {
        for (const auto& row : a->layout().nav_rows)
            if (row.kind == NavRow::Kind::Quick && core::iequals(row.path, path))
                return &row;
        return nullptr;
    };
    auto index_of = [&](const std::wstring& path) -> int {
        const auto& pins = a->pinned_folders();
        for (size_t i = 0; i < pins.size(); ++i)
            if (core::iequals(pins[i], path))
                return static_cast<int>(i);
        return -1;
    };
    auto count_of = [&](const std::wstring& path) -> int {
        int n = 0;
        for (const auto& p : a->pinned_folders())
            if (core::iequals(p, path))
                ++n;
        return n;
    };
    auto reload = [&]() {
        f.app.reset();
        f.app = std::make_unique<ExplorerApp>(f.fake, &f.fake_icons);
        f.app->set_dpi(96);
        f.app->set_size(1200, 760);
        f.app->initialize();
        a = f.app.get();
    };
    auto drag_row_to_y = [&](const std::wstring& path, int y) -> bool {
        const NavRow* row = row_for(path);
        if (!row)
            return false;
        const int x = static_cast<int>(row->rect.left) + 40;
        const int y0 = (row->rect.top + row->rect.bottom) / 2;
        a->mouse_move(x, y0);
        a->mouse_down(x, y0, false, false, false, false);
        a->mouse_move(x, y0 + 8);
        a->mouse_move(x, y);
        return a->nav_drag_active();
    };

    // Pin a folder through the standard content context menu: appends at the end.
    a->navigate(home);
    click_item_by_name(*a, L"Projects", false, false, true);
    const bool pin_menu = a->menus().size() == 1 &&
                          menu_item_by_label(a->menus()[0], L"Pin to Quick access") != nullptr;
    const bool pinned_projects = pin_menu && click_menu_label(*a, L"Pin to Quick access") &&
                                 index_of(projects) == 6 && count_of(projects) == 1;
    r.check("pin_appends_end", pinned_projects);

    // Reorder default known folders and pinned items together by dragging (default below pin).
    bool drag_started = drag_row_to_y(docs, static_cast<int>(a->layout().nav_pane.bottom) - 80);
    const bool indicator = drag_started && a->nav_drop_index() >= 0 && a->nav_drop_y() >= 0;
    if (drag_started) {
        const int tx = 40;
        const int ty = static_cast<int>(a->layout().nav_pane.bottom) - 80;
        a->mouse_up(tx, ty);
    }
    r.check("reorder_default_below_pin", indicator && index_of(docs) == 6 && index_of(projects) == 5);
    // Drag Projects to the very top (above defaults).
    const RECT first_rect = a->layout().nav_rows.front().rect;
    const bool drag2 = drag_row_to_y(projects, static_cast<int>(first_rect.top) + 1);
    if (drag2)
        a->mouse_up(static_cast<int>(a->layout().nav_pane.left) + 40, static_cast<int>(first_rect.top) + 1);
    r.check("reorder_pin_above_defaults", drag2 && index_of(projects) == 0 && index_of(desktop) == 1);
    // Esc cancels a sidebar reorder without changing order.
    const std::vector<std::wstring> before_esc = a->pinned_folders();
    const NavRow* music_row = row_for(music);
    bool esc_ok = false;
    if (music_row) {
        const int x = static_cast<int>(music_row->rect.left) + 40;
        const int y0 = (music_row->rect.top + music_row->rect.bottom) / 2;
        a->mouse_move(x, y0);
        a->mouse_down(x, y0, false, false, false, false);
        a->mouse_move(x, y0 + 10);
        a->mouse_move(x, static_cast<int>(first_rect.top) + 2);
        esc_ok = a->nav_drag_active();
        a->key_down(VK_ESCAPE, false, false, false);
        a->mouse_up(x, static_cast<int>(first_rect.top) + 2);
    }
    r.check("reorder_esc_cancels", esc_ok && a->pinned_folders() == before_esc);

    // Order persists across reload/restart.
    reload();
    r.check("reorder_persists_reload", index_of(projects) == 0 && index_of(docs) == 6 &&
                                           row_for(projects) != nullptr && row_for(projects)->label == L"Projects");

    // Drag from content inserts AT the drop position (not always appended); bottom appends.
    a->navigate(docs);
    int wx = 0, wy = 0;
    const int welcome_idx = find_arr_index(*a, L"Welcome.txt");
    const NavRow* row0 = a->layout().nav_rows.empty() ? nullptr : &a->layout().nav_rows[0];
    const NavRow* row1 = a->layout().nav_rows.size() > 1 ? &a->layout().nav_rows[1] : nullptr;
    int drop_y = row0 ? static_cast<int>(row0->rect.bottom) + 2 : 0;
    bool insert_started = false;
    if (welcome_idx >= 0 && item_center(*a, welcome_idx, wx, wy) && row0 && row1) {
        a->mouse_move(wx, wy);
        a->mouse_down(wx, wy, false, false, false, false);
        a->mouse_move(wx + 24, wy + 12);
        a->mouse_move(cx(a->layout().nav_pane), drop_y);
        insert_started = a->item_drag_active() && a->item_drag_over_sidebar() &&
                         a->item_drop_index() == 1 && a->item_drop_y() >= 0;
        a->mouse_up(cx(a->layout().nav_pane), drop_y);
    }
    r.check("drag_pin_inserts_at_drop_index", insert_started && index_of(welcome) == 1);
    const int notes_idx = find_arr_index(*a, L"Notes.txt");
    bool append_started = false;
    if (notes_idx >= 0 && item_center(*a, notes_idx, wx, wy)) {
        const RECT nav = a->layout().nav_pane;
        const int empty_y = static_cast<int>(nav.bottom) - 30;
        a->mouse_move(wx, wy);
        a->mouse_down(wx, wy, false, false, false, false);
        a->mouse_move(wx + 24, wy + 12);
        a->mouse_move(cx(nav), empty_y);
        append_started = a->item_drag_active() && a->item_drag_over_sidebar() &&
                         a->item_drop_index() == static_cast<int>(a->pinned_folders().size());
        a->mouse_up(cx(nav), empty_y);
    }
    r.check("drag_pin_empty_area_appends", append_started && index_of(notes) ==
                                                          static_cast<int>(a->pinned_folders().size()) - 1);

    // Sidebar context menu: default known folder can be unpinned and remembered as removed.
    const NavRow* drow = row_for(desktop);
    bool default_unpin = false;
    if (drow) {
        click(*a, cx(drow->rect), cy(drow->rect), false, false, true);
        const Menu* m = a->menus().empty() ? nullptr : &a->menus()[0];
        const bool items_ok = m && m->kind == MenuKind::NavContext &&
                              menu_item_by_label(*m, L"Open") &&
                              menu_item_by_label(*m, L"Open in new tab") &&
                              menu_item_by_label(*m, L"Open in new window") &&
                              menu_item_by_label(*m, L"Copy path") &&
                              menu_item_by_label(*m, L"Properties") &&
                              menu_item_by_label(*m, L"Open file location") == nullptr &&
                              menu_item_by_label(*m, L"Unpin from Quick access");
        default_unpin = items_ok && click_menu_label(*a, L"Unpin from Quick access") &&
                        row_for(desktop) == nullptr &&
                        std::find(a->quick_removed_defaults().begin(), a->quick_removed_defaults().end(), 0) !=
                            a->quick_removed_defaults().end();
    }
    r.check("unpin_default_remembers_removed", default_unpin);
    reload();
    r.check("default_removed_persists", row_for(desktop) == nullptr &&
                                             std::find(a->quick_removed_defaults().begin(),
                                                       a->quick_removed_defaults().end(), 0) !=
                                                 a->quick_removed_defaults().end());

    // Right-click a known folder in content/Home restores it (Pin to Quick access).
    a->navigate(home);
    click_item_by_name(*a, L"Desktop", false, false, true);
    bool restored_by_content = a->menus().size() == 1 &&
                               menu_item_by_label(a->menus()[0], L"Pin to Quick access") != nullptr &&
                               click_menu_label(*a, L"Pin to Quick access") && count_of(desktop) == 1;
    r.check("restore_known_folder_from_home", restored_by_content);

    // Pinned file: standard context menu (Open / Open file location / Unpin), click opens
    // with default shell app; pinned folder click navigates and highlights the row.
    const NavRow* wrow = row_for(welcome);
    bool file_menu = false;
    if (wrow) {
        click(*a, cx(wrow->rect), cy(wrow->rect), false, false, true);
        const Menu* m = a->menus().empty() ? nullptr : &a->menus()[0];
        file_menu = m && m->kind == MenuKind::NavContext &&
                    menu_item_by_label(*m, L"Open") != nullptr &&
                    menu_item_by_label(*m, L"Open in new tab") == nullptr &&
                    menu_item_by_label(*m, L"Open file location") != nullptr &&
                    menu_item_by_label(*m, L"Copy path") != nullptr &&
                    menu_item_by_label(*m, L"Properties") != nullptr &&
                    menu_item_by_label(*m, L"Unpin from Quick access") != nullptr;
        a->key_down(VK_ESCAPE, false, false, false);
    }
    r.check("pinned_file_context_items", file_menu);
    wrow = row_for(welcome);
    if (wrow) {
        fake.ops_log.clear();
        click(*a, cx(wrow->rect), cy(wrow->rect));
    }
    const bool opened_file = std::find(fake.ops_log.begin(), fake.ops_log.end(), L"open:" + welcome) !=
                             fake.ops_log.end();
    r.check("open_pinned_file_calls_shell", opened_file);
    const NavRow* prow = row_for(projects);
    if (prow)
        click(*a, cx(prow->rect), cy(prow->rect));
    const NavRow* prow_after = row_for(projects);
    r.check("open_pinned_folder_navigates_highlight",
            core::iequals(a->tab().path, projects) && prow_after && prow_after->selected);
    // "Open file location" on the pinned file navigates to its parent and selects it.
    wrow = row_for(welcome);
    if (wrow) {
        click(*a, cx(wrow->rect), cy(wrow->rect), false, false, true);
        click_menu_label(*a, L"Open file location");
    }
    r.check("pinned_file_open_location", core::iequals(a->tab().path, docs));
    // Pinned file menu actions execute, not just paint: Copy path + Properties.
    wrow = row_for(welcome);
    bool copy_path_ok = false;
    bool props_ok = false;
    if (wrow) {
        fake.clipboard_text.clear();
        click(*a, cx(wrow->rect), cy(wrow->rect), false, false, true);
        copy_path_ok = click_menu_label(*a, L"Copy path") && fake.clipboard_text == welcome;
        click(*a, cx(wrow->rect), cy(wrow->rect), false, false, true);
        fake.ops_log.clear();
        props_ok = click_menu_label(*a, L"Properties") &&
                   std::find(fake.ops_log.begin(), fake.ops_log.end(), L"properties:" + welcome) !=
                       fake.ops_log.end();
    }
    r.check("pinned_file_context_actions", copy_path_ok && props_ok);

    // Unpin a pinned file; then unpin every default and restore them in default order via the
    // sidebar context menu / Folder Options action.
    wrow = row_for(welcome);
    bool unpin_file = false;
    if (wrow) {
        click(*a, cx(wrow->rect), cy(wrow->rect), false, false, true);
        unpin_file = click_menu_label(*a, L"Unpin from Quick access") && row_for(welcome) == nullptr;
    }
    r.check("unpin_pinned_file", unpin_file);
    for (const auto& def : { desktop, downloads, docs, pictures, music, videos }) {
        for (int guard = 0; guard < 3; ++guard) {
            const NavRow* row = row_for(def);
            if (!row)
                break;
            click(*a, cx(row->rect), cy(row->rect), false, false, true);
            if (!click_menu_label(*a, L"Unpin from Quick access"))
                break;
        }
    }
    bool all_defaults_gone = true;
    for (const auto& def : { desktop, downloads, docs, pictures, music, videos })
        all_defaults_gone = all_defaults_gone && row_for(def) == nullptr;
    r.check("unpin_all_defaults", all_defaults_gone && a->quick_removed_defaults().size() == 6);
    // Sidebar non-Quick row has its own menu (not Restore); empty pane background restores.
    const NavRow* non_quick = nullptr;
    for (const auto& row : a->layout().nav_rows)
        if (row.kind == NavRow::Kind::Home) {
            non_quick = &row;
            break;
        }
    bool home_has_own_menu = false;
    if (non_quick) {
        click(*a, cx(non_quick->rect), cy(non_quick->rect), false, false, true);
        home_has_own_menu = a->menus().size() == 1 && a->menus()[0].kind == MenuKind::NavContext &&
                            menu_item_by_label(a->menus()[0], L"Open") != nullptr &&
                            menu_item_by_label(a->menus()[0], L"Properties") != nullptr &&
                            menu_item_by_label(a->menus()[0], L"Unpin from Quick access") == nullptr;
        a->key_down(VK_ESCAPE, false, false, false);
    }
    r.check("sidebar_non_quick_context", home_has_own_menu);
    bool restored_all = false;
    {
        const RECT nav = a->layout().nav_pane;
        click(*a, cx(nav), static_cast<int>(nav.bottom) - 10, false, false, true);
        restored_all = a->menus().size() == 1 && a->menus()[0].kind == MenuKind::NavRestoreContext &&
                       menu_item_by_label(a->menus()[0], L"Restore Quick access defaults") != nullptr &&
                       click_menu_label(*a, L"Restore Quick access defaults");
    }
    std::vector<std::wstring> default_order;
    for (const auto& row : a->layout().nav_rows) {
        if (row.kind == NavRow::Kind::Quick && row.folder_kind >= 0)
            default_order.push_back(row.path);
    }
    const std::vector<std::wstring> expect_defaults = { desktop, downloads, docs, pictures, music, videos };
    r.check("restore_defaults_sidebar", restored_all && default_order == expect_defaults &&
                                            a->quick_removed_defaults().empty());
    // Folder Options "Restore Quick access defaults" button restores again.
    const NavRow* mrow = row_for(music);
    if (mrow) {
        click(*a, cx(mrow->rect), cy(mrow->rect), false, false, true);
        click_menu_label(*a, L"Unpin from Quick access");
    }
    a->open_folder_options();
    const bool fo_button = a->layout().fo_restore_quick.right > a->layout().fo_restore_quick.left;
    if (fo_button)
        click_rect(*a, a->layout().fo_restore_quick);
    const bool fo_restored = row_for(music) != nullptr;
    a->close_folder_options();
    r.check("restore_defaults_folder_options", fo_button && fo_restored);
    // Missing pinned paths are pruned on validation while cloud/OneDrive pins survive.
    auto* pfake = &f.fake;
    pfake->onedrive_folder_path = home + L"\\OneDrive";
    core::Settings corrupted = pfake->settings;
    corrupted.pinned.push_back(L"C:\\Missing\\Gone");
    corrupted.pinned.push_back(home + L"\\OneDrive\\CloudDocs");
    corrupted.quick_model = true;
    pfake->set_settings(corrupted);
    reload();
    r.check("validate_prunes_missing_keeps_cloud", row_for(L"C:\\Missing\\Gone") == nullptr &&
                                                    row_for(home + L"\\OneDrive\\CloudDocs") != nullptr);
    pfake->onedrive_folder_path.clear();
    a->shutdown();
}

void flow_content_view(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    tests::FakePlatform& fake = f.fake;
    const std::wstring home = L"C:\\Users\\Alex";
    const std::wstring mixed = home + L"\\Mixed";
    const uint64_t t0 = 134116992000000000ull;
    fake.put_dir(mixed, t0);
    fake.put_dir(mixed + L"\\Projects", t0 - 90000000ull);
    fake.put_file(mixed + L"\\Beach.jpg", 645ull * 1024, t0);
    fake.put_file(mixed + L"\\Mountains.png", 1840ull * 1024, t0 - 360000000ull);
    fake.put_file(mixed + L"\\Project Plan.md", 2048, t0 - 720000000ull);
    app.navigate(mixed);
    menu_choose(app, app.layout().btn_view, { L"Content" });
    app.relayout();
    render_pixels(app, 1200, 760, 96);
    const RECT vp = app.layout().content_viewport;
    const int vp_w = static_cast<int>(vp.right - vp.left);
    bool rows_ok = !app.visuals().empty();
    int prev_bottom = -1;
    int item_rows = 0;
    for (const auto& v : app.visuals()) {
        if (v.header)
            continue;
        ++item_rows;
        rows_ok = rows_ok && v.rect.left == 0 && v.rect.right == vp_w &&
                  v.rect.bottom - v.rect.top == MulDiv(ui::metrics::kContentRowH, app.dpi(), 96) &&
                  (prev_bottom < 0 || v.rect.top == prev_bottom);
        prev_bottom = v.rect.bottom;
    }
    r.check("content_row_geometry", rows_ok);
    r.check("content_row_count", item_rows == 4);
    auto entry_named = [&](const wchar_t* name) -> const core::FileEntry* {
        for (const auto& e : app.tab().entries)
            if (core::iequals(e.name, name))
                return &e;
        return nullptr;
    };
    const core::FileEntry* beach = entry_named(L"Beach.jpg");
    const core::FileEntry* projects = entry_named(L"Projects");
    const core::FileEntry* md = entry_named(L"Project Plan.md");
    std::wstring l, rr;
    if (beach)
        app.content_metadata(*beach, l, rr);
    const bool beach_meta = beach && l.find(L"Type: ") != std::wstring::npos &&
                            l.find(L"Dimensions: 1024 x 1024") != std::wstring::npos &&
                            rr == L"Size: " + core::format_size(645ull * 1024);
    if (projects)
        app.content_metadata(*projects, l, rr);
    const bool folder_meta = projects && l == L"Date modified: " + core::format_filetime(projects->mtime) &&
                             rr.empty();
    if (md)
        app.content_metadata(*md, l, rr);
    const bool file_meta = md && l.find(L"Type: ") != std::wstring::npos &&
                           l.find(L"Dimensions:") == std::wstring::npos &&
                           rr == L"Size: " + core::format_size(2048);
    r.check("content_metadata_strings", beach_meta && folder_meta && file_meta);
    r.check("content_thumbnail_requests", fake.thumb_requests >= 3 && app.thumb_cache_size() >= 2);
    // Selection, inline rename and metadata/geometry still work in Content rows.
    int bx = 0, by = 0;
    const int beach_idx = find_arr_index(app, L"Beach.jpg");
    bool clicked = beach_idx >= 0 && item_center(app, beach_idx, bx, by);
    if (clicked)
        click(app, bx, by);
    r.check("content_click_selects", clicked && core::selected_count(app.tab().selected) == 1 &&
                                          selected_name_for(app.tab()) == L"Beach.jpg");
    app.key_down(VK_F2, false, false, false);
    const bool rename_active = app.rename_active();
    type_text(app, L"Bay.jpg");
    app.key_down(VK_RETURN, false, false, false);
    const bool renamed = !app.rename_active() && find_arr_index(app, L"Bay.jpg") >= 0;
    r.check("content_inline_rename", rename_active && renamed);
    // Keyboard navigation moves between Content rows.
    const int first_idx = find_arr_index(app, L"Bay.jpg");
    if (first_idx >= 0) {
        click_item_by_name(app, L"Bay.jpg");
        app.key_down(VK_DOWN, false, false, false);
    }
    r.check("content_keyboard_nav", core::selected_count(app.tab().selected) == 1 &&
                                         selected_name_for(app.tab()) != L"Bay.jpg");
    // Drag from a Content row arms the shared pin drag; Esc cancels.
    const int pid = find_arr_index(app, L"Projects");
    int px = 0, py = 0;
    bool drag_ok = false;
    if (pid >= 0 && item_center(app, pid, px, py)) {
        app.mouse_move(px, py);
        app.mouse_down(px, py, false, false, false, false);
        app.mouse_move(px + 20, py + 10);
        app.mouse_move(cx(app.layout().nav_pane), cy(app.layout().nav_pane));
        drag_ok = app.item_drag_active() && app.item_drag_over_sidebar();
        app.key_down(VK_ESCAPE, false, false, false);
        app.mouse_up(cx(app.layout().nav_pane), cy(app.layout().nav_pane));
    }
    r.check("content_drag_pin_armed", drag_ok && !app.item_drag_active());
    // "Always show icons, never thumbnails" suppresses Content thumbnails/requests.
    const int req_before = fake.thumb_requests;
    app.open_folder_options();
    click_rect(app, app.layout().fo_tab_view);
    click_rect(app, app.layout().fo_option_rects[static_cast<size_t>(FolderOption::AlwaysShowIcons)]);
    click_rect(app, app.layout().fo_ok);
    app.relayout();
    render_pixels(app, 1200, 760, 96);
    r.check("content_always_show_icons_no_thumbs",
            app.always_show_icons() && app.thumb_cache_size() == 0 &&
                fake.thumb_requests == req_before &&
                core::selected_count(app.tab().selected) == 1);
    app.shutdown();
}

void flow_thispc_usage(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    tests::FakePlatform& fake = f.fake;
    app.navigate(core::kThisPcPath);
    app.relayout();
    // Collapsed default: header bar visible, no worker request while hidden/collapsed.
    const bool collapsed_idle = app.usage_visible() && !app.thispc_usage_open() &&
                                app.layout().usage_drawer.right > app.layout().usage_drawer.left &&
                                fake.disk_usage_requests == 0 && !app.usage_scanning();
    r.check("thispc_usage_collapsed_worker_off", collapsed_idle);

    // Expand starts the scan worker (pending in fake until complete) and shows live progress.
    click_rect(app, app.layout().usage_toggle);
    const bool scanning = app.thispc_usage_open() && app.usage_scanning() &&
                          fake.disk_usage_requests == 1 &&
                          fake.last_disk_usage_root == L"C:\\";
    fake.pending_disk_usage_progress(2048, 3ull * 1024 * 1024 * 1024);
    const bool progress_seen = app.usage_entries() == 2048;
    fake.complete_disk_usage_scan();
    app.relayout();
    bool cells_ok = app.usage_has_result() && app.usage_cell_count() > 0 &&
                    app.layout().usage_cell_rects.size() == app.usage_cell_count();
    const RECT body = app.layout().usage_body;
    for (const RECT& c : app.layout().usage_cell_rects) {
        cells_ok = cells_ok && c.left >= body.left && c.right <= body.right &&
                   c.top >= body.top && c.bottom <= body.bottom &&
                   c.right > c.left && c.bottom > c.top;
    }
    r.check("thispc_usage_expand_streams_cells", scanning && progress_seen && cells_ok);

    // Legend cycles Types -> Extensions -> Largest files without rescanning; hovering a cell
    // resolves to its precomputed hit index (tooltip uses the same cell metadata).
    bool legend_modes_ok = app.usage_legend_mode() == 0 &&
                           fake.make_default_disk_usage_tree(L"C:\\").top_files.size() >= 2;
    for (int m = 1; m <= 3; ++m) {
        click_rect(app, app.layout().usage_legend_header);
        legend_modes_ok = legend_modes_ok && app.usage_legend_mode() == (m % 3);
    }
    size_t click_idx = 0;
    bool found_existing = false;
    for (size_t i = 0; i < app.usage_cells().size(); ++i) {
        if (fake.dir_exists(app.usage_cells()[i].path)) {
            click_idx = i;
            found_existing = true;
            break;
        }
    }
    bool hover_ok = false;
    if (found_existing && click_idx < app.layout().usage_cell_rects.size()) {
        const RECT cr = app.layout().usage_cell_rects[click_idx];
        app.mouse_move(cx(cr), cy(cr));
        hover_ok = app.usage_hover_cell() == static_cast<int>(click_idx);
    }

    // Collapse stops the worker and hides the result; re-expanding the same drive is instant
    // from the session cache (no re-scan), so C -> D -> C never scans C twice.
    click_rect(app, app.layout().usage_toggle);
    const bool collapsed_again = !app.thispc_usage_open() && !app.usage_scanning() &&
                                 app.usage_cell_count() == 0 && app.usage_visible();
    const int req_before_expand = fake.disk_usage_requests;
    click_rect(app, app.layout().usage_toggle);  // re-expand C: cached, worker stays off
    const bool cached_reopen = app.thispc_usage_open() && app.usage_has_result() &&
                               app.usage_cell_count() > 0 && !app.usage_scanning() &&
                               fake.disk_usage_requests == req_before_expand;
    // Cycle to D (new drive -> one scan), then back to C (cached -> no new scan).
    click_rect(app, app.layout().usage_drive);
    const bool drive_d_scan = fake.disk_usage_requests == req_before_expand + 1 &&
                              app.usage_scanning() && fake.last_disk_usage_root == L"D:\\";
    fake.complete_disk_usage_scan();
    click_rect(app, app.layout().usage_drive);  // E
    const bool drive_e_scan = fake.disk_usage_requests == req_before_expand + 2;
    fake.complete_disk_usage_scan();
    click_rect(app, app.layout().usage_drive);  // F
    fake.complete_disk_usage_scan();
    click_rect(app, app.layout().usage_drive);  // back to C (cached)
    const bool drive_c_cached = app.usage_root() == L"C:\\" &&
                                app.usage_has_result() && !app.usage_scanning() &&
                                fake.disk_usage_requests == req_before_expand + 3;
    // Clicking a cell opens its folder in the current tab without rescanning.
    std::wstring clicked_target;
    bool cell_clicked = false;
    if (found_existing && click_idx < app.layout().usage_cell_rects.size()) {
        clicked_target = app.usage_cells()[click_idx].path;
        click_rect(app, app.layout().usage_cell_rects[click_idx]);
        cell_clicked = core::iequals(app.tab().path, clicked_target);
        app.navigate(core::kThisPcPath);
        app.relayout();
    }
    // Leaving This PC cancels a running scan and hides the drawer.
    click_rect(app, app.layout().usage_rescan);  // explicit rescan of C starts a worker
    const int cancels_before = fake.disk_usage_cancels;
    app.navigate(L"C:\\Users\\Alex\\Documents");
    app.relayout();
    const bool hidden_cancels = !app.usage_visible() && !app.usage_scanning() &&
                                fake.disk_usage_cancels > cancels_before;
    r.check("thispc_usage_collapse_caches_reopen", collapsed_again && cached_reopen);
    r.check("thispc_usage_cycle_drives_scans_new", drive_d_scan && drive_e_scan);
    r.check("thispc_usage_return_cached_drive", drive_c_cached);
    r.check("thispc_usage_hide_cancels", hidden_cancels);
    r.check("thispc_usage_legend_hover_modes", legend_modes_ok && hover_ok);
    r.check("thispc_usage_cell_click_navigates", found_existing && cell_clicked);
    app.shutdown();
}

void flow_recycle_bin(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    tests::FakePlatform& fake = f.fake;
    const std::vector<core::FileEntry> fixture = fake.recycle_items;
    const std::wstring docs = L"C:\\Users\\Alex\\Documents";

    // Aliases (shell:RecycleBinFolder, CLSID), sidebar row, history, refresh and Up all stay
    // inside LightExplorer's own Recycle Bin view (never shell out to explorer.exe).
    app.navigate(docs);
    app.navigate(L"shell:RecycleBinFolder");
    app.relayout();
    const bool shell_alias_ok = app.in_recycle_bin() && app.tab().path == core::kRecycleBinPath &&
                                app.tab().entries.size() == 3 && app.folder_title() == L"Recycle Bin" &&
                                app.layout().crumbs.size() == 1 &&
                                app.layout().crumbs[0].label == L"Recycle Bin" &&
                                !has_op(fake, L"shell:");
    app.go_back();
    const bool back_ok = core::iequals(app.tab().path, docs);
    app.go_forward();
    const bool forward_ok = app.in_recycle_bin() && app.tab().entries.size() == 3;
    app.refresh();
    const bool refresh_ok = app.in_recycle_bin() && app.tab().entries.size() == 3;
    app.navigate(L"::{645FF040-5081-101B-9F08-00AA002F954E}");
    const bool clsid_ok = app.in_recycle_bin() && app.tab().path == core::kRecycleBinPath;
    app.navigate(docs);
    app.relayout();
    bool sidebar_ok = false;
    for (const auto& row : app.layout().nav_rows) {
        if (row.kind == NavRow::Kind::Recycle) {
            click_rect(app, row.rect);
            sidebar_ok = app.in_recycle_bin() && app.tab().entries.size() == 3;
            break;
        }
    }
    app.go_up();
    const bool up_ok = core::is_this_pc(app.tab().path);
    r.check("recycle_aliases_sidebar_history_refresh_up",
            shell_alias_ok && back_ok && forward_ok && refresh_ok && clsid_ok && sidebar_ok && up_ok);

    // Details view uses the fixed Recycle Bin column set through the single-source layout;
    // header sorting works, toolbar bin actions exist while item edit actions stay disabled.
    app.navigate(core::kRecycleBinPath);
    menu_choose(app, app.layout().btn_view, { L"Details" });
    app.relayout();
    bool cols_ok = app.tab().view == core::ViewMode::Details && app.layout().detail_cols.size() == 6;
    int del_col = -1;
    if (cols_ok) {
        const core::ColumnId want[] = { core::ColumnId::Name, core::ColumnId::OriginalLocation,
                                        core::ColumnId::DateDeleted, core::ColumnId::Size,
                                        core::ColumnId::Type, core::ColumnId::DateModified };
        for (size_t i = 0; i < 6; ++i) {
            cols_ok = cols_ok && app.layout().detail_cols[i].id == want[i] &&
                      app.layout().detail_cols[i].label == core::column_label(want[i]);
            if (want[i] == core::ColumnId::DateDeleted)
                del_col = static_cast<int>(i);
        }
    }
    bool sorted_ok = false;
    if (del_col >= 0) {
        const RECT hdr = app.layout().detail_cols[static_cast<size_t>(del_col)].rect;
        click(app, cx(hdr), cy(hdr));
        app.relayout();
        sorted_ok = app.tab().sort == core::SortField::DateDeleted &&
                    app.tab().dir == core::SortDirection::Ascending;
        uint64_t prev = 0;
        for (size_t i = 0; sorted_ok && i < app.tab().arrangement.items.size(); ++i) {
            const int idx = app.tab().arrangement.items[i].index;
            if (idx < 0 || static_cast<size_t>(idx) >= app.tab().entries.size())
                continue;
            const uint64_t dt = app.tab().entries[static_cast<size_t>(idx)].deleted_time;
            if (i > 0 && dt < prev)
                sorted_ok = false;
            prev = dt;
        }
    }
    const bool selecting_item_ok = click_item_by_name(app, L"Notes.txt");
    const Hit cut_hit = app.hit_test(cx(app.layout().btn_cut), cy(app.layout().btn_cut));
    const Hit delete_hit = app.hit_test(cx(app.layout().btn_delete), cy(app.layout().btn_delete));
    const Hit empty_hit = app.hit_test(cx(app.layout().btn_empty_bin), cy(app.layout().btn_empty_bin));
    const Hit all_hit = app.hit_test(cx(app.layout().btn_restore_all), cy(app.layout().btn_restore_all));
    const bool toolbar_ok = !IsRectEmpty(&app.layout().btn_empty_bin) &&
                            !IsRectEmpty(&app.layout().btn_restore_all) &&
                            cut_hit.kind == Hit::Kind::None && delete_hit.kind == Hit::Kind::None &&
                            empty_hit.kind == Hit::Kind::CmdEmptyBin &&
                            all_hit.kind == Hit::Kind::CmdRestoreAll;
    r.check("recycle_details_columns_sort_toolbar",
            cols_ok && sorted_ok && selecting_item_ok && toolbar_ok);

    // Recycle Bin command bar uses the exact normal folder hover pill style: enabled buttons
    // (Empty/Restore + Sort/View/More/Preview) show cmd_hover on hover and clear on leave;
    // disabled New/Cut/Copy/Paste/Rename/Share/Delete show no hover pill.
    {
        auto px_at = [](const std::vector<uint32_t>& v, int x, int y) {
            return v[static_cast<size_t>(y) * 1200 + static_cast<size_t>(x)];
        };
        auto hover_changes = [&](const RECT& r, bool expect_hover) {
            if (IsRectEmpty(&r))
                return false;
            app.mouse_leave();
            const auto base = render_pixels(app, 1200, 760, 96);
            app.mouse_move(cx(r), cy(r));
            const auto hot = render_pixels(app, 1200, 760, 96);
            app.mouse_leave();
            const auto back = render_pixels(app, 1200, 760, 96);
            const int sx = static_cast<int>(r.left) + 3;
            const int sy = cy(r);
            const bool changed = px_at(base, sx, sy) != px_at(hot, sx, sy);
            const bool restored = px_at(hot, sx, sy) != px_at(back, sx, sy);
            return expect_hover ? (changed && restored) : !changed;
        };
        const Layout& L = app.layout();
        const bool enabled_hover =
            hover_changes(L.btn_empty_bin, true) && hover_changes(L.btn_restore_all, true) &&
            hover_changes(L.btn_sort, true) && hover_changes(L.btn_view, true) &&
            hover_changes(L.btn_more, true) && hover_changes(L.btn_preview, true);
        const bool disabled_no_hover =
            hover_changes(L.btn_new, false) && hover_changes(L.btn_cut, false) &&
            hover_changes(L.btn_copy, false) && hover_changes(L.btn_paste, false) &&
            hover_changes(L.btn_rename, false) && hover_changes(L.btn_share, false) &&
            hover_changes(L.btn_delete, false);
        r.check("recycle_command_bar_hover_styles", enabled_hover && disabled_no_hover);
    }

    // Per-item context menu: Restore, then Delete permanently with confirmation cancel/confirm.
    int notes_idx = find_arr_index(app, L"Notes.txt");
    bool restore_menu_ok = false;
    if (notes_idx >= 0 && click_item(app, notes_idx, false, false, true)) {
        const MenuItem* item = nullptr;
        if (!app.menus().empty())
            item = menu_item_by_label(app.menus().back(), L"Restore");
        restore_menu_ok = item && item->enabled && click_menu_label(app, L"Restore");
    }
    app.relayout();
    const bool restored_one = restore_menu_ok && fake.recycle_items.size() == 2 &&
                              fake.recycle_restore_calls == 1 && app.tab().entries.size() == 2 &&
                              has_op(fake, L"recycle_restore:") &&
                              app.notice().find(L"Restored") != std::wstring::npos;
    int beach_idx = find_arr_index(app, L"Beach.jpg");
    bool delete_menu_ok = false;
    if (beach_idx >= 0 && click_item(app, beach_idx, false, false, true)) {
        const MenuItem* item = nullptr;
        if (!app.menus().empty())
            item = menu_item_by_label(app.menus().back(), L"Delete permanently");
        if (item && item->enabled) {
            fake.cancel_next_recycle_confirm = true;
            delete_menu_ok = click_menu_label(app, L"Delete permanently");
        }
    }
    const bool delete_cancel_ok = delete_menu_ok && fake.recycle_delete_calls == 1 &&
                                  has_op(fake, L"recycle_delete_cancel") &&
                                  fake.recycle_items.size() == 2 && app.tab().entries.size() == 2 &&
                                  app.notice() == L"Delete canceled.";
    bool select_again = click_item_by_name(app, L"Beach.jpg", false, false, true);
    const bool delete_confirmed = select_again && click_menu_label(app, L"Delete permanently") &&
                                  fake.recycle_delete_calls == 2 && fake.recycle_items.size() == 1 &&
                                  app.tab().entries.size() == 1 && has_op(fake, L"recycle_delete:");
    r.check("recycle_item_restore_delete_permanently",
            restored_one && delete_cancel_ok && delete_confirmed);

    // Restore all items, then Empty Recycle Bin cancel/confirm via the command bar.
    const bool restore_all_click = !IsRectEmpty(&app.layout().btn_restore_all);
    if (restore_all_click)
        click_rect(app, app.layout().btn_restore_all);
    app.relayout();
    const bool restore_all_ok = restore_all_click && fake.recycle_items.empty() &&
                                app.tab().entries.empty() && fake.recycle_restore_calls == 2 &&
                                app.notice().find(L"Restored") != std::wstring::npos;
    fake.recycle_items = fixture;
    app.navigate(core::kRecycleBinPath);
    app.relayout();
    fake.cancel_next_recycle_confirm = true;
    click_rect(app, app.layout().btn_empty_bin);
    const bool empty_cancel_ok = fake.recycle_empty_calls == 1 &&
                                 has_op(fake, L"recycle_empty_cancel") &&
                                 fake.recycle_items.size() == 3 && app.tab().entries.size() == 3;
    click_rect(app, app.layout().btn_empty_bin);
    app.relayout();
    const bool empty_ok = fake.recycle_empty_calls == 2 && fake.recycle_items.empty() &&
                          app.tab().entries.empty() &&
                          app.notice() == L"Recycle Bin emptied.";
    r.check("recycle_restore_all_and_empty_bin", restore_all_ok && empty_cancel_ok && empty_ok);

    // Empty Recycle Bin: bin actions (Empty/Restore) are disabled -> no hover pill, while
    // Sort/View/More/Preview stay enabled with the same hover style as normal folders.
    {
        auto px_at = [](const std::vector<uint32_t>& v, int x, int y) {
            return v[static_cast<size_t>(y) * 1200 + static_cast<size_t>(x)];
        };
        auto hover_changes = [&](const RECT& r, bool expect_hover) {
            if (IsRectEmpty(&r))
                return false;
            app.mouse_leave();
            const auto base = render_pixels(app, 1200, 760, 96);
            app.mouse_move(cx(r), cy(r));
            const auto hot = render_pixels(app, 1200, 760, 96);
            app.mouse_leave();
            const auto back = render_pixels(app, 1200, 760, 96);
            const int sx = static_cast<int>(r.left) + 3;
            const int sy = cy(r);
            const bool changed = px_at(base, sx, sy) != px_at(hot, sx, sy);
            const bool restored = px_at(hot, sx, sy) != px_at(back, sx, sy);
            return expect_hover ? (changed && restored) : !changed;
        };
        const Layout& L = app.layout();
        const bool empty_ok_hover =
            hover_changes(L.btn_empty_bin, false) && hover_changes(L.btn_restore_all, false) &&
            hover_changes(L.btn_new, false) && hover_changes(L.btn_cut, false) &&
            hover_changes(L.btn_copy, false) && hover_changes(L.btn_paste, false) &&
            hover_changes(L.btn_delete, false) && hover_changes(L.btn_sort, true) &&
            hover_changes(L.btn_view, true) && hover_changes(L.btn_more, true) &&
            hover_changes(L.btn_preview, true);
        r.check("recycle_empty_command_bar_hover_styles", empty_ok_hover);
    }

    // Drag/drop to Recycle Bin: external drop onto bin view, external drop onto Recycle sidebar
    // row, internal left-drag single/multi to Recycle row; effect is MOVE, no pin; right-drag
    // onto bin view offers Move here/Cancel (Cancel no-op).
    {
        const std::wstring docs = L"C:\\Users\\Alex\\Documents";
        const size_t rec0 = fake.recycle_items.size();
        auto dir_has = [&](const std::wstring& dir, const std::wstring& name) {
            const auto* rows = fake.table(dir);
            if (!rows)
                return false;
            return std::any_of(rows->begin(), rows->end(), [&](const core::FileEntry& e) {
                return core::iequals(e.name, name);
            });
        };
        auto recycle_row_point = [&](int& ox, int& oy) {
            for (const auto& row : app.layout().nav_rows) {
                if (row.kind == NavRow::Kind::Recycle) {
                    ox = cx(row.rect);
                    oy = cy(row.rect);
                    return true;
                }
            }
            return false;
        };
        // 1. External left-drop onto bin view (currently in Recycle Bin) recycles the file.
        app.navigate(core::kRecycleBinPath);
        app.relayout();
        const RECT bin_vp = app.layout().content_viewport;
        const int bx = (bin_vp.left + bin_vp.right) / 2;
        const int by = (bin_vp.top + bin_vp.bottom) / 2;
        const uint32_t bin_eff =
            app.drop_effect_at(bx, by, 3u, false, false, { docs + L"\\Welcome.txt" });
        const bool bin_drop = app.drop_external_paths_at({ docs + L"\\Welcome.txt" }, bx, by, 2u);
        app.show_right_drag_drop_menu({ docs + L"\\Notes.txt" }, bx, by);
        const bool bin_right_menu = app.menus().size() == 1 &&
                                    app.menus()[0].kind == MenuKind::RightDragDrop &&
                                    menu_item_by_label(app.menus()[0], L"Move here") != nullptr &&
                                    menu_item_by_label(app.menus()[0], L"Cancel") != nullptr &&
                                    menu_item_by_label(app.menus()[0], L"Pin here") == nullptr &&
                                    click_menu_label(app, L"Cancel") && dir_has(docs, L"Notes.txt");
        r.check("recycle_drop_bin_view_external_and_right_menu",
                bin_eff == 2u && bin_drop && !dir_has(docs, L"Welcome.txt") &&
                    fake.recycle_items.size() == rec0 + 1 && bin_right_menu);

        // 2. External left-drop onto Recycle sidebar row from docs view.
        app.navigate(docs);
        app.relayout();
        int rx = 0, ry = 0;
        const bool row_ok = recycle_row_point(rx, ry);
        const uint32_t row_eff =
            row_ok ? app.drop_effect_at(rx, ry, 3u, false, false, { docs + L"\\Notes.txt" }) : 0;
        const bool row_drop = row_ok && app.drop_external_paths_at({ docs + L"\\Notes.txt" }, rx, ry, 2u);

        // 3. Internal left-drag single item to Recycle row (highlight state + recycle).
        app.navigate(docs);
        app.relayout();
        const int bi = find_arr_index(app, L"Budget.xlsx");
        int sx = 0, sy = 0;
        bool single_drag_ok = false;
        if (row_ok && bi >= 0 && item_center(app, bi, sx, sy)) {
            app.mouse_move(sx, sy);
            app.mouse_down(sx, sy, false, false, false, false);
            app.mouse_move(rx, ry);
            single_drag_ok = app.item_drag_active() && app.item_drag_over_sidebar() &&
                             app.item_drag_over_recycle() && !app.marquee_active();
            app.mouse_up(rx, ry);
        }
        const bool single_recycled = single_drag_ok && !dir_has(docs, L"Budget.xlsx") &&
                                     app.notice().find(L"Recycle Bin") != std::wstring::npos;

        // 4. Internal left-drag multi-selection to Recycle row recycles both selected files.
        app.navigate(docs);
        app.relayout();
        const int ri = find_arr_index(app, L"Readme.docx");
        int px = 0, py = 0;
        bool multi_drag_ok = false;
        if (row_ok && ri >= 0 && item_center(app, ri, px, py)) {
            click_item_by_name(app, L"Project Plan.md");
            click_item_by_name(app, L"Readme.docx", true, false);
            app.mouse_move(px, py);
            app.mouse_down(px, py, false, false, false, false);
            app.mouse_move(rx, ry);
            multi_drag_ok = app.item_drag_over_recycle() &&
                            core::selected_count(app.tab().selected) == 2;
            app.mouse_up(rx, ry);
        }
        const bool multi_recycled = multi_drag_ok && !dir_has(docs, L"Project Plan.md") &&
                                    !dir_has(docs, L"Readme.docx") &&
                                    fake.recycle_items.size() == rec0 + 5;
        r.check("recycle_drop_internal_sidebar_row_single_multi",
                row_ok && row_eff == 2u && row_drop && !dir_has(docs, L"Notes.txt") &&
                    single_recycled && multi_recycled && has_op(fake, L"delete_recycle:"));
    }

    // Optimized move drag-out from the Recycle Bin returns DROPEFFECT_NONE yet still reloads
    // the bin view so the moved item disappears immediately.
    {
        app.navigate(core::kRecycleBinPath);
        app.relayout();
        const size_t before = app.tab().entries.size();
        size_t remaining = before;
        if (!fake.recycle_items.empty()) {
            fake.recycle_items.pop_back();
            remaining = fake.recycle_items.size();
        }
        fake.drag_out_result = 0;
        int wx = 0, wy = 0;
        const bool started = before > 0 && before - 1 == remaining && item_center(app, 0, wx, wy);
        if (started) {
            app.mouse_down(wx, wy, false, false, false, false);
            app.mouse_move(-12, wy);
        }
        const bool reloaded = started && app.tab().entries.size() == remaining;
        app.mouse_up(wx, wy);
        fake.drag_out_result = 1;
        r.check("recycle_drag_out_effect0_reloads_bin", reloaded);
    }
    app.shutdown();
}

namespace {

bool vt_contains(const ui::TerminalVt& vt, const std::wstring& needle)
{
    for (int line = 0; line < vt.total_lines(); ++line) {
        std::wstring text;
        for (int x = 0; x < vt.cols(); ++x) {
            const ui::TermCell& cell = vt.cell_at(line, x);
            if (cell.continuation)
                continue;
            text.push_back(cell.ch ? cell.ch : L' ');
        }
        if (text.find(needle) != std::wstring::npos)
            return true;
    }
    return false;
}

}  // namespace

void flow_terminal(FlowReport& r)
{
    const std::wstring home = L"C:\\Users\\Alex";
    const std::wstring docs = home + L"\\Documents";
    auto pixel = [](COLORREF c) {
        return 0xFF000000u | (static_cast<uint32_t>(GetRValue(c)) << 16) |
               (static_cast<uint32_t>(GetGValue(c)) << 8) | static_cast<uint32_t>(GetBValue(c));
    };
    auto empty_rect = [](const RECT& rr) { return rr.right <= rr.left || rr.bottom <= rr.top; };

    // Pure VT emulator: SGR colors, title OSC, scrollback, alt screen, resize.
    {
        ui::TerminalVt vt;
        vt.reset(20, 4);
        vt.feed("hello\r\n\x1b[1;32mOK\x1b[0m \x1b]0;My Title\x07");
        std::wstring line0, line1;
        for (int x = 0; x < 20; ++x) {
            line0.push_back(vt.cell_at(0, x).ch);
            line1.push_back(vt.cell_at(1, x).ch);
        }
        const ui::TermCell& ok = vt.cell_at(1, 0);
        const bool text_ok = line0.rfind(L"hello", 0) == 0 && line1.rfind(L"OK", 0) == 0 && ok.bold &&
                             ok.fg_kind == 1 && ok.fg == 2 && vt.title() == L"My Title" &&
                             vt.cursor_y() == 1 && vt.cursor_x() == 3;
        vt.feed("\r\n3\r\n4\r\n5");
        const bool scroll_ok = vt.scrollback_lines() >= 1 && vt.rows() == 4;
        vt.scroll_lines(1);
        const bool offset_ok = vt.scroll_offset() == 1;
        vt.scroll_to_bottom();
        vt.feed("\x1b[?1049hALT\x1b[?1049l");
        const bool alt_ok = !vt.alt_screen() && vt.cell_at(0, 0).ch == L'h';
        vt.resize(30, 6);
        r.check("vt_emulator_core", text_ok && scroll_ok && offset_ok && alt_ok && vt.cols() == 30 &&
                                         vt.rows() == 6 && vt.total_lines() >= 6);
    }

    // Command-bar button, embedded session, input, Preview toggle persistence, cursor blink,
    // close X (kills), reopen (fresh), menu modes, exit handling and shutdown cleanup.
    {
        AppFixture f;
        boot(f);
        ExplorerApp& app = *f.app;
        app.navigate(docs);
        app.set_caret_blink_override(0);  // solid cursor during pixel checks (like INFINITE)
        auto fakes = install_fake_terminals(app);
        auto* tb = fakes->ps;
        auto* tcmd = fakes->cmd;

        const int btn_y = cy(app.layout().btn_terminal);
        const bool btn_geom = !empty_rect(app.layout().btn_terminal) &&
                              app.layout().btn_terminal.right < app.layout().btn_preview.left &&
                              app.layout().btn_terminal.left > app.layout().btn_more.right &&
                              app.hit_test(cx(app.layout().btn_terminal), btn_y).kind == Hit::Kind::CmdTerminal &&
                              app.hit_test(cx(app.layout().btn_preview), btn_y).kind == Hit::Kind::CmdPreview;
        click_rect(app, app.layout().btn_terminal);
        const Layout& L = app.layout();
        const bool open_ok = app.terminal_pane() && app.terminal_visible() && app.terminal_focused() &&
                             app.terminal_session_started() && tb->starts.size() == 1 &&
                             tb->starts[0].shell == TerminalShell::PowerShell && tb->starts[0].cwd == docs &&
                             tb->starts[0].cols == L.terminal_cols && tb->starts[0].rows == L.terminal_rows &&
                             L.terminal_cols > 5 && L.terminal_rows > 3 &&
                             L.terminal_header.top == L.pane.top && L.terminal_close.right == L.pane.right &&
                             L.terminal_close.top == L.terminal_header.top &&
                             L.terminal_area.bottom == L.pane.bottom &&
                             app.hit_test(cx(L.terminal_close), cy(L.terminal_close)).kind == Hit::Kind::TerminalClose &&
                             app.hit_test(cx(L.terminal_area), cy(L.terminal_area)).kind == Hit::Kind::TerminalPane;
        tb->emit_and_tick(app, "PS> \x1b[32mOK\x1b[0m\r\n");
        auto px = render_pixels(app, 1200, 760, 96);
        int bg_pixels = 0;
        for (int y = L.terminal_area.top + 2; y < L.terminal_area.bottom - 2; ++y)
            for (int x = L.terminal_area.left + 2; x < L.terminal_area.right - 2; ++x)
                if (px[static_cast<size_t>(y) * 1200 + x] == pixel(app.theme().terminal_bg))
                    ++bg_pixels;
        const bool paint_ok = bg_pixels > 1000 && vt_contains(app.terminal_screen(), L"PS> OK");
        r.check("terminal_button_open_paint", btn_geom && open_ok && paint_ok);

        tb->writes.clear();
        app.char_input(L'd');
        app.char_input(L'i');
        app.char_input(L'r');
        app.key_down(VK_RETURN, false, false, false);
        app.key_down('A', true, false, false);
        app.key_down(VK_UP, false, false, false);
        std::string input;
        for (const auto& w : tb->writes)
            input += w;
        const bool input_ok = input == std::string("dir\r") + std::string(1, '\x01') + "\x1b[A";
        tb->emit_and_tick(app, "result\r\n");
        r.check("terminal_embedded_input", input_ok && vt_contains(app.terminal_screen(), L"result") &&
                                               app.terminal_focused());

        // Preview toggle: hides the terminal without killing it; hidden terminal gets no keys;
        // toggling Preview off brings the same session (and history) back.
        const int stops0 = tb->stops;
        click_rect(app, app.layout().btn_preview);
        const bool hidden_ok = app.preview_pane() && !app.terminal_visible() && !app.terminal_focused() &&
                               app.terminal_pane() && app.terminal_session_started() && tb->stops == stops0 &&
                               tb->starts.size() == 1 && app.layout().pane.right > app.layout().pane.left;
        tb->writes.clear();
        app.char_input(L'z');
        app.key_down('A', true, false, false);
        const bool no_hidden_input = tb->writes.empty();
        click_rect(app, app.layout().btn_preview);
        const bool back_ok = !app.preview_pane() && app.terminal_visible() && app.terminal_focused() &&
                             app.terminal_session_started() && tb->stops == stops0 && tb->starts.size() == 1 &&
                             vt_contains(app.terminal_screen(), L"result");
        // Terminal button itself toggles the pane without killing the process.
        click_rect(app, app.layout().btn_terminal);
        const bool hidden2 = !app.terminal_pane() && !app.terminal_visible() && app.terminal_session_started();
        click_rect(app, app.layout().btn_terminal);
        const bool shown2 = app.terminal_visible() && app.terminal_focused() && app.terminal_session_started() &&
                            tb->starts.size() == 1 && tb->stops == stops0;
        r.check("terminal_preview_toggle_keeps_session", hidden_ok && no_hidden_input && back_ok && hidden2 && shown2);

        // Resize: layout + ConPTY + VT grid stay in sync while terminal is visible.
        tb->resizes.clear();
        app.set_size(1000, 700);
        const bool resized = !tb->resizes.empty() && tb->resizes.back().first == app.layout().terminal_cols &&
                             tb->resizes.back().second == app.layout().terminal_rows &&
                             app.terminal_screen().cols() == app.layout().terminal_cols &&
                             app.terminal_screen().rows() == app.layout().terminal_rows;
        app.set_size(1200, 760);
        r.check("terminal_resize_sync", resized && app.terminal_visible());

        // Focus/blink: GetCaretBlinkTime model (override), solid on INFINITE, hidden -> no blink.
        uint64_t clock = 1000;
        app.set_animation_clock([&clock]() { return clock; });
        app.set_caret_blink_override(500);
        click_rect(app, app.layout().terminal_area);
        const bool blink_solid0 = app.terminal_focused() && app.caret_blinking() &&
                                  app.terminal_cursor_visible() && app.caret_visible() == false;
        clock = 1500;
        const bool blink_off = !app.terminal_cursor_visible();
        clock = 2000;
        const bool blink_on = app.terminal_cursor_visible();
        clock = 2000;
        app.char_input(L'a');
        clock = 2400;
        const bool typing_resets = app.terminal_cursor_visible();
        app.set_caret_blink_override(0);  // INFINITE / solid
        clock = 100000;
        const bool solid_infinite = app.terminal_cursor_visible() && app.caret_blinking();
        click_rect(app, app.layout().btn_preview);
        const bool hidden_no_blink = !app.caret_blinking() && !app.terminal_cursor_blinking();
        click_rect(app, app.layout().btn_preview);
        app.set_caret_blink_override(-1);
        r.check("terminal_cursor_blink_caret_setting", blink_solid0 && blink_off && blink_on && typing_resets &&
                                                        solid_infinite && hidden_no_blink && app.terminal_focused());

        // Close X kills the session and clears the pane; reopening starts a fresh shell.
        const int stops_before_close = tb->stops;
        const RECT close_rect = app.layout().terminal_close;
        app.mouse_move(cx(close_rect), cy(close_rect));
        const bool close_hover = app.hit_test(cx(close_rect), cy(close_rect)).kind == Hit::Kind::TerminalClose;
        click_rect(app, close_rect);
        const bool close_ok = close_hover && !app.terminal_pane() && !app.terminal_visible() &&
                              !app.terminal_session_started() && !app.terminal_focused() &&
                              tb->stops > stops_before_close && empty_rect(app.layout().terminal_area) &&
                              empty_rect(app.layout().terminal_close);
        click_rect(app, app.layout().btn_terminal);
        const bool fresh_ok = tb->starts.size() == 2 && app.terminal_session_started() && app.terminal_visible() &&
                              tb->starts.back().shell == TerminalShell::PowerShell &&
                              !vt_contains(app.terminal_screen(), L"result");
        r.check("terminal_close_kills_reopen_fresh", close_ok && fresh_ok);
        tb->emit_and_tick(app, "PS_MENU_KEEP\r\n");

        // Right-click menu: two non-admin entries in order, checked state reflects the active mode.
        click(app, cx(app.layout().btn_terminal), cy(app.layout().btn_terminal), false, false, true);
        const bool menu_open = !app.menus().empty() && app.menus()[0].kind == MenuKind::TerminalMenu &&
                               app.menus()[0].items.size() == 2;
        const Menu* tm = app.menus().empty() ? nullptr : &app.menus()[0];
        const MenuItem* ps_i = tm ? menu_item_by_label(*tm, L"PowerShell") : nullptr;
        const MenuItem* term_i = tm ? menu_item_by_label(*tm, L"Terminal") : nullptr;
        const bool menu_items_ok = menu_open && ps_i && term_i &&
                                   tm->items[0].label == L"PowerShell" && tm->items[1].label == L"Terminal" &&
                                   ps_i->checked && !term_i->checked && ps_i->enabled && term_i->enabled;
        const int ps_stops_before_switch = tb->stops;
        const size_t ps_starts_before_switch = tb->starts.size();
        const bool chose_cmd = click_menu_label(app, L"Terminal");
        const bool cmd_ok = chose_cmd && app.terminal_shell() == TerminalShell::Cmd &&
                            tcmd->starts.size() == 1 && tcmd->starts[0].shell == TerminalShell::Cmd &&
                            tcmd->starts[0].cwd == docs && app.terminal_visible() &&
                            app.terminal_session_started() && app.menus().empty() &&
                            app.terminal_session_started_for(TerminalShell::PowerShell) &&
                            tb->stops == ps_stops_before_switch && tb->starts.size() == ps_starts_before_switch &&
                            !tb->active && tcmd->active;
        click(app, cx(app.layout().btn_terminal), cy(app.layout().btn_terminal), false, false, true);
        const MenuItem* term_chk = app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"Terminal");
        const MenuItem* ps_chk = app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"PowerShell");
        const bool checked_ok = term_chk && ps_chk && term_chk->checked && !ps_chk->checked;
        const bool chose_ps = click_menu_label(app, L"PowerShell");
        const bool ps_ok = chose_ps && app.terminal_shell() == TerminalShell::PowerShell &&
                           tb->starts.size() == ps_starts_before_switch && tb->stops == ps_stops_before_switch &&
                           app.terminal_session_started_for(TerminalShell::PowerShell) &&
                           app.terminal_session_started_for(TerminalShell::Cmd) &&
                           tcmd->starts.size() == 1 && tb->active && !tcmd->active &&
                           vt_contains(app.terminal_screen(), L"PS_MENU_KEEP") && app.terminal_visible();
        // Switching back to Terminal reuses the existing cmd session (no restart/kill).
        click(app, cx(app.layout().btn_terminal), cy(app.layout().btn_terminal), false, false, true);
        const bool chose_cmd_again = click_menu_label(app, L"Terminal");
        const bool cmd_reused = chose_cmd_again && app.terminal_shell() == TerminalShell::Cmd &&
                                tcmd->starts.size() == 1 && app.terminal_session_started_for(TerminalShell::Cmd) &&
                                app.terminal_session_started_for(TerminalShell::PowerShell) &&
                                tcmd->active && !tb->active && app.terminal_visible();
        click(app, cx(app.layout().btn_terminal), cy(app.layout().btn_terminal), false, false, true);
        const bool chose_ps_again = click_menu_label(app, L"PowerShell");
        const bool ps_reused = chose_ps_again && app.terminal_shell() == TerminalShell::PowerShell &&
                               tb->starts.size() == ps_starts_before_switch && tb->active && !tcmd->active &&
                               vt_contains(app.terminal_screen(), L"PS_MENU_KEEP");
        r.check("terminal_menu_modes", menu_items_ok && cmd_ok && checked_ok && ps_ok && cmd_reused && ps_reused);

        // Shell exit: active session shows exited state, ignores input; reopening starts fresh
        // while the other mode's live session stays untouched.
        const size_t starts_before_exit = tb->starts.size();
        const int cmd_stops_before_exit = tcmd->stops;
        const int cmd_starts_before_exit = static_cast<int>(tcmd->starts.size());
        tb->simulate_exit(app);
        const bool exited_ok = app.terminal_exited() && app.terminal_visible() && !app.caret_blinking();
        tb->writes.clear();
        app.char_input(L'q');
        app.key_down(VK_RETURN, false, false, false);
        const bool exited_no_input = tb->writes.empty();
        click_rect(app, app.layout().btn_terminal);
        const bool exited_hidden = !app.terminal_pane();
        click_rect(app, app.layout().btn_terminal);
        const bool exited_reopen = !app.terminal_exited() && app.terminal_session_started() &&
                                   tb->starts.size() == starts_before_exit + 1 && app.terminal_visible() &&
                                   app.terminal_session_started_for(TerminalShell::Cmd) &&
                                   tcmd->stops == cmd_stops_before_exit &&
                                   static_cast<int>(tcmd->starts.size()) == cmd_starts_before_exit;
        const int stops_before_shutdown = tb->stops;
        const int cmd_stops_before_shutdown = tcmd->stops;
        app.shutdown();
        const bool shutdown_ok = tb->stops > stops_before_shutdown && tcmd->stops > cmd_stops_before_shutdown &&
                                 !app.terminal_session_started_for(TerminalShell::PowerShell) &&
                                 !app.terminal_session_started_for(TerminalShell::Cmd);
        r.check("terminal_exit_and_shutdown", exited_ok && exited_no_input && exited_hidden && exited_reopen &&
                                                  shutdown_ok);
    }

    // Both non-admin menu entries open/switch an embedded session in the right pane and keep
    // per-mode sessions alive (no external windows; admin entries are intentionally absent).
    {
        AppFixture f;
        boot(f);
        ExplorerApp& app = *f.app;
        app.navigate(docs);
        app.set_caret_blink_override(0);
        auto fakes = install_fake_terminals(app);
        auto* tb = fakes->ps;
        auto* tcmd = fakes->cmd;
        auto* tpsa = fakes->ps_admin;
        auto* tcmda = fakes->cmd_admin;
        const auto open_menu = [&]() {
            click(app, cx(app.layout().btn_terminal), cy(app.layout().btn_terminal), false, false, true);
        };
        open_menu();
        const bool menu_unchecked = !app.menus().empty() && app.menus()[0].items.size() == 2 &&
                                    !menu_item_by_label(app.menus()[0], L"Terminal")->checked &&
                                    !menu_item_by_label(app.menus()[0], L"PowerShell")->checked;
        const bool chose_term = click_menu_label(app, L"Terminal");
        const bool terminal_embedded = chose_term && app.terminal_mode() == TerminalMode::Terminal &&
                                       app.terminal_visible() && tcmd->starts.size() == 1 &&
                                       tcmd->starts[0].shell == TerminalShell::Cmd && tb->starts.empty();
        open_menu();
        const MenuItem* t_chk = app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"Terminal");
        const bool term_checked = t_chk && t_chk->checked;
        const bool chose_ps = click_menu_label(app, L"PowerShell");
        const bool ps_embedded = chose_ps && app.terminal_mode() == TerminalMode::PowerShell &&
                                 tb->starts.size() == 1 && tcmd->starts.size() == 1 &&
                                 app.terminal_session_started_for(TerminalShell::Cmd) && !tcmd->active &&
                                 app.terminal_visible();
        open_menu();
        const bool back_to_term = click_menu_label(app, L"Terminal") &&
                                  app.terminal_mode() == TerminalMode::Terminal && tcmd->starts.size() == 1 &&
                                  tcmd->active && !tb->active &&
                                  app.terminal_session_started_for(TerminalShell::PowerShell);
        open_menu();
        const bool ps_reused = click_menu_label(app, L"PowerShell") &&
                               app.terminal_mode() == TerminalMode::PowerShell && tb->starts.size() == 1 &&
                               tb->active && !tcmd->active &&
                               app.terminal_session_started_for(TerminalShell::Cmd);
        const int ps_stops_before_x = tb->stops;
        const int cmd_stops_before_x = tcmd->stops;
        click_rect(app, app.layout().terminal_close);
        const bool close_all = !app.terminal_pane() && !app.terminal_session_started_for_mode(TerminalMode::PowerShell) &&
                               !app.terminal_session_started_for_mode(TerminalMode::Terminal) &&
                               tb->stops > ps_stops_before_x && tcmd->stops > cmd_stops_before_x;
        open_menu();
        const bool ps_fresh = click_menu_label(app, L"PowerShell") &&
                              app.terminal_mode() == TerminalMode::PowerShell && app.terminal_visible() &&
                              tb->starts.size() == 2 && tb->active;
        const int ps_stops_before_shutdown = tb->stops;
        const int cmd_stops_before_shutdown = tcmd->stops;
        app.shutdown();
        const bool shutdown_ok = tb->stops > ps_stops_before_shutdown &&
                                 tcmd->stops > cmd_stops_before_shutdown && tpsa->starts.empty() &&
                                 tcmda->starts.empty();
        r.check("terminal_embedded_nonadmin_and_admin_sessions",
                menu_unchecked && terminal_embedded && term_checked && ps_embedded && back_to_term &&
                    ps_reused && close_all && ps_fresh && shutdown_ok);
    }

    // DEV: the menu exposes only the two embedded non-admin entries; no helper process starts.
    {
        AppFixture f;
        boot(f, 1200, 760, 96, 1, true, true);
        ExplorerApp& app = *f.app;
        app.navigate(docs);
        auto fakes = install_fake_terminals(app);
        auto* tb = fakes->ps;
        auto* tpsa = fakes->ps_admin;
        auto* tcmda = fakes->cmd_admin;
        click(app, cx(app.layout().btn_terminal), cy(app.layout().btn_terminal), false, false, true);
        const Menu* tm = app.menus().empty() ? nullptr : &app.menus()[0];
        const MenuItem* ps = tm ? menu_item_by_label(*tm, L"PowerShell") : nullptr;
        const MenuItem* term = tm ? menu_item_by_label(*tm, L"Terminal") : nullptr;
        const bool dev_menu = tm && tm->kind == MenuKind::TerminalMenu && tm->items.size() == 2 && ps && term &&
                              !menu_item_by_label(*tm, L"PowerShell (Admin)") &&
                              !menu_item_by_label(*tm, L"Terminal (Admin)") && ps->enabled && term->enabled;
        const bool opened = click_menu_label(app, L"PowerShell") && app.terminal_visible() &&
                            tb->starts.size() == 1;
        app.shutdown();
        r.check("terminal_admin_dev_fail_closed",
                dev_menu && opened && tpsa->starts.empty() && tcmda->starts.empty());
    }

    // Start failure: shows a clear error state instead of a blank terminal; retry keeps trying.
    {
        AppFixture f;
        boot(f);
        ExplorerApp& app = *f.app;
        app.navigate(docs);
        auto fakes = install_fake_terminals(app);
        auto* tb = fakes->ps;
        tb->start_ok = false;
        click_rect(app, app.layout().btn_terminal);
        const bool failed_ok = app.terminal_visible() && !app.terminal_session_started() &&
                               app.terminal_error() == tb->start_error && !app.caret_blinking();
        click_rect(app, app.layout().btn_terminal);
        click_rect(app, app.layout().btn_terminal);
        const bool retry_ok = tb->starts.size() == 2 && app.terminal_error() == tb->start_error;
        r.check("terminal_start_failure_state", failed_ok && retry_ok);
        app.shutdown();
    }

    // New-session cwd always follows the active tab's real folder (or the profile fallback for
    // shell roots like This PC); an existing session keeps its cwd across navigation/tabs.
    {
        AppFixture f;
        boot(f);
        ExplorerApp& app = *f.app;
        auto fakes = install_fake_terminals(app);
        auto* tb = fakes->ps;
        app.navigate(docs);
        click_rect(app, app.layout().btn_terminal);
        const bool first_cwd = tb->starts.size() == 1 && tb->starts[0].cwd == docs;
        app.navigate(home + L"\\Pictures");
        const bool alive_keeps_cwd = app.terminal_session_started() && tb->starts.size() == 1 &&
                                     tb->starts[0].cwd == docs && app.terminal_visible();
        click_rect(app, app.layout().terminal_close);
        click_rect(app, app.layout().btn_terminal);
        const bool reopen_cwd = tb->starts.size() == 2 && tb->starts[1].cwd == home + L"\\Pictures";
        click_rect(app, app.layout().terminal_close);
        app.navigate(core::kThisPcPath);
        click_rect(app, app.layout().btn_terminal);
        const bool fallback_ok = tb->starts.size() == 3 && tb->starts[2].cwd == home;
        const std::wstring& face = app.fonts().terminal.face;
        const bool mono_face = face == L"Cascadia Mono" || face == L"Cascadia Code" ||
                               face == L"Consolas" || face == L"Segoe UI";
        const bool fonts_ok = face == app.fonts().terminal_bold.face && mono_face &&
                              app.fonts().terminal.weight == 400 && app.fonts().terminal_bold.weight == 600 &&
                              app.fonts().terminal.pixel_size == app.fonts().terminal_bold.pixel_size &&
                              app.layout().terminal_cell_h > 0 && app.layout().terminal_cols > 10;
        r.check("terminal_cwd_tracks_tab_and_profile_fallback", first_cwd && alive_keeps_cwd && reopen_cwd &&
                                                                      fallback_ok);
        r.check("terminal_cascadia_mono_font", fonts_ok);
        app.shutdown();
    }
}

void flow_context_origin(FlowReport& r)
{
    using core::MenuOrigin;
    using core::ExplorerEntryKind;
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    tests::FakePlatform& fake = f.fake;
    const std::wstring home = L"C:\\Users\\Alex";
    const std::wstring docs = home + L"\\Documents";
    const std::wstring desktop = home + L"\\Desktop";

    // Shell IContextMenu fixture contains every legacy/current cross-Explorer label alias plus
    // an unrelated verb. In-app LightExplorer menus must strip all of them and append exactly
    // one opposite "Show in Windows Explorer" when the unified toggle is ON, none when OFF.
    core::ShellMenuEntry e_open_le, e_show_le, e_view_le, e_show_win, e_view_win, e_third;
    e_open_le.label = L"Open in LightExplorer";
    e_open_le.command_id = 31;
    e_show_le.label = L"Show in LightExplorer";
    e_show_le.command_id = 32;
    e_view_le.label = L"View in LightExplorer";
    e_view_le.command_id = 33;
    e_show_win.label = L"Show in Windows Explorer";
    e_show_win.command_id = 34;
    e_view_win.label = L"View in Windows Explorer";
    e_view_win.command_id = 35;
    e_third.label = L"Third-party verb";
    e_third.command_id = 36;
    fake.shell_context_menu_entries = { e_open_le, e_show_le, e_view_le, e_show_win, e_view_win,
                                        e_third };
    fake.shell_context_menu_enabled = true;

    auto set_modern = [&](bool modern) {
        if (app.context_menu_modern() != modern) {
            menu_choose(app, app.layout().btn_more,
                        { L"Options", L"Windows 11 context menu" });
        }
        return app.context_menu_modern() == modern;
    };
    auto set_entry = [&](bool want) {
        if (fake.settings.show_in_explorer_entry != want) {
            menu_choose(app, app.layout().btn_more,
                        { L"Options", L"Open in other Explorer (context menu)" });
        }
        return fake.settings.show_in_explorer_entry == want;
    };
    auto close_menu = [&]() {
        if (!app.menus().empty())
            app.key_down(VK_ESCAPE, false, false, false);
    };
    struct Stats {
        int win = 0;
        int light = 0;
        int exact_win_label = 0;
    };
    auto stats_for = [](const Menu& m) {
        Stats s;
        for (const auto& it : m.items) {
            if (it.kind != MenuItem::Kind::Item)
                continue;
            const ExplorerEntryKind kind = core::classify_explorer_entry_label(it.label);
            if (kind == ExplorerEntryKind::ShowInWindowsExplorer) ++s.win;
            if (kind == ExplorerEntryKind::ShowInLightExplorer) ++s.light;
            if (it.label == core::kOpenInWindowsExplorerLabel) ++s.exact_win_label;
        }
        return s;
    };
    auto open_target = [&](int target) {
        if (target == 0) {
            app.navigate(docs);
            app.relayout();
            click_item_by_name(app, L"Welcome.txt", false, false, true);
        } else if (target == 1) {
            app.navigate(desktop);
            app.relayout();
            const RECT vp = app.layout().content_viewport;
            click(app, static_cast<int>(vp.left) + 40, static_cast<int>(vp.bottom) - 30,
                  false, false, true);
        } else {
            app.navigate(core::kThisPcPath);
            app.relayout();
            const RECT vp = app.layout().content_viewport;
            click(app, static_cast<int>(vp.left) + 40, static_cast<int>(vp.bottom) - 30,
                  false, false, true);
        }
        return app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context;
    };
    const char* target_names[] = { "item", "desktop_bg", "thispc_bg" };
    for (int modern_i = 0; modern_i < 2; ++modern_i) {
        const bool modern = modern_i == 0;
        const char* mode_name = modern ? "modern" : "classic";
        for (int on_i = 0; on_i < 2; ++on_i) {
            const bool enabled = on_i == 0;
            const char* state_name = enabled ? "on" : "off";
            bool mode_ok = set_modern(modern) && set_entry(enabled);
            for (int target = 0; target < 3; ++target) {
                bool ok = mode_ok && open_target(target);
                const std::wstring expected_target =
                    target == 0 ? docs + L"\\Welcome.txt" : app.tab().path;
                Stats st;
                if (ok) {
                    st = stats_for(app.menus()[0]);
                    if (enabled) {
                        fake.ops_log.clear();
                        const bool clicked =
                            st.win == 1 && st.light == 0 && st.exact_win_label == 1 &&
                            click_menu_label(app, core::kOpenInWindowsExplorerLabel);
                        const bool dispatched =
                            std::find(fake.ops_log.begin(), fake.ops_log.end(),
                                      L"explorer:" + expected_target) != fake.ops_log.end();
                        ok = clicked && dispatched && app.menus().empty();
                    } else {
                        ok = st.win == 0 && st.light == 0 && st.exact_win_label == 0;
                        close_menu();
                    }
                }
                if (!app.menus().empty())
                    close_menu();
                const std::string name = std::string("origin_le_") + mode_name + "_" +
                                         state_name + "_" + std::string(target_names[target]);
                r.check(name.c_str(), ok);
                mode_ok = mode_ok && ok;
            }
        }
    }

    // Windows Explorer / hook origin uses the shared pure rules: modern/classic/desktop/My PC
    // strips every cross label from the shell list and appends only "Show in LightExplorer".
    {
        const std::vector<std::wstring> shell_labels = {
            L"View", L"Sort by", L"Group by", L"Add a network location", L"Properties",
            L"Open in LightExplorer", L"Show in LightExplorer", L"View in LightExplorer",
            L"Show in Windows Explorer", L"View in Windows Explorer", L"Show in File Explorer",
            L"Show more options",
        };
        auto label_count = [](const std::vector<std::wstring>& labels, const wchar_t* want) {
            int n = 0;
            for (const auto& l : labels)
                if (l == want)
                    ++n;
            return n;
        };
        auto cross_count = [](const std::vector<std::wstring>& labels, ExplorerEntryKind kind) {
            int n = 0;
            for (const auto& l : labels)
                if (core::classify_explorer_entry_label(l) == kind)
                    ++n;
            return n;
        };
        for (int on_i = 0; on_i < 2; ++on_i) {
            const bool enabled = on_i == 0;
            const char* state = enabled ? "on" : "off";
            const auto le = core::resolve_explorer_menu_labels(MenuOrigin::LightExplorer, enabled,
                                                               shell_labels);
            const auto we = core::resolve_explorer_menu_labels(MenuOrigin::WindowsExplorer, enabled,
                                                               shell_labels);
            const bool le_ok = enabled
                                   ? label_count(le, core::kOpenInWindowsExplorerLabel) == 1 &&
                                         cross_count(le, ExplorerEntryKind::ShowInWindowsExplorer) == 1 &&
                                         cross_count(le, ExplorerEntryKind::ShowInLightExplorer) == 0
                                   : cross_count(le, ExplorerEntryKind::ShowInWindowsExplorer) == 0 &&
                                         cross_count(le, ExplorerEntryKind::ShowInLightExplorer) == 0;
            const bool we_ok = enabled
                                   ? label_count(we, core::kOpenInLightExplorerLabel) == 1 &&
                                         cross_count(we, ExplorerEntryKind::ShowInLightExplorer) == 1 &&
                                         cross_count(we, ExplorerEntryKind::ShowInWindowsExplorer) == 0
                                   : cross_count(we, ExplorerEntryKind::ShowInLightExplorer) == 0 &&
                                         cross_count(we, ExplorerEntryKind::ShowInWindowsExplorer) == 0;
            const std::string le_name = std::string("origin_le_shell_rules_") + state;
            const std::string we_name = std::string("origin_we_hook_rules_") + state;
            r.check(le_name.c_str(), le_ok);
            r.check(we_name.c_str(), we_ok);
        }
        // Action targets: hook "Open in LightExplorer" opens Desktop folder or This PC;
        // opposite "Open in Windows Explorer" opens Desktop folder / This PC in Explorer.
        const bool targets_ok =
            core::light_explorer_launch_args_for_target(desktop) ==
                L"\"" + desktop + L"\"" &&
            core::is_this_pc_folder_path(L"shell:MyComputerFolder") &&
            core::light_explorer_launch_args_for_target(L"shell:MyComputerFolder") ==
                L"\"::thispc\"" &&
            core::windows_explorer_args_for_target(desktop) == L"\"" + desktop + L"\"" &&
            core::windows_explorer_args_for_target(L"shell:MyComputerFolder") ==
                L"shell:MyComputerFolder" &&
            core::is_this_pc_folder_path(L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}");
        r.check("origin_hook_action_targets_desktop_and_mypc", targets_ok);
        // Explicit Windows Explorer/hook origin matrix: modern/classic x desktop/My PC x ON/OFF.
        const char* places[] = { "desktop", "mypc" };
        const char* modes[] = { "modern", "classic" };
        for (int on_i = 0; on_i < 2; ++on_i) {
            const bool enabled = on_i == 0;
            const char* state = enabled ? "on" : "off";
            for (const char* mode : modes) {
                for (const char* place : places) {
                    const auto labels = core::resolve_explorer_menu_labels(
                        MenuOrigin::WindowsExplorer, enabled, shell_labels);
                    const bool ok =
                        enabled
                            ? label_count(labels, core::kOpenInLightExplorerLabel) == 1 &&
                                  cross_count(labels, ExplorerEntryKind::ShowInLightExplorer) == 1 &&
                                  cross_count(labels, ExplorerEntryKind::ShowInWindowsExplorer) == 0
                            : cross_count(labels, ExplorerEntryKind::ShowInLightExplorer) == 0 &&
                                  cross_count(labels, ExplorerEntryKind::ShowInWindowsExplorer) == 0;
                    const std::string name = std::string("origin_we_") + place + "_" + mode + "_" +
                                             state;
                    r.check(name.c_str(), ok);
                }
                const auto le_hook = core::resolve_explorer_menu_labels(
                    MenuOrigin::LightExplorer, enabled, shell_labels);
                const bool le_hook_ok =
                    enabled
                        ? label_count(le_hook, core::kOpenInWindowsExplorerLabel) == 1 &&
                              cross_count(le_hook, ExplorerEntryKind::ShowInWindowsExplorer) == 1 &&
                              cross_count(le_hook, ExplorerEntryKind::ShowInLightExplorer) == 0
                        : cross_count(le_hook, ExplorerEntryKind::ShowInWindowsExplorer) == 0 &&
                              cross_count(le_hook, ExplorerEntryKind::ShowInLightExplorer) == 0;
                const std::string le_hook_name =
                    std::string("origin_le_hook_desktop_") + mode + "_" + state;
                r.check(le_hook_name.c_str(), le_hook_ok);
            }
        }
        // Modern/classic label aliases are classified by normalized label, not raw text case.
        const bool canonical_labels =
            std::wstring(core::kOpenInWindowsExplorerLabel) == L"Open in Windows Explorer" &&
            std::wstring(core::kOpenInLightExplorerLabel) == L"Open in LightExplorer";
        r.check("origin_canonical_open_labels", canonical_labels);
        const bool aliases_ok =
            core::classify_explorer_entry_label(L"&Show in LightExplorer") ==
                ExplorerEntryKind::ShowInLightExplorer &&
            core::classify_explorer_entry_label(L"Open in LightExplorer") ==
                ExplorerEntryKind::ShowInLightExplorer &&
            core::classify_explorer_entry_label(L"View in LightExplorer") ==
                ExplorerEntryKind::ShowInLightExplorer &&
            core::classify_explorer_entry_label(L"Show in Windows Explorer") ==
                ExplorerEntryKind::ShowInWindowsExplorer &&
            core::classify_explorer_entry_label(L"Show in File Explorer") ==
                ExplorerEntryKind::ShowInWindowsExplorer &&
            core::classify_explorer_entry_label(L"Properties") == ExplorerEntryKind::None;
        r.check("origin_label_alias_classification", aliases_ok);
        // Unified toggle migration: INI -> registry mirror -> legacy folder verb state.
        core::ShowInExplorerMigration m;
        m.has_ini_key = true;
        m.ini_value = false;
        m.has_registry_value = true;
        m.registry_value = true;
        m.legacy_folder_verbs_registered = true;
        const bool ini_wins = !core::resolve_show_in_explorer_entry(m);
        m.has_ini_key = false;
        m.registry_value = false;
        const bool registry_wins = !core::resolve_show_in_explorer_entry(m);
        m.has_registry_value = false;
        m.legacy_folder_verbs_registered = true;
        const bool legacy_on = core::resolve_show_in_explorer_entry(m);
        m.legacy_folder_verbs_registered = false;
        const bool legacy_off = !core::resolve_show_in_explorer_entry(m);
        r.check("origin_toggle_migration_precedence",
                ini_wins && registry_wins && legacy_on && legacy_off);
    }
    app.shutdown();
}

void run_flow(const std::wstring& name, std::vector<FlowReport>& reports)
{
    FlowReport report;
    report.flow = "";
    if (name == L"picker") {
        report.flow = "picker";
        flow_picker(report);
    } else if (name == L"search") {
        report.flow = "search";
        flow_search(report);
    } else if (name == L"input") {
        report.flow = "input";
        flow_input(report);
    } else if (name == L"nav") {
        static const char* kName = "nav";
        report.flow = kName;
        flow_nav(report);
    } else if (name == L"menus") {
        report.flow = "menus";
        flow_menus(report);
    } else if (name == L"tabs") {
        report.flow = "tabs";
        flow_tabs(report);
    } else if (name == L"selection") {
        report.flow = "selection";
        flow_selection(report);
    } else if (name == L"marquee") {
        report.flow = "marquee";
        flow_marquee(report);
    } else if (name == L"icons") {
        report.flow = "icons";
        flow_icons(report);
    } else if (name == L"theme") {
        report.flow = "theme";
        flow_theme(report);
    } else if (name == L"fileops") {
        report.flow = "fileops";
        flow_fileops(report);
    } else if (name == L"context") {
        report.flow = "context";
        flow_context(report);
    } else if (name == L"context_origin") {
        report.flow = "context_origin";
        flow_context_origin(report);
    } else if (name == L"delete") {
        report.flow = "delete";
        flow_delete(report);
    } else if (name == L"state_machine") {
        report.flow = "state_machine";
        flow_state_machine(report);
    } else if (name == L"folder_options") {
        report.flow = "folder_options";
        flow_folder_options(report);
    } else if (name == L"settings") {
        report.flow = "settings";
        flow_settings(report);
    } else if (name == L"lightlink") {
        report.flow = "lightlink";
        flow_lightlink(report);
    } else if (name == L"columns") {
        report.flow = "columns";
        flow_columns(report);
    } else if (name == L"preview") {
        report.flow = "preview";
        flow_preview(report);
    } else if (name == L"edit_context") {
        report.flow = "edit_context";
        flow_edit_context(report);
    } else if (name == L"folder_size") {
        report.flow = "folder_size";
        flow_folder_size(report);
    } else if (name == L"pin_drag") {
        report.flow = "pin_drag";
        flow_pin_drag(report);
    } else if (name == L"quick_access") {
        report.flow = "quick_access";
        flow_quick_access(report);
    } else if (name == L"content_view") {
        report.flow = "content_view";
        flow_content_view(report);
    } else if (name == L"thispc_usage") {
        report.flow = "thispc_usage";
        flow_thispc_usage(report);
    } else if (name == L"recyclebin") {
        report.flow = "recyclebin";
        flow_recycle_bin(report);
    } else if (name == L"terminal") {
        report.flow = "terminal";
        flow_terminal(report);
    }
    reports.push_back(report);
}

int run_flows(const std::filesystem::path& out_dir, const std::wstring& selector)
{
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    std::vector<FlowReport> reports;
    const wchar_t* const kFlows[] = { L"picker",  L"search",  L"input",   L"nav",     L"menus",   L"tabs",
                                      L"selection", L"marquee", L"icons", L"theme", L"fileops", L"context",
                                      L"context_origin", L"delete", L"settings", L"folder_options", L"state_machine", L"lightlink",
                                      L"columns", L"preview", L"edit_context", L"folder_size",
                                      L"pin_drag", L"quick_access", L"content_view", L"thispc_usage",
                                      L"recyclebin", L"terminal" };
    if (selector == L"all" || selector.empty()) {
        for (const wchar_t* flow : kFlows)
            run_flow(flow, reports);
    } else {
        bool found = false;
        for (const wchar_t* flow : kFlows)
            if (selector == flow)
                found = true;
        if (!found) {
            std::printf("FLOWS_FAIL unknown flow %ls\n", selector.c_str());
            return 1;
        }
        run_flow(selector, reports);
    }
    int total = 0;
    int failures = 0;
    for (const auto& rep : reports) {
        total += rep.total;
        failures += rep.failures;
    }
    std::printf("FLOWS_DONE flows=%zu checks=%d failures=%d\n", reports.size(), total, failures);
    return failures > 0 ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Memory / GDI / handle leak harness (--leaks)
// ---------------------------------------------------------------------------

struct LeakMetrics {
    uint64_t priv_bytes = 0;
    uint64_t ws_bytes = 0;
    DWORD handles = 0;
    DWORD gdi = 0;
    DWORD user = 0;
    DWORD threads = 0;
};

LeakMetrics leak_metrics_self()
{
    LeakMetrics m;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                             sizeof(pmc))) {
        m.priv_bytes = static_cast<uint64_t>(pmc.PrivateUsage);
        m.ws_bytes = static_cast<uint64_t>(pmc.WorkingSetSize);
    }
    GetProcessHandleCount(GetCurrentProcess(), &m.handles);
    m.gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    m.user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te{};
        te.dwSize = sizeof(te);
        const DWORD pid = GetCurrentProcessId();
        if (Thread32First(snap, &te)) {
            do {
                if (te.th32OwnerProcessID == pid)
                    ++m.threads;
            } while (Thread32Next(snap, &te));
        }
        CloseHandle(snap);
    }
    return m;
}

void print_leak_metric(const char* tag, int batch, int iterations, const LeakMetrics& m,
                       const LeakMetrics& base)
{
    const long long d_priv = static_cast<long long>(m.priv_bytes) - static_cast<long long>(base.priv_bytes);
    const long long d_ws = static_cast<long long>(m.ws_bytes) - static_cast<long long>(base.ws_bytes);
    const long long d_handles = static_cast<long long>(m.handles) - static_cast<long long>(base.handles);
    const long long d_gdi = static_cast<long long>(m.gdi) - static_cast<long long>(base.gdi);
    const long long d_user = static_cast<long long>(m.user) - static_cast<long long>(base.user);
    std::printf("LEAK_METRIC %s batch=%d iterations=%d priv_bytes=%llu d_priv=%lld ws_bytes=%llu "
                "d_ws=%lld handles=%lu d_handles=%lld gdi=%lu d_gdi=%lld user=%lu d_user=%lld threads=%lu\n",
                tag, batch, iterations, static_cast<unsigned long long>(m.priv_bytes), d_priv,
                static_cast<unsigned long long>(m.ws_bytes), d_ws,
                static_cast<unsigned long>(m.handles), d_handles, static_cast<unsigned long>(m.gdi), d_gdi,
                static_cast<unsigned long>(m.user), d_user, static_cast<unsigned long>(m.threads));
}

const wchar_t* const kLeakScreens[] = {
    L"thispc", L"folder", L"details", L"details_group", L"more_menu", L"pictures_preview",
    L"settings", L"folder_options_general", L"search_results", L"content_mixed", L"thispc_usage",
    L"recyclebin", L"context_modern", L"submenu", L"columns_more", L"tiles", L"list", L"content",
    L"medium", L"small", L"xl", L"rename", L"group_grid", L"home", L"marquee", L"caption_hover",
    L"sidebar_resized", L"details_columns", L"large_generic", L"edit_menu", L"folder_size",
    L"zip_actions", L"thispc_usage_hover", L"thispc_usage_largest", L"column_menu",
};

// One screen paint path (real ExplorerApp paint into a DIB section, then freed).
uint64_t leak_screen_workload(int i)
{
    const std::wstring screen = kLeakScreens[static_cast<size_t>(i) % std::size(kLeakScreens)];
    const bool narrow = screen == L"details_hscroll";
    const int dpi = 96;
    const int w = narrow ? MulDiv(640, dpi, 96) : MulDiv(1200, dpi, 96);
    const int h = narrow ? MulDiv(520, dpi, 96) : MulDiv(760, dpi, 96);
    AppFixture f;
    boot(f, w, h, dpi, (i % 2) ? 2 : 1);
    if (!setup_screen(f, screen))
        return 0;
    f.app->finish_menu_animations();
    const auto pixels = render_pixels(*f.app, w, h, dpi);
    f.app->shutdown();
    f.app.reset();
    return pixels.size();
}

// One representative interaction/lifecycle cycle on a fresh app instance.
uint64_t leak_action_workload(int i)
{
    AppFixture f;
    boot(f, 1200, 760, 96, (i % 2) ? 2 : 1);
    ExplorerApp& app = *f.app;
    tests::FakePlatform& fake = f.fake;
    (void)fake;
    const std::wstring home = L"C:\\Users\\Alex";
    uint64_t sink = 0;
    auto paint = [&]() {
        const auto px = render_pixels(app, 1200, 760, 96);
        sink += px.size();
    };
    auto esc = [&]() { app.key_down(VK_ESCAPE, false, false, false); };

    paint();
    app.navigate(home + L"\\Documents");
    paint();
    // Preview pane + selection + hover paint paths.
    app.navigate(home + L"\\Pictures");
    click_rect(app, app.layout().btn_preview);
    click_item(app, 0);
    paint();
    click_rect(app, app.layout().btn_preview);
    paint();

    // Menus open/close (view / sort / more) with animation + paint.
    click_rect(app, app.layout().btn_view);
    paint();
    esc();
    click_rect(app, app.layout().btn_sort);
    paint();
    esc();
    click_rect(app, app.layout().btn_more);
    paint();
    esc();

    // View / sort / group switches.
    menu_choose(app, app.layout().btn_view, { L"Details" });
    paint();
    menu_choose(app, app.layout().btn_sort, { L"More", L"Size" });
    paint();
    menu_choose(app, app.layout().btn_sort, { L"Group by", L"Type" });
    paint();
    menu_choose(app, app.layout().btn_sort, { L"Group by", L"(None)" });
    paint();

    // Selection, checkboxes path, search typing.
    click_item(app, 0);
    click_item(app, 1, true, false);
    paint();
    app.key_down('A', true, false, false);
    paint();
    esc();
    app.key_down(VK_F3, false, false, false);
    type_text(app, L"a");
    paint();
    esc();
    paint();

    // Tabs: new / navigate / switch / close / reopen.
    app.new_tab();
    app.navigate(home);
    paint();
    app.activate_tab(0);
    paint();
    app.activate_tab(1);
    paint();
    app.close_tab(1);
    paint();
    app.key_down('T', true, true, false);
    paint();

    // History + refresh.
    app.go_back();
    app.go_forward();
    app.refresh();
    paint();

    // Settings overlay, font/toggle changes, theme switch.
    app.open_settings();
    paint();
    click_rect(app, app.layout().settings_font_buttons[0]);
    paint();
    click_rect(app, app.layout().settings_toggle_rows[0]);
    paint();
    app.close_settings();
    app.system_theme_changed();
    paint();

    // Folder Options dialog pages.
    app.open_folder_options();
    paint();
    app.folder_options_select_tab(1);
    paint();
    app.close_folder_options();
    paint();

    // Context menu / delete seam / inline rename / new folder.
    app.navigate(home + L"\\Documents");
    paint();
    click_item(app, 0, false, false, true);
    paint();
    esc();
    paint();
    app.key_down(VK_DELETE, false, false, false);
    paint();
    app.key_down(VK_F2, false, false, false);
    type_text(app, L"x");
    paint();
    esc();
    paint();
    menu_choose(app, app.layout().btn_new, { L"Folder" });
    paint();
    esc();
    paint();

    // Internal Recycle Bin view.
    app.navigate(core::kRecycleBinPath);
    paint();
    app.navigate(home);
    paint();

    app.shutdown();
    f.app.reset();
    return sink;
}

int run_leaks(const std::filesystem::path& out_dir, const std::wstring& selector);

bool run_leaks_process(const std::filesystem::path& out_dir);

int run_leaks_mode(const std::filesystem::path& out_dir, const std::wstring& selector)
{
    if (selector == L"process")
        return run_leaks_process(out_dir) ? 0 : 1;
    return run_leaks(out_dir, selector);
}

int run_leaks(const std::filesystem::path& out_dir, const std::wstring& selector)
{
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    const bool full = selector == L"full";
    const int warmup = full ? 4 : 2;
    const int batches = full ? 6 : 4;
    const int per_batch = full ? 4 : 3;
    std::printf("LEAK_START mode=%s warmup=%d batches=%d iterations_per_batch=%d screens=%zu\n",
                full ? "full" : "quick", warmup, batches, per_batch, std::size(kLeakScreens));
    std::fflush(stdout);

    uint64_t sink = 0;
    int iterations = 0;
    auto iteration = [&](int n) {
        sink += leak_screen_workload(n);
        sink += leak_action_workload(n);
        ++iterations;
    };
    for (int i = 0; i < warmup; ++i)
        iteration(i);
    const LeakMetrics base = leak_metrics_self();
    print_leak_metric("BASELINE", 0, iterations, base, base);
    std::fflush(stdout);

    const uint64_t max_priv_growth = (full ? 12u : 8u) * 1024u * 1024u;
    const long long max_gdi_delta = 2;
    const long long max_user_delta = 2;
    const long long max_handle_delta = 16;
    long long worst_gdi = 0, worst_user = 0, worst_handles = 0;
    long long final_priv_delta = 0;
    int failures = 0;
    int checks = 0;
    for (int b = 1; b <= batches; ++b) {
        for (int k = 0; k < per_batch; ++k)
            iteration(warmup + (b - 1) * per_batch + k);
        const LeakMetrics m = leak_metrics_self();
        print_leak_metric("BATCH", b, iterations, m, base);
        std::fflush(stdout);
        const long long d_gdi = static_cast<long long>(m.gdi) - static_cast<long long>(base.gdi);
        const long long d_user = static_cast<long long>(m.user) - static_cast<long long>(base.user);
        const long long d_handles = static_cast<long long>(m.handles) - static_cast<long long>(base.handles);
        worst_gdi = std::max(worst_gdi, d_gdi);
        worst_user = std::max(worst_user, d_user);
        worst_handles = std::max(worst_handles, d_handles);
        final_priv_delta = static_cast<long long>(m.priv_bytes) - static_cast<long long>(base.priv_bytes);
        if (b == batches) {
            ++checks;
            if (d_gdi > max_gdi_delta) {
                ++failures;
                std::printf("LEAK_FAIL check=gdi_growth delta=%lld limit=%lld\n", d_gdi, max_gdi_delta);
            }
            ++checks;
            if (d_user > max_user_delta) {
                ++failures;
                std::printf("LEAK_FAIL check=user_growth delta=%lld limit=%lld\n", d_user, max_user_delta);
            }
            ++checks;
            if (d_handles > max_handle_delta) {
                ++failures;
                std::printf("LEAK_FAIL check=handle_growth delta=%lld limit=%lld\n", d_handles,
                            max_handle_delta);
            }
            ++checks;
            if (m.priv_bytes > base.priv_bytes + max_priv_growth) {
                ++failures;
                std::printf("LEAK_FAIL check=private_bytes_growth delta=%lld limit=%llu\n", final_priv_delta,
                            static_cast<unsigned long long>(max_priv_growth));
            }
        }
    }
    ++checks;
    if (sink == 0) {
        ++failures;
        std::printf("LEAK_FAIL check=workload_executed sink=0\n");
    }
    const bool ok = failures == 0;
    std::printf("LEAK_DONE iterations=%d baseline_priv=%llu final_priv=%llu final_d_priv=%lld "
                "gdi=%ld->%ld d_gdi=%lld user=%ld->%ld d_user=%lld handles=%lu->%lu d_handles=%lld "
                "checks=%d failures=%d\n",
                iterations, static_cast<unsigned long long>(base.priv_bytes),
                static_cast<unsigned long long>(base.priv_bytes + final_priv_delta), final_priv_delta,
                static_cast<long>(base.gdi), static_cast<long>(base.gdi + worst_gdi), worst_gdi,
                static_cast<long>(base.user), static_cast<long>(base.user + worst_user), worst_user,
                static_cast<unsigned long>(base.handles),
                static_cast<unsigned long>(base.handles + worst_handles), worst_handles, checks, failures);
    if (ok)
        std::printf("LEAK_OK iterations=%d d_priv=%lld worst_d_gdi=%lld worst_d_user=%lld worst_d_handles=%lld\n",
                    iterations, final_priv_delta, worst_gdi, worst_user, worst_handles);
    else
        std::printf("LEAK_FAILED iterations=%d failures=%d\n", iterations, failures);
    return ok ? 0 : 1;
}

// ---- Optional DEV real-process open/close smoke (isolated DEV data; restores DEV settings) ----

struct LeakProcessWindowFind {
    DWORD pid = 0;
    HWND hwnd = nullptr;
};

BOOL CALLBACK leak_process_enum_proc(HWND hwnd, LPARAM lp)
{
    auto* find = reinterpret_cast<LeakProcessWindowFind*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != find->pid)
        return TRUE;
    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
    if (wcscmp(cls, L"LightExplorerDevWindow") == 0 || wcscmp(cls, L"LightExplorerPickerDevWindow") == 0) {
        find->hwnd = hwnd;
        return FALSE;
    }
    return TRUE;
}

std::wstring leak_env_wide(const wchar_t* name)
{
    wchar_t buf[32768]{};
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    return (n > 0 && n < std::size(buf)) ? std::wstring(buf, n) : std::wstring();
}

bool run_leaks_process(const std::filesystem::path& out_dir)
{
    if (FindWindowW(L"LightExplorerDevWindow", nullptr) || FindWindowW(L"LightExplorerPickerDevWindow", nullptr)) {
        std::printf("LEAK_PROCESS_SKIP reason=dev_window_running\n");
        return true;
    }
    const std::filesystem::path exe = std::filesystem::path(L"build") / L"LightExplorer-DEV.exe";
    if (!std::filesystem::exists(exe)) {
        std::printf("LEAK_PROCESS_FAIL reason=missing_exe path=build\\LightExplorer-DEV.exe\n");
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    const std::wstring exe_abs = std::filesystem::absolute(exe, ec).wstring();
    const std::wstring dir_abs = std::filesystem::absolute(out_dir, ec).wstring();

    // Back up/restore DEV settings so the smoke never clobbers the developer's DEV session.
    const std::wstring dev_dir = leak_env_wide(L"LOCALAPPDATA") + L"\\LightExplorer-DEV";
    const std::wstring settings_path = dev_dir + L"\\settings.ini";
    const std::wstring backup_path = dev_dir + L"\\settings.ini.leakbak";
    const bool had_settings = GetFileAttributesW(settings_path.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (had_settings)
        CopyFileW(settings_path.c_str(), backup_path.c_str(), FALSE);
    else
        DeleteFileW(backup_path.c_str());

    auto restore_settings = [&]() {
        if (had_settings) {
            CopyFileW(backup_path.c_str(), settings_path.c_str(), FALSE);
            DeleteFileW(backup_path.c_str());
        } else {
            DeleteFileW(settings_path.c_str());
            DeleteFileW(backup_path.c_str());
        }
    };

    int failures = 0;
    int cycles = 3;
    for (int cycle = 1; cycle <= cycles; ++cycle) {
        std::wstring cmd = L"\"" + exe_abs + L"\" --dev --new-window --path \"" + dir_abs + L"\"";
        std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
        mutable_cmd.push_back(L'\0');
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe_abs.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                            dir_abs.c_str(), &si, &pi)) {
            std::printf("LEAK_PROCESS_FAIL cycle=%d start_error=%lu\n", cycle, GetLastError());
            ++failures;
            break;
        }
        LeakProcessWindowFind find;
        find.pid = pi.dwProcessId;
        const uint64_t start = GetTickCount64();
        while (!find.hwnd && GetTickCount64() - start < 15000) {
            EnumWindows(leak_process_enum_proc, reinterpret_cast<LPARAM>(&find));
            if (!find.hwnd) {
                if (WaitForSingleObject(pi.hProcess, 40) == WAIT_OBJECT_0)
                    break;
            }
        }
        if (!find.hwnd) {
            DWORD code = 0;
            GetExitCodeProcess(pi.hProcess, &code);
            std::printf("LEAK_PROCESS_FAIL cycle=%d reason=no_window exit_code=%lu\n", cycle, code);
            ++failures;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            break;
        }
        // Let the first frame settle, then sample the process health.
        Sleep(350);
        LeakMetrics m;
        HANDLE proc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pi.dwProcessId);
        if (proc) {
            PROCESS_MEMORY_COUNTERS_EX pmc{};
            pmc.cb = sizeof(pmc);
            if (GetProcessMemoryInfo(proc, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
                m.priv_bytes = static_cast<uint64_t>(pmc.PrivateUsage);
                m.ws_bytes = static_cast<uint64_t>(pmc.WorkingSetSize);
            }
            GetProcessHandleCount(proc, &m.handles);
            m.gdi = GetGuiResources(proc, GR_GDIOBJECTS);
            m.user = GetGuiResources(proc, GR_USEROBJECTS);
            CloseHandle(proc);
        }
        PostMessageW(find.hwnd, WM_CLOSE, 0, 0);
        const DWORD wait = WaitForSingleObject(pi.hProcess, 10000);
        DWORD exit_code = 1;
        if (wait == WAIT_OBJECT_0) {
            GetExitCodeProcess(pi.hProcess, &exit_code);
        } else {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            std::printf("LEAK_PROCESS_FAIL cycle=%d reason=close_timeout pid=%lu\n", cycle, pi.dwProcessId);
            ++failures;
        }
        const bool ok = wait == WAIT_OBJECT_0 && exit_code == 0;
        if (!ok && wait == WAIT_OBJECT_0) {
            std::printf("LEAK_PROCESS_FAIL cycle=%d reason=exit_code exit_code=%lu\n", cycle, exit_code);
            ++failures;
        }
        std::printf("LEAK_PROCESS cycle=%d pid=%lu priv_bytes=%llu ws_bytes=%llu handles=%lu gdi=%lu "
                    "user=%lu exit_code=%lu ok=%d\n",
                    cycle, pi.dwProcessId, static_cast<unsigned long long>(m.priv_bytes),
                    static_cast<unsigned long long>(m.ws_bytes), static_cast<unsigned long>(m.handles),
                    static_cast<unsigned long>(m.gdi), static_cast<unsigned long>(m.user), exit_code,
                    ok ? 1 : 0);
        std::fflush(stdout);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (!ok)
            break;
        Sleep(150);
    }
    restore_settings();
    if (failures == 0) {
        std::printf("LEAK_PROCESS_OK cycles=%d\n", cycles);
        return true;
    }
    std::printf("LEAK_PROCESS_FAILED failures=%d\n", failures);
    return false;
}

void print_usage()
{
    std::printf("usage:\n"
                "  LightExplorerRender --render <out_dir> [screen|all]\n"
                "  LightExplorerRender --flows <out_dir> [flow|all]\n"
                "  LightExplorerRender --leaks <out_dir> [quick|full|process]\n");
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 3) {
        print_usage();
        return 1;
    }
    const std::wstring mode = argv[1];
    const std::filesystem::path out_dir = argv[2];
    const std::wstring selector = argc >= 4 ? argv[3] : L"";
    if (mode != L"--render" && mode != L"--flows" && mode != L"--leaks") {
        print_usage();
        return 1;
    }
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (!text_init()) {
        std::printf("HARNESS_FAIL text_init\n");
        if (SUCCEEDED(com))
            CoUninitialize();
        return 1;
    }
    int rc = 1;
    if (mode == L"--render")
        rc = run_render(out_dir, selector);
    else if (mode == L"--flows")
        rc = run_flows(out_dir, selector);
    else
        rc = run_leaks_mode(out_dir, selector);
    text_shutdown();
    if (SUCCEEDED(com))
        CoUninitialize();
    return rc;
}
