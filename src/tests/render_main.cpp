// Windowless render + flow harness for LightExplorer. Uses the real ExplorerApp layout,
// paint, hit-test and handlers against FakePlatform (in-memory fixture); never touches real
// files, the registry, the clipboard or the shell.

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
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

#include "app_version.h"
#include "core/model.h"
#include "fake_platform.h"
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
    f.fake.set_settings(s);
    f.app = std::make_unique<ExplorerApp>(f.fake, &f.fake_icons);
    f.app->set_dpi(dpi);
    f.app->set_size(w, h);
    f.app->initialize();
}

int cx(const RECT& r) { return static_cast<int>((r.left + r.right) / 2); }
int cy(const RECT& r) { return static_cast<int>((r.top + r.bottom) / 2); }

void click(ExplorerApp& app, int x, int y, bool ctrl = false, bool shift = false, bool right = false,
           bool double_click = false)
{
    app.mouse_move(x, y);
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
        L"details", L"details_group", L"context", L"context_bg", L"delete_confirm", L"more_menu",
        L"delete_confirm_folder", L"delete_confirm_permanent", L"delete_confirm_multi", L"submenu",
        L"show_sub", L"tiles", L"list", L"content", L"medium", L"small", L"xl", L"search",
        L"rename", L"group_grid", L"home", L"marquee", L"caption_hover", L"sidebar_resized",
        L"settings", L"settings_checking", L"settings_uptodate", L"settings_available",
        L"settings_downloading", L"settings_error", L"settings_installed",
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
    if (screen == L"folder") {
        app.navigate(L"C:\\");
        return true;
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
    if (screen == L"delete_confirm") {
        app.navigate(home + L"\\Documents");
        click_item_by_name(app, L"Welcome.txt");
        app.key_down(VK_DELETE, false, false, false);
        return true;
    }
    if (screen == L"delete_confirm_folder") {
        app.navigate(home);
        click_item_by_name(app, L"Projects");
        app.key_down(VK_DELETE, false, false, false);
        return true;
    }
    if (screen == L"delete_confirm_permanent") {
        app.navigate(home + L"\\Documents");
        click_item_by_name(app, L"Welcome.txt");
        app.key_down(VK_DELETE, false, true, false);
        return true;
    }
    if (screen == L"delete_confirm_multi") {
        app.navigate(home + L"\\Documents");
        click_item_by_name(app, L"Notes.txt");
        click_item_by_name(app, L"Welcome.txt", true, false, false);
        app.key_down(VK_DELETE, false, false, false);
        return true;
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
        app.mouse_move(cx(r), cy(r));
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
    if (screen == L"caption_hover") {
        app.navigate(L"C:\\");
        const RECT r = app.layout().caption_close;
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
    { L"light-144", false, 144 },
    { L"dark-144", true, 144 },
};

bool render_screen(const std::filesystem::path& out_dir, const std::wstring& screen, const Variant& variant)
{
    AppFixture f;
    const int dpi = variant.dpi;
    const int w = MulDiv(1200, dpi, 96);
    const int h = MulDiv(760, dpi, 96);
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

    // Double-click the C: drive card -> navigate into the drive root.
    const int drive_idx = find_arr_index_by_path(app, L"C:\\");
    r.check("drive_card_found", drive_idx >= 0);
    click_item(app, drive_idx, false, false, false, true);
    r.check("drive_navigate", app.tab().path == L"C:\\" && app.tab().entries.size() == 16);
    r.check("drive_crumbs", app.layout().crumbs.size() == 1 &&
                                app.layout().crumbs[0].label == L"Windows (C:)" &&
                                app.layout().address_icon.right > app.layout().address_icon.left);
    r.check("drive_search_placeholder", app.folder_title() == L"Windows (C:)");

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

    // Ctrl+L, type a path (replaces the selected text), Enter.
    app.key_down('L', true, false, false);
    r.check("address_edit_open", app.path_edit_active());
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

    // Search filter + clear button + Escape.
    app.navigate(home + L"\\Pictures");
    app.key_down('F', true, false, false);
    r.check("search_focus", app.search_focused());
    type_text(app, L"be");
    r.check("search_filters", app.tab().arrangement.items.size() == 1 &&
                                  app.tab().entries[0].name == L"Beach.jpg");
    app.key_down(VK_ESCAPE, false, false, false);
    r.check("search_escape_clears", app.tab().search.empty() && app.tab().entries.size() == 6);
    app.key_down('F', true, false, false);
    type_text(app, L"zz");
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
                                        app.nav_width() == 222 && div.left < dx && div.right > dx &&
                                        app.layout().nav_pane.right == 222 && app.layout().content.left == 223);
        app.mouse_down(dx, dy, false, false, false, false);
        r.check("nav_divider_capture", app.nav_resizing() && app.mouse_captured() &&
                                           app.tab().path == before_path &&
                                           app.layout().nav_rows.size() == before_rows);
        app.mouse_move(dx + 80, dy);
        r.check("nav_divider_drag_live", app.nav_width() == 302 && app.layout().nav_w == 302 &&
                                             app.layout().nav_pane.right == 302 &&
                                             app.layout().content.left == 303 &&
                                             app.layout().nav_divider.left == 298 &&
                                             app.layout().nav_divider.right == 306);
        app.mouse_up(dx + 80, dy);
        r.check("nav_divider_drag_end", !app.nav_resizing() && !app.mouse_captured() &&
                                            app.nav_width() == 302 && app.tab().path == before_path);
        app.mouse_down(dx + 80, dy, false, false, false, false);
        app.mouse_move(dx + 80 - 500, dy);
        const bool clamped_low = app.nav_width() == 160 && app.layout().nav_pane.right == 160;
        app.mouse_move(dx + 80 + 1000, dy);
        const bool clamped_high = app.nav_width() == 420 && app.layout().nav_pane.right == 420 &&
                                  app.layout().content.left == 421;
        app.mouse_up(dx + 80 + 1000, dy);
        r.check("nav_divider_clamps", clamped_low && clamped_high && app.nav_width() == 420);
        app.mouse_down(420, dy, false, false, false, true);
        r.check("nav_divider_double_click_reset", app.nav_width() == 222 && app.layout().nav_pane.right == 222 &&
                                                     !app.nav_resizing() && !app.mouse_captured());
        app.mouse_down(222, dy, false, false, false, false);
        app.mouse_move(222 + 58, dy);
        app.mouse_up(222 + 58, dy);
        app.shutdown();
        r.check("nav_divider_persists", f.fake.have_settings && f.fake.settings.nav_pane_width == 280);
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
    app.key_down(VK_ESCAPE, false, false, false);
    r.check("view_menu_escape", app.menus().empty() && !app.menu_animating());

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

    // Show submenu via hover, then hidden items.
    click_rect(app, app.layout().btn_view);
    const MenuItem* show = app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"Show");
    r.check("show_item_found", show != nullptr);
    if (show) {
        const RECT sr = show->rect;
        app.mouse_move(cx(sr), cy(sr));
    }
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
    if (!app.menus().empty())
        click_menu_label(app, L"Group by");
    r.check("group_submenu_open", app.menus().size() == 2 && app.menus()[1].kind == MenuKind::GroupSub &&
                                      app.menus()[1].items.size() == 8 &&
                                      app.menus()[1].items[0].label == L"Name" &&
                                      app.menus()[1].items[4].label == L"Date created" &&
                                      app.menus()[1].items[7].label == L"Title" && !app.menus()[1].items[7].enabled);
    if (app.menus().size() == 2)
        click_menu_label(app, L"Type");
    r.check("group_by_type", app.tab().group == core::GroupField::Type && app.menus().empty() &&
                                 app.tab().arrangement.groups.size() == 3 &&
                                 app.tab().arrangement.groups[0] == L"File" &&
                                 app.tab().arrangement.groups[1] == L"File folder");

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
                                      text->enabled && bitmap && bitmap->enabled && archive &&
                                      !archive->enabled);
    }
    // Click outside closes without activating anything behind the menu.
    click(app, static_cast<int>(app.layout().content_viewport.left + 40),
          static_cast<int>(app.layout().content_viewport.bottom - 30));
    r.check("new_menu_outside_closes", app.menus().empty());

    // More menu (reference layout) + Options submenu + DEV walls.
    click_rect(app, app.layout().btn_more);
    const bool more_ok = app.menus().size() == 1 && app.menus()[0].kind == MenuKind::More &&
                         app.menus()[0].items.size() == 12 &&
                         app.menus()[0].items[0].label == L"Compress to ZIP file" &&
                         app.menus()[0].items[1].label == L"Add to favorites" &&
                         app.menus()[0].items[2].label == L"Copy path" &&
                         app.menus()[0].items[4].label == L"Select all" &&
                         app.menus()[0].items[5].label == L"Select none" &&
                         app.menus()[0].items[6].label == L"Invert selection" &&
                         app.menus()[0].items[8].label == L"Properties" &&
                         app.menus()[0].items[9].label == L"Options" &&
                         app.menus()[0].items[9].submenu == MenuKind::MoreOptions &&
                         app.menus()[0].items[10].kind == MenuItem::Kind::Separator &&
                         app.menus()[0].items[11].label == L"Settings" &&
                         app.menus()[0].items[11].command == Command::MoreSettings &&
                         app.menus()[0].items[11].icon == IconId::MoreOptions &&
                         !app.menus()[0].items[0].enabled;  // nothing selected yet
    r.check("more_menu_open", more_ok);
    if (!app.menus().empty())
        app.mouse_move(cx(app.menus()[0].items[9].rect), cy(app.menus()[0].items[9].rect));
    r.check("more_options_submenu", app.menus().size() == 2 && app.menus()[1].kind == MenuKind::MoreOptions &&
                                        app.menus()[1].items.size() == 5);
    app.key_down(VK_ESCAPE, false, false, false);
    app.key_down(VK_ESCAPE, false, false, false);
    f.fake.dev_flag = true;
    click_rect(app, app.layout().btn_more);
    if (!app.menus().empty())
        app.mouse_move(cx(app.menus()[0].items[9].rect), cy(app.menus()[0].items[9].rect));
    const MenuItem* verb = app.menus().size() == 2
                               ? menu_item_by_label(app.menus()[1], L"Add 'Open in LightExplorer' to folder menu")
                               : nullptr;
    const MenuItem* def = app.menus().size() == 2
                              ? menu_item_by_label(app.menus()[1], L"Use LightExplorer as default file manager")
                              : nullptr;
    r.check("more_menu_dev_disabled", verb && !verb->enabled && def && !def->enabled);
    app.key_down(VK_ESCAPE, false, false, false);
    app.key_down(VK_ESCAPE, false, false, false);
    f.fake.dev_flag = false;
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
    app.shutdown();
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

    app.mouse_down(ex, ey, false, false, true, false);
    app.mouse_move(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);
    r.check("shift_marquee_additive", app.marquee_active() && core::selected_count(t.selected) == expected + 1);
    app.mouse_up(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);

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
        menu_item_by_label(app.menus()[0], L"Show more options") != nullptr &&
        menu_item_by_label(app.menus()[0], L"View") == nullptr;
    r.check("right_drag_release_opens_item_menu", !app.marquee_active() && !app.marquee_from_right() &&
                                                     core::selected_count(t.selected) == expected &&
                                                     right_item_menu);
    app.key_down(VK_ESCAPE, false, false, false);

    app.mouse_down(ex, ey, true, false, false, false);
    app.mouse_move(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6);
    app.key_down(VK_ESCAPE, false, false, false);
    r.check("right_drag_esc_cancels", !app.marquee_active() && core::selected_count(t.selected) == 0);
    app.mouse_up(static_cast<int>(vp.left) + 20, static_cast<int>(vp.top) + 6, true);
    r.check("right_drag_esc_no_menu", app.menus().empty() && core::selected_count(t.selected) == 0);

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

    // Right-press on an item keeps existing behavior: no marquee, item menu immediately.
    int rx = 0, ry = 0;
    r.check("item_center_right_ok", item_center(app, 2, rx, ry));
    app.mouse_down(rx, ry, true, false, false, false);
    r.check("right_item_press_no_marquee",
            !app.marquee_active() && app.menus().size() == 1 &&
                menu_item_by_label(app.menus()[0], L"Open") != nullptr &&
                menu_item_by_label(app.menus()[0], L"View") == nullptr);
    app.mouse_up(rx, ry, true);
    r.check("right_item_stays_item_menu", app.menus().size() == 1 &&
                                              menu_item_by_label(app.menus()[0], L"Open") != nullptr);
    app.key_down(VK_ESCAPE, false, false, false);

    // Dragging from an item must never start a marquee.
    int ix = 0, iy = 0;
    r.check("item_center_ok", item_center(app, 2, ix, iy));
    app.mouse_down(ix, iy, false, false, false, false);
    r.check("no_marquee_on_item", !app.marquee_active() && core::selected_count(t.selected) == 1 &&
                                      t.selected[2] != 0);
    app.mouse_move(ix - 60, iy - 60);
    r.check("item_drag_no_marquee", !app.marquee_active());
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
    for (const auto& vc : views) {
        menu_choose(app, app.layout().btn_view, { vc.label });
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
    }
    app.shutdown();
}

void flow_icons(FlowReport& r)
{
    AppFixture f;
    boot(f);
    ExplorerApp& app = *f.app;
    const std::wstring home = L"C:\\Users\\Alex";

    app.navigate(home + L"\\Downloads");
    f.fake_icons.request_count = 0;
    render_pixels(app, 1200, 760, 96);
    r.check("path_icon_requests", f.fake_icons.request_count == 2 && f.fake_icons.pending_count() == 2);
    render_pixels(app, 1200, 760, 96);
    r.check("path_icon_dedup_paint", f.fake_icons.request_count == 2);
    f.fake_icons.complete_pending();
    r.check("path_icon_cache_stored", f.fake_icons.cache_count() == 2 && f.fake_icons.pending_count() == 0);
    render_pixels(app, 1200, 760, 96);
    r.check("path_icon_cache_no_rerequest", f.fake_icons.request_count == 2);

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
                ui::metrics::kMenuRadius >= 5 && ui::metrics::kMenuRadius <= 6);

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
    r.check("caption_rects_46x32", (L.caption_close.right - L.caption_close.left) == 46 &&
                                       (L.caption_close.bottom - L.caption_close.top) == 32 &&
                                       L.caption_close.right == 1200 && L.caption_max.right == L.caption_close.left &&
                                       L.caption_min.right == L.caption_max.left);
    r.check("caption_centered_in_strip", L.caption_close.top == 4 && L.caption_close.bottom == 36);
    r.check("caption_hit_rects",
            a.hit_test(cx(L.caption_close), cy(L.caption_close)).kind == Hit::Kind::CaptionClose &&
                a.hit_test(cx(L.caption_max), cy(L.caption_max)).kind == Hit::Kind::CaptionMax &&
                a.hit_test(cx(L.caption_min), cy(L.caption_min)).kind == Hit::Kind::CaptionMin);
    a.shutdown();
    d.shutdown();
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
    r.check("new_folder", menu_choose(app, app.layout().btn_new, { L"Folder" }) &&
                              has_in(documents, L"New folder") && selected_name() == L"New folder");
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
                                       app.layout().btn_extract_all.right > app.layout().btn_extract_all.left);
    {
        const RECT extract_btn = app.layout().btn_extract_all;
        click_rect(app, extract_btn);
    }
    r.check("extract_archive", has_in(documents, L"Welcome") && selected_name() == L"Welcome" &&
                                   has_op(fake, L"extract_zip:"));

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

    // Delete to Recycle Bin with confirmation (Cancel keeps the file).
    app.navigate(documents);
    click_item_by_name(app, L"Notes.txt");
    app.key_down(VK_DELETE, false, false, false);
    r.check("delete_dialog_open", app.dialog_active() &&
                                      app.layout().dialog_rect.right > app.layout().dialog_rect.left);
    {
        const RECT dr = app.layout().dialog_rect;
        const bool dlg_ok = app.dialog_title() == L"Delete File" &&
                            app.dialog_message() ==
                                L"Are you sure you want to move this file to the Recycle Bin?" &&
                            app.dialog_name() == L"Notes.txt" &&
                            app.dialog_type_line() == L"Item type: Text Document" &&
                            app.dialog_size_line().rfind(L"Size: ", 0) == 0 && app.dialog_focus() == 0 &&
                            (dr.right - dr.left) == 500 && (dr.bottom - dr.top) == 236 &&
                            app.layout().dialog_delete.right <= app.layout().dialog_cancel.left &&
                            app.layout().dialog_delete.left < app.layout().dialog_delete.right &&
                            app.layout().dialog_cancel.bottom <= dr.bottom &&
                            app.layout().dialog_close.right <= dr.right &&
                            app.layout().dialog_close.right > app.layout().dialog_close.left;
        r.check("delete_dialog_win11_content", dlg_ok);
        app.key_down(VK_TAB, false, false, false);
        const bool focused_no = app.dialog_focus() == 1;
        app.key_down(VK_TAB, false, false, false);
        r.check("delete_dialog_tab_focus", focused_no && app.dialog_focus() == 0);
    }
    click_rect(app, app.layout().dialog_cancel);
    r.check("delete_cancel", !app.dialog_active() && has_in(documents, L"Notes.txt"));
    app.key_down(VK_DELETE, false, false, false);
    click_rect(app, app.layout().dialog_delete);
    bool recycled = false;
    for (const auto& op : fake.ops_log)
        if (op.rfind(L"delete_recycle:", 0) == 0 && op.find(L"Notes.txt") != std::wstring::npos)
            recycled = true;
    r.check("delete_recycle", !app.dialog_active() && !has_in(documents, L"Notes.txt") && recycled &&
                                  app.notice().find(L"Recycle Bin") != std::wstring::npos);

    // Shift+Delete -> permanent delete with its own dialog/default Enter.
    click_item_by_name(app, L"Project Plan.md");
    app.key_down(VK_DELETE, false, true, false);
    r.check("permanent_dialog", app.dialog_active());
    r.check("permanent_dialog_text",
            app.dialog_title() == L"Delete File" &&
                app.dialog_message() == L"Are you sure you want to permanently delete this file?" &&
                app.dialog_type_line() == L"Item type: Markdown Document");
    app.key_down(VK_RETURN, false, false, false);
    bool permanent = false;
    for (const auto& op : fake.ops_log)
        if (op.rfind(L"delete_permanent:", 0) == 0 && op.find(L"Project Plan.md") != std::wstring::npos)
            permanent = true;
    r.check("delete_permanent", !app.dialog_active() && !has_in(documents, L"Project Plan.md") && permanent &&
                                    app.notice().find(L"Permanently") != std::wstring::npos);

    // Folder and multi-select delete dialogs use the Win11 wording; close X / Esc cancel.
    {
        app.navigate(home);
        click_item_by_name(app, L"Projects");
        app.key_down(VK_DELETE, false, false, false);
        const bool folder_dlg = app.dialog_active() && app.dialog_title() == L"Delete Folder" &&
                                app.dialog_message() ==
                                    L"Are you sure you want to move this folder to the Recycle Bin?" &&
                                app.dialog_name() == L"Projects" &&
                                app.dialog_type_line() == L"Item type: File folder";
        click_rect(app, app.layout().dialog_close);
        r.check("delete_dialog_folder_text",
                folder_dlg && !app.dialog_active() && has_in(home, L"Projects"));
        app.navigate(documents);
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Welcome - Copy.txt", true, false, false);
        app.key_down(VK_DELETE, false, false, false);
        const bool multi_dlg = app.dialog_active() && app.dialog_title() == L"Delete Multiple Items" &&
                               app.dialog_message() ==
                                   L"Are you sure you want to move these 2 items to the Recycle Bin?" &&
                               app.dialog_name() == L"2 items" &&
                               app.dialog_size_line().rfind(L"Total size: ", 0) == 0;
        app.key_down(VK_ESCAPE, false, false, false);
        r.check("delete_dialog_multi_text",
                multi_dlg && !app.dialog_active() && has_in(documents, L"Welcome.txt"));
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

    // Context verbs (Win11 modern layout): Open (bold), Edit in Notepad, Open with >,
    // Send to >, Copy as path, Share, Cut/Copy, Create shortcut, Delete/Rename, Properties,
    // Show more options. "Show in File Explorer" is no longer part of the file menu.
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
                            menu_item_by_label(app.menus()[0], L"Show more options") != nullptr &&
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

    // Disabled LightCompressor entry + More menu integration toggles + DEV wall.
    app.navigate(documents);
    click_rect(app, app.layout().btn_new);
    const MenuItem* archive = app.menus().empty() ? nullptr : menu_item_by_label(app.menus()[0], L"LightCompressor Archive");
    r.check("archive_disabled_without_cli", archive && !archive->enabled);
    app.key_down(VK_ESCAPE, false, false, false);

    r.check("more_add_favorite", menu_choose(app, app.layout().btn_more, { L"Add to favorites" }) &&
                                     std::any_of(app.pinned_folders().begin(), app.pinned_folders().end(),
                                                 [&](const std::wstring& p) { return core::iequals(p, documents); }) &&
                                     app.notice().find(L"favorites") != std::wstring::npos);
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
                                          fake.default_manager && fake.ops_log.back().find(L"shell_integration:0:1") != std::wstring::npos);
    r.check("integration_default_off", menu_choose(app, app.layout().btn_more, { L"Options", L"Use LightExplorer as default file manager" }) &&
                                           !fake.default_manager);
    r.check("integration_verb_on", menu_choose(app, app.layout().btn_more, { L"Options", L"Add 'Open in LightExplorer' to folder menu" }) &&
                                       fake.folder_verb);
    r.check("integration_verb_off", menu_choose(app, app.layout().btn_more, { L"Options", L"Add 'Open in LightExplorer' to folder menu" }) &&
                                        !fake.folder_verb);

    fake.dev_flag = true;
    click_rect(app, app.layout().btn_more);
    if (!app.menus().empty())
        app.mouse_move(cx(app.menus()[0].items[9].rect), cy(app.menus()[0].items[9].rect));
    const MenuItem* verb = app.menus().size() == 2
                               ? menu_item_by_label(app.menus()[1], L"Add 'Open in LightExplorer' to folder menu")
                               : nullptr;
    r.check("integration_dev_disabled", verb && !verb->enabled);
    app.key_down(VK_ESCAPE, false, false, false);
    app.key_down(VK_ESCAPE, false, false, false);
    app.shutdown();
}

void flow_context(FlowReport& r)
{
    AppFixture f;
    boot(f);
    tests::FakePlatform& fake = f.fake;
    ExplorerApp& app = *f.app;
    const std::wstring pictures = L"C:\\Users\\Alex\\Pictures";
    app.navigate(pictures);
    // Empty-background folder context menu: Win11 text-only layout, icon-less rows, disabled
    // gray Paste when empty, separators only around the reference groups.
    {
        const RECT vp = app.layout().content_viewport;
        click(app, vp.left + 40, vp.bottom - 30, false, false, true);
        const bool bg_open = app.menus().size() == 1 && app.menus()[0].kind == MenuKind::Context &&
                             core::selected_count(app.tab().selected) == 0;
        bool bg_ok = false;
        if (bg_open) {
            const Menu& m = app.menus()[0];
            const wchar_t* expected[] = { L"View", L"Sort by", L"Group by", L"Refresh", nullptr, L"Paste",
                                          L"Undo Delete", nullptr, L"Add a network location", nullptr,
                                          L"Properties", L"Show more options" };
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
                    m.items[6].command == Command::CtxUndoDelete && !m.items[6].enabled &&
                    m.items[6].shortcut == L"Ctrl+Z" &&
                    m.items[8].command == Command::CtxAddNetworkLocation && m.items[8].enabled &&
                    m.items[11].command == Command::CtxShowMoreOptions && m.items[11].enabled &&
                    m.items[0].submenu == MenuKind::View && m.items[1].submenu == MenuKind::Sort &&
                    m.items[2].submenu == MenuKind::GroupSub &&
                    (m.rect.right - m.rect.left) == 238 && (m.rect.bottom - m.rect.top) == 248 &&
                    (m.items[0].rect.bottom - m.items[0].rect.top) == 24 &&
                    m.anim_scale && m.anim_dy > 0 && app.menu_animating();
        }
        r.check("background_context_win11_layout", bg_ok);
        app.key_down(VK_ESCAPE, false, false, false);
    }

    // Background "Show more options" invokes the classic shell context menu seam (no paths).
    {
        const RECT vp = app.layout().content_viewport;
        click(app, vp.left + 40, vp.bottom - 30, false, false, true);
        click_menu_label(app, L"Show more options");
        bool logged = false;
        for (const auto& op : fake.ops_log)
            if (op.rfind(L"shell_menu:" + pictures + L"|@", 0) == 0)
                logged = true;
        r.check("background_show_more_options", logged && app.menus().empty());
    }

    // Add a network location (best-effort shell wizard through the platform seam).
    {
        const RECT vp = app.layout().content_viewport;
        click(app, vp.left + 40, vp.bottom - 30, false, false, true);
        click_menu_label(app, L"Add a network location");
        bool network = false;
        for (const auto& op : fake.ops_log)
            if (op == L"add_network_location")
                network = true;
        r.check("background_add_network_location", network && app.menus().empty());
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
            const wchar_t* expected[] = { L"Open", L"Edit in Notepad", L"Open with", nullptr,
                                          L"Compress to ZIP file", L"Copy as path", L"Share",
                                          L"Send to", nullptr, L"Cut", L"Copy", nullptr,
                                          L"Create shortcut", nullptr, L"Delete", L"Rename", nullptr,
                                          L"Properties", L"Show more options" };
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
                 m.items[1].command == Command::CtxEditNotepad &&
                 m.items[2].submenu == MenuKind::OpenWithSub &&
                 m.items[7].submenu == MenuKind::SendToSub &&
                 m.items[18].command == Command::CtxShowMoreOptions && m.items[18].enabled &&
                 (m.rect.right - m.rect.left) == 238 && m.anim_scale;
        }
        r.check("file_context_win11_structure", ok);
        bool ow_ok = false, st_ok = false;
        if (!app.menus().empty()) {
            const MenuItem* ow = menu_item_by_label(app.menus()[0], L"Open with");
            const MenuItem* st = menu_item_by_label(app.menus()[0], L"Send to");
            if (ow) {
                app.mouse_move(cx(ow->rect), cy(ow->rect));
                ow_ok = app.menus().size() == 2 && app.menus()[1].kind == MenuKind::OpenWithSub &&
                        menu_item_by_label(app.menus()[1], L"Choose another app") != nullptr &&
                        menu_item_by_label(app.menus()[1], L"Notepad") != nullptr;
            }
            if (st) {
                app.mouse_move(cx(st->rect), cy(st->rect));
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
            app.mouse_move(cx(st->rect), cy(st->rect));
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
            const MenuItem* more = menu_item_by_label(m, L"Show more options");
            multi_ok = open && open->bold && open->enabled && !ow && !edit &&
                       cpath && cpath->enabled && share && share->enabled && send && send->enabled &&
                       cut && cut->enabled && copy && copy->enabled && cs && cs->enabled &&
                       del && del->enabled && ren && !ren->enabled && prop && !prop->enabled &&
                       more && more->enabled;
        }
        r.check("multi_select_context_states", multi_ok);
        click_menu_label(app, L"Copy as path");
        r.check("copy_as_path_multi", fake.clipboard_text == docs + L"\\Notes.txt\r\n" + docs + L"\\Welcome.txt");
    }
    {
        // "Show more options" logs the classic shell IContextMenu request for the selection.
        click_item_by_name(app, L"Welcome.txt");
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        click_menu_label(app, L"Show more options");
        bool logged = false;
        for (const auto& op : fake.ops_log)
            if (op.rfind(L"shell_menu:" + docs + L"|" + docs + L"\\Welcome.txt@", 0) == 0)
                logged = true;
        r.check("show_more_options_selection", logged && app.menus().empty());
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
            const MenuItem* more = menu_item_by_label(m, L"Show more options");
            drive_ok = cut && !cut->enabled && copy && !copy->enabled && cs && !cs->enabled &&
                       del && !del->enabled && ren && !ren->enabled && prop && prop->enabled &&
                       more && more->enabled;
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
        click_rect(app, app.layout().dialog_delete);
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
            undo_ready = undo && undo->enabled && undo->shortcut == L"Ctrl+Z";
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
        r.check("background_undo_delete_disabled_after", undo_again && !undo_again->enabled);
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

    // DEV disables classic shell "Show more options" on both file and background menus.
    {
        fake.dev_flag = true;
        app.navigate(docs);
        click_item_by_name(app, L"Welcome.txt", false, false, true);
        const MenuItem* fm = app.menus().size() == 1
                                 ? menu_item_by_label(app.menus()[0], L"Show more options")
                                 : nullptr;
        const bool file_disabled = fm && !fm->enabled;
        app.key_down(VK_ESCAPE, false, false, false);
        app.navigate(pictures);
        const RECT vp = app.layout().content_viewport;
        click(app, vp.left + 40, vp.bottom - 30, false, false, true);
        const MenuItem* bm = app.menus().size() == 1
                                 ? menu_item_by_label(app.menus()[0], L"Show more options")
                                 : nullptr;
        const bool bg_disabled = bm && !bm->enabled;
        app.key_down(VK_ESCAPE, false, false, false);
        fake.dev_flag = false;
        r.check("dev_show_more_options_disabled", file_disabled && bg_disabled);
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
                app.mouse_move(cx(group->rect), cy(group->rect));
                if (app.menus().size() == 2 && app.menus()[1].kind == MenuKind::GroupSub) {
                    const RECT pr = app.menus()[0].rect;
                    const RECT sr = app.menus()[1].rect;
                    align_ok = sr.left == pr.right - 2 && sr.top == group->rect.top &&
                               sr.left >= 8 && sr.right <= 1200 - 8 && sr.bottom <= 760 - 8 &&
                               app.menus()[1].parent_row == 2;
                }
            }
            const MenuItem* sort = menu_item_by_label(app.menus()[0], L"Sort by");
            if (sort) {
                app.mouse_move(cx(sort->rect), cy(sort->rect));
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
                      (r.right - r.left) == 238 && (r.bottom - r.top) == 248;
        }
        r.check("context_flip_bottom_right", edge_ok);

        bool flip_ok = false;
        if (app.menus().size() == 1) {
            const MenuItem* group = menu_item_by_label(app.menus()[0], L"Group by");
            if (group) {
                app.mouse_move(cx(group->rect), cy(group->rect));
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
        const std::wstring hover3 = app.menus().empty() || app.menus()[0].items.size() < 3
                                        ? std::wstring()
                                        : app.menus()[0].items[2].label;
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
                app.mouse_move(cx(view->rect), cy(view->rect));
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
    r.check("native_flag_fake_confirm_model", !fake.platform_handles_delete_confirmation() &&
                                                  app.layout().dialog_rect.right == 0);

    // Recycle Bin delete confirmation model: Win11 title/message/item lines, Yes left of No.
    click_item_by_name(app, L"Welcome.txt");
    app.key_down(VK_DELETE, false, false, false);
    {
        const RECT dr = app.layout().dialog_rect;
        const bool open_ok = app.dialog_active() && app.dialog_title() == L"Delete File" &&
                             app.dialog_message() ==
                                 L"Are you sure you want to move this file to the Recycle Bin?" &&
                             app.dialog_name() == L"Welcome.txt" &&
                             app.dialog_type_line() == L"Item type: Text Document" &&
                             app.dialog_size_line().rfind(L"Size: ", 0) == 0 && app.dialog_focus() == 0 &&
                             (dr.right - dr.left) == 500 && (dr.bottom - dr.top) == 236 &&
                             app.layout().dialog_delete.right <= app.layout().dialog_cancel.left;
        r.check("confirm_file_text_layout", open_ok);
        app.key_down(VK_TAB, false, false, false);
        const bool focused_no = app.dialog_focus() == 1;
        app.key_down(VK_TAB, false, false, false);
        r.check("confirm_tab_focus_cycle", focused_no && app.dialog_focus() == 0);
        // Escape = No, close X = No.
        app.key_down(VK_ESCAPE, false, false, false);
        r.check("confirm_escape_cancels",
                !app.dialog_active() && has_in(docs, L"Welcome.txt") && !fake.can_undo_delete());
        app.key_down(VK_DELETE, false, false, false);
        click_rect(app, app.layout().dialog_close);
        r.check("confirm_close_x_cancels", !app.dialog_active() && has_in(docs, L"Welcome.txt"));
        // Enter = focused Yes (default) -> recycle delete.
        app.key_down(VK_DELETE, false, false, false);
        app.key_down(VK_RETURN, false, false, false);
        bool recycled = false;
        for (const auto& op : fake.ops_log)
            if (op.rfind(L"delete_recycle:", 0) == 0 && op.find(L"Welcome.txt") != std::wstring::npos)
                recycled = true;
        r.check("confirm_enter_yes_recycles",
                !app.dialog_active() && !has_in(docs, L"Welcome.txt") && recycled &&
                    app.notice().find(L"Recycle Bin") != std::wstring::npos && fake.can_undo_delete());
    }
    // Permanent delete wording + Enter; focal No + Enter cancels instead of deleting.
    click_item_by_name(app, L"Notes.txt");
    app.key_down(VK_DELETE, false, true, false);
    r.check("confirm_permanent_text",
            app.dialog_active() && app.dialog_title() == L"Delete File" &&
                app.dialog_message() == L"Are you sure you want to permanently delete this file?");
    app.key_down(VK_TAB, false, false, false);
    app.key_down(VK_RETURN, false, false, false);
    r.check("confirm_no_enter_cancels", !app.dialog_active() && has_in(docs, L"Notes.txt"));
    app.key_down(VK_DELETE, false, true, false);
    app.key_down(VK_RETURN, false, false, false);
    bool permanent = false;
    for (const auto& op : fake.ops_log)
        if (op.rfind(L"delete_permanent:", 0) == 0 && op.find(L"Notes.txt") != std::wstring::npos)
            permanent = true;
    r.check("confirm_enter_yes_permanent",
            !has_in(docs, L"Notes.txt") && permanent &&
                app.notice().find(L"Permanently") != std::wstring::npos);
    // Folder + multi-select wording.
    app.navigate(home);
    click_item_by_name(app, L"Projects");
    app.key_down(VK_DELETE, false, false, false);
    r.check("confirm_folder_text",
            app.dialog_active() && app.dialog_title() == L"Delete Folder" &&
                app.dialog_message() == L"Are you sure you want to move this folder to the Recycle Bin?" &&
                app.dialog_type_line() == L"Item type: File folder" && app.dialog_name() == L"Projects");
    click_rect(app, app.layout().dialog_cancel);
    r.check("confirm_folder_no_keeps", !app.dialog_active() && has_in(home, L"Projects"));
    app.navigate(docs);
    click_item_by_name(app, L"Project Plan.md");
    click_item_by_name(app, L"Readme.docx", true, false, false);
    app.key_down(VK_DELETE, false, false, false);
    r.check("confirm_multi_text",
            app.dialog_active() && app.dialog_title() == L"Delete Multiple Items" &&
                app.dialog_message() ==
                    L"Are you sure you want to move these 2 items to the Recycle Bin?" &&
                app.dialog_name() == L"2 items" && app.dialog_size_line().rfind(L"Total size: ", 0) == 0);
    click_rect(app, app.layout().dialog_cancel);

    // Native-delete seam (production IFileOperation path): no in-app dialog and no custom
    // question; delete_items is called directly; failures go to the native error dialog seam.
    fake.native_delete_confirmation = true;
    app.navigate(docs);
    click_item_by_name(app, L"Project Plan.md");
    app.key_down(VK_DELETE, false, false, false);
    r.check("native_delete_no_custom_dialog",
            !app.dialog_active() && !has_in(docs, L"Project Plan.md") && !app.notice_is_error() &&
                app.notice().find(L"Recycle Bin") != std::wstring::npos);
    click_item_by_name(app, L"Readme.docx");
    app.key_down(VK_DELETE, false, true, false);
    r.check("native_delete_permanent_no_dialog",
            !app.dialog_active() && !has_in(docs, L"Readme.docx") &&
                app.notice().find(L"Permanently deleted") != std::wstring::npos);
    fake.fail_delete = true;
    click_item_by_name(app, L"Budget.xlsx");
    app.key_down(VK_DELETE, false, false, false);
    fake.fail_delete = false;
    r.check("native_delete_failure_error_dialog",
            !app.dialog_active() && has_in(docs, L"Budget.xlsx") &&
                app.notice().find(L"Delete failed") != std::wstring::npos && !app.notice_is_error() &&
                has_error_dialog(fake, L"Delete failed|Access is denied"));
    fake.native_delete_confirmation = false;
    app.shutdown();
}

void flow_settings(FlowReport& r)
{
    AppFixture f;
    boot(f);
    tests::FakePlatform& fake = f.fake;
    ExplorerApp& app = *f.app;
    const std::wstring docs = L"C:\\Users\\Alex\\Documents";
    app.navigate(docs);

    // More > Settings opens the modal overlay and closes the menu.
    click_rect(app, app.layout().btn_more);
    click_menu_label(app, L"Settings");
    const bool opened = app.settings_active() && app.menus().empty() &&
                        app.layout().settings_rect.right > app.layout().settings_rect.left &&
                        app.layout().settings_card.bottom > app.layout().settings_card.top &&
                        app.layout().settings_update.right > app.layout().settings_update.left &&
                        app.layout().settings_link.right > app.layout().settings_link.left;
    r.check("more_settings_opens", opened && app.update_state() == UpdateUiState::Idle &&
                                       app.settings_focus() == 0 && app.settings_update_enabled() &&
                                       !app.settings_cancel_visible());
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
                                      fake.update_download_requests == 1 && app.settings_cancel_visible());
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
    app2.navigate(docs);
    app2.open_settings();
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
    r.check("settings_focus_cycle", f_a == 0 && f_b == 1 && f_c == 0);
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
    r.check("settings_dev_disabled", dev_app.settings_active() && !dev_app.settings_update_enabled() &&
                                         f3.fake.update_check_requests == 0 &&
                                         dev_app.update_state() == UpdateUiState::Idle &&
                                         dev_app.update_status().empty());
    dev_app.key_down(VK_ESCAPE, false, false, false);
    dev_app.shutdown();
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

void run_flow(const std::wstring& name, std::vector<FlowReport>& reports)
{
    FlowReport report;
    report.flow = "";
    if (name == L"nav") {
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
    } else if (name == L"delete") {
        report.flow = "delete";
        flow_delete(report);
    } else if (name == L"settings") {
        report.flow = "settings";
        flow_settings(report);
    } else if (name == L"lightlink") {
        report.flow = "lightlink";
        flow_lightlink(report);
    }
    reports.push_back(report);
}

int run_flows(const std::filesystem::path& out_dir, const std::wstring& selector)
{
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    std::vector<FlowReport> reports;
    const wchar_t* const kFlows[] = { L"nav",     L"menus",   L"tabs",     L"selection", L"marquee", L"icons",
                                      L"theme",   L"fileops", L"context",  L"delete",    L"settings", L"lightlink" };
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

void print_usage()
{
    std::printf("usage:\n"
                "  LightExplorerRender --render <out_dir> [screen|all]\n"
                "  LightExplorerRender --flows <out_dir> [flow|all]\n");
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
    if (mode != L"--render" && mode != L"--flows") {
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
    else
        rc = run_flows(out_dir, selector);
    text_shutdown();
    if (SUCCEEDED(com))
        CoUninitialize();
    return rc;
}
