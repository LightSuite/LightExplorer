#include <initguid.h>

#include "theme.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>

#include <dwmapi.h>
#include <objbase.h>
#include <wincodec.h>

#include "core/diag_log.h"

namespace {

bool dwm_set(HWND hwnd, DWORD attribute, DWORD value)
{
    using SetAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    static SetAttributeFn fn = []() -> SetAttributeFn {
        HMODULE module = LoadLibraryW(L"dwmapi.dll");
        if (!module)
            return nullptr;
        return reinterpret_cast<SetAttributeFn>(
            reinterpret_cast<void*>(GetProcAddress(module, "DwmSetWindowAttribute")));
    }();
    return fn && fn(hwnd, attribute, &value, sizeof(value)) == 0;
}

bool system_uses_light_theme()
{
    DWORD light = 1;
    DWORD size = sizeof(light);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) != ERROR_SUCCESS)
        return true;
    return light != 0;
}

double color_luminance(COLORREF c)
{
    return (0.299 * GetRValue(c) + 0.587 * GetGValue(c) + 0.114 * GetBValue(c)) / 255.0;
}

bool usable_accent(COLORREF c)
{
    // Reject empty/black or nearly white values that come from disabled personalization.
    const double lum = color_luminance(c);
    return lum > 0.04 && lum < 0.97;
}

// Reads a 0xAABBGGRR DWORD (DWM/Explorer accent storage) into COLORREF.
bool read_abgr_dword(HKEY root, const wchar_t* subkey, const wchar_t* name, COLORREF& out)
{
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (RegGetValueW(root, subkey, name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
        return false;
    const COLORREF c = RGB(value & 0xFF, (value >> 8) & 0xFF, (value >> 16) & 0xFF);
    if (!usable_accent(c))
        return false;
    out = c;
    return true;
}

template <typename T>
void release_com(T*& ptr)
{
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

// Averages the wallpaper into three horizontal columns (left/center/right thirds) so the title
// band can echo the desktop tint like Win11 Mica. Decodes a tiny 3x1 preview only.
bool sample_wallpaper_columns(const wchar_t* path, TitleTint& out)
{
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* converter = nullptr;
    bool ok = false;
    do {
        if (!path || !path[0])
            break;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_IWICImagingFactory, reinterpret_cast<void**>(&factory))) ||
            !factory)
            break;
        if (FAILED(factory->CreateDecoderFromFilename(path, nullptr, GENERIC_READ,
                                                      WICDecodeMetadataCacheOnDemand, &decoder)) ||
            !decoder)
            break;
        if (FAILED(decoder->GetFrame(0, &frame)) || !frame)
            break;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) || !scaler)
            break;
        if (FAILED(scaler->Initialize(frame, 3, 1, WICBitmapInterpolationModeFant)))
            break;
        if (FAILED(factory->CreateFormatConverter(&converter)) || !converter)
            break;
        if (FAILED(converter->Initialize(scaler, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                                         0.0, WICBitmapPaletteTypeCustom)))
            break;
        unsigned char px[12]{};
        if (FAILED(converter->CopyPixels(nullptr, 12, sizeof(px), px)))
            break;
        COLORREF cols[3]{};
        bool have[3]{};
        int valid = 0;
        for (int i = 0; i < 3; ++i) {
            const unsigned char* p = px + i * 4;
            const unsigned a = p[3];
            if (a == 0)
                continue;
            const double inv = 255.0 / a;
            cols[i] = RGB(std::min(255, static_cast<int>(p[2] * inv + 0.5)),
                          std::min(255, static_cast<int>(p[1] * inv + 0.5)),
                          std::min(255, static_cast<int>(p[0] * inv + 0.5)));
            have[i] = true;
            ++valid;
        }
        if (valid == 0)
            break;
        COLORREF fallback = 0;
        int r = 0, g = 0, b = 0;
        for (int i = 0; i < 3; ++i) {
            if (!have[i])
                continue;
            r += GetRValue(cols[i]);
            g += GetGValue(cols[i]);
            b += GetBValue(cols[i]);
        }
        fallback = RGB(r / valid, g / valid, b / valid);
        out.left = have[0] ? cols[0] : fallback;
        out.mid = have[1] ? cols[1] : fallback;
        out.right = have[2] ? cols[2] : fallback;
        out.valid = true;
        ok = true;
    } while (false);
    release_com(converter);
    release_com(scaler);
    release_com(frame);
    release_com(decoder);
    release_com(factory);
    return ok;
}

void sample_colorization_fallback(TitleTint& out)
{
    DWORD color = 0;
    BOOL opaque = FALSE;
    if (SUCCEEDED(DwmGetColorizationColor(&color, &opaque))) {
        const COLORREF c = RGB((color >> 16) & 0xFF, (color >> 8) & 0xFF, color & 0xFF);
        if (color_luminance(c) > 0.02 && color_luminance(c) < 0.97) {
            out.left = out.mid = out.right = c;
            out.valid = true;
        }
    }
}

// Shared in-process cache. The full wallpaper sample is expensive (WIC decodes the full
// wallpaper on cold disk, tens of ms) and runs off the UI thread; the quick path never
// touches the wallpaper file so window creation stays unblocked.
struct TitleTintCache {
    std::mutex mutex;
    TitleTint cached;
    bool sampled = false;
};

TitleTintCache& title_tint_cache()
{
    static TitleTintCache cache;
    return cache;
}

}  // namespace

TitleTint system_title_tint(bool refresh)
{
    TitleTintCache& cache = title_tint_cache();
    {
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (cache.sampled && !refresh)
            return cache.cached;
    }
    const uint64_t tint_t0 = GetTickCount64();
    TitleTint sampled;
    bool got = false;
    // Current desktop picture (SPI), then the shell's transcoded copy as a fallback for
    // slideshows/dynamic themes that do not expose a plain file path.
    wchar_t path[2048]{};
    if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, 2048, path, 0) && path[0] &&
        GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
        got = sample_wallpaper_columns(path, sampled);
    if (!got) {
        wchar_t appdata[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH)) {
            const std::wstring transcoded =
                std::wstring(appdata) + L"\\Microsoft\\Windows\\Themes\\TranscodedWallpaper";
            if (GetFileAttributesW(transcoded.c_str()) != INVALID_FILE_ATTRIBUTES)
                got = sample_wallpaper_columns(transcoded.c_str(), sampled);
        }
    }
    // Solid-color desktops / unreadable wallpaper: use the live DWM colorization color.
    if (!got)
        sample_colorization_fallback(sampled);
    if (core::diag::enabled())
        DIAG_INFO("theme", "tint_sample", L"ms=%llu got=%d",
                  static_cast<unsigned long long>(GetTickCount64() - tint_t0), got ? 1 : 0);
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.cached = sampled;
    cache.sampled = true;
    return sampled;
}

TitleTint system_title_tint_quick()
{
    TitleTintCache& cache = title_tint_cache();
    {
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (cache.sampled)
            return cache.cached;
    }
    // First frame before the async wallpaper sample completes: cheap live DWM colorization
    // (no wallpaper file decode) so startup never blocks on WIC/disk.
    TitleTint fallback;
    sample_colorization_fallback(fallback);
    return fallback;
}

COLORREF system_accent_color()
{
    COLORREF accent = 0;
    // Per-user Windows accent color (Windows 10/11), stored as 0xAABBGGRR.
    if (read_abgr_dword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", accent))
        return accent;
    if (read_abgr_dword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
                        L"AccentColorMenu", accent))
        return accent;
    // DWM colorization color (0xAARRGGBB) follows the accent/theme colorization.
    DWORD color = 0;
    BOOL opaque = FALSE;
    if (SUCCEEDED(DwmGetColorizationColor(&color, &opaque))) {
        const COLORREF c = RGB((color >> 16) & 0xFF, (color >> 8) & 0xFF, color & 0xFF);
        if (usable_accent(c))
            return c;
    }
    // Classic system highlight as a last-resort runtime value.
    const COLORREF highlight = GetSysColor(COLOR_HIGHLIGHT);
    if (usable_accent(highlight))
        return highlight;
    // Windows 11 default accent.
    return RGB(0, 120, 215);
}

Theme make_theme(bool dark, COLORREF system_accent, const TitleTint& wallpaper_tint)
{
    Theme t;
    t.dark = dark;
    const COLORREF white = RGB(255, 255, 255);
    const COLORREF black = RGB(0, 0, 0);
    auto lighten = [&](COLORREF c, double amount) { return blend_color(c, white, amount); };
    auto darken = [&](COLORREF c, double amount) { return blend_color(c, black, amount); };

    if (dark) {
        // Resolve a readable dark-theme accent (Win11 tints very dark accents toward white).
        COLORREF accent = system_accent;
        if (color_luminance(accent) < 0.38)
            accent = lighten(accent, 0.28);
        if (color_luminance(accent) > 0.82)
            accent = darken(accent, 0.12);

        const COLORREF base = RGB(32, 32, 32);
        t.base = base;
        t.content = base;
        t.card = base;
        t.edit_bg = RGB(28, 28, 28);

        // Dark Mica-like title gradient and navigation row, tinted by system accent; when a
        // desktop wallpaper/system colorization tint is available the title band takes a
        // darkened version of it (active tab/nav chrome stays neutral).
        const COLORREF title_dark_left = blend_color(RGB(32, 33, 35), system_accent, 0.14);
        const COLORREF title_dark_mid = blend_color(RGB(38, 39, 41), system_accent, 0.07);
        t.title_left = title_dark_left;
        t.title_mid = title_dark_mid;
        t.title_right = title_dark_left;
        t.title_edge = blend_color(RGB(58, 60, 63), system_accent, 0.10);
        if (wallpaper_tint.valid) {
            t.title_left = blend_color(title_dark_left, wallpaper_tint.left, 0.20);
            t.title_mid = blend_color(title_dark_mid, wallpaper_tint.mid, 0.13);
            t.title_right = blend_color(title_dark_left, wallpaper_tint.right, 0.20);
            t.title_edge = blend_color(t.title_edge, wallpaper_tint.left, 0.08);
        }
        t.chrome = blend_color(RGB(40, 40, 40), system_accent, 0.015);
        t.nav_row_divider = blend_color(RGB(58, 58, 58), system_accent, 0.015);
        t.command_bar = blend_color(RGB(44, 44, 44), system_accent, 0.012);
        t.status_bg = t.command_bar;
        t.card_hover = blend_color(RGB(48, 50, 53), system_accent, 0.08);
        t.card_border = blend_color(RGB(58, 60, 63), system_accent, 0.08);

        t.control = blend_color(RGB(46, 48, 51), system_accent, 0.07);
        t.control_border = blend_color(RGB(60, 62, 65), system_accent, 0.08);
        t.control_border_bottom = blend_color(RGB(66, 68, 71), system_accent, 0.08);
        t.control_focus_border = accent;
        t.field_fill = blend_color(RGB(48, 48, 48), system_accent, 0.015);
        t.field_border = blend_color(RGB(72, 72, 72), system_accent, 0.02);
        t.field_focus_fill = blend_color(RGB(36, 36, 36), system_accent, 0.01);
        t.field_underline = accent;
        t.edit_selection = blend_color(system_accent, RGB(20, 20, 20), 0.35);
        t.edit_selection_text = white;

        t.text = RGB(255, 255, 255);
        t.text_secondary = RGB(196, 196, 196);
        t.text_tertiary = RGB(170, 170, 170);
        t.text_disabled = RGB(118, 118, 118);
        t.title_text_active = RGB(245, 245, 245);
        t.title_text_inactive = RGB(200, 200, 200);
        t.breadcrumb_text = RGB(240, 240, 240);
        t.breadcrumb_chevron = RGB(190, 190, 190);
        t.search_placeholder = RGB(168, 168, 168);
        t.status_text = RGB(220, 220, 220);
        t.item_text = RGB(248, 248, 248);
        t.item_sub = RGB(174, 174, 174);
        t.cmd_text = RGB(235, 235, 235);
        t.cmd_icon = RGB(212, 212, 212);
        t.cmd_disabled_icon = RGB(112, 112, 112);
        t.nav_text = RGB(248, 248, 248);
        t.nav_pin = RGB(150, 156, 160);
        t.nav_chevron = RGB(160, 160, 160);

        t.accent = accent;
        t.accent_pressed = blend_color(accent, black, 0.15);
        t.on_accent = color_luminance(accent) > 0.62 ? RGB(16, 16, 16) : white;
        t.hover = blend_color(RGB(54, 56, 59), system_accent, 0.08);
        t.pressed = blend_color(RGB(66, 68, 72), system_accent, 0.08);
        t.hover_strong = blend_color(RGB(48, 50, 53), system_accent, 0.06);
        t.cmd_hover = blend_color(RGB(55, 57, 60), system_accent, 0.10);
        t.cmd_sep = blend_color(RGB(64, 66, 69), system_accent, 0.08);
        t.cmd_divider = blend_color(RGB(52, 54, 56), system_accent, 0.06);
        t.focus_border = white;
        t.marquee = accent;
        t.sel_fill = blend_color(base, system_accent, 0.38);
        t.selected_bg = t.sel_fill;
        t.selected_border = accent;
        t.sel_border_single = white;
        t.sel_border_multi = accent;
        t.sel_inactive_fill = RGB(52, 52, 52);
        t.sel_inactive_border = RGB(92, 92, 92);
        // Sidebar selection: subtle neutral gray fill + neutral hairline border (no accent tint).
        t.nav_selected = RGB(58, 58, 58);
        t.nav_selected_border = RGB(92, 92, 92);
        t.nav_sel_fill = t.nav_selected;
        t.nav_sel_border = t.nav_selected_border;
        t.tab_hover = blend_color(RGB(47, 49, 52), system_accent, 0.08);
        t.tab_divider = RGB(70, 73, 76);

        // Dark popup panel: native Win11 dark menu surface (~#2C2C2C), flat fill, 1 px subtle
        // border (~#3A3A3A) derived from text blend, quiet shadow halo.
        t.menu_text = RGB(242, 242, 242);
        t.menu_bg = blend_color(RGB(44, 44, 44), system_accent, 0.015);
        t.menu_bg_top = t.menu_bg;
        t.menu_bg_bottom = t.menu_bg;
        t.menu_border = blend_color(blend_color(t.menu_bg, t.menu_text, 0.05), system_accent, 0.01);
        t.menu_border_bottom = t.menu_border;
        t.menu_hover = blend_color(RGB(62, 64, 67), system_accent, 0.12);
        t.menu_hover_classic = RGB(60, 60, 60);
        t.menu_sep = blend_color(t.menu_bg, t.menu_text, 0.085);
        t.menu_bullet = RGB(214, 214, 214);
        t.menu_check = RGB(214, 214, 214);
        t.menu_chevron = blend_color(t.menu_text, t.menu_bg, 0.36);
        t.menu_disabled = RGB(124, 124, 124);
        t.menu_shortcut = RGB(160, 160, 160);
        t.menu_classic_bg = RGB(43, 43, 43);
        t.menu_classic_border = RGB(58, 58, 58);
        t.menu_classic_sep = RGB(58, 58, 58);
        t.menu_classic_text = RGB(242, 242, 242);
        t.menu_classic_hover = RGB(62, 62, 62);
        t.menu_modern_bg = RGB(44, 44, 44);
        t.menu_modern_border = RGB(58, 58, 58);
        t.menu_modern_sep = RGB(58, 58, 58);
        t.menu_modern_text = RGB(242, 242, 242);
        t.menu_modern_shortcut = RGB(160, 160, 160);
        t.menu_modern_hover = RGB(58, 58, 58);
        t.menu_modern_bar_bg = RGB(39, 39, 39);
        t.menu_modern_bar_divider = RGB(58, 58, 58);
        t.menu_shadow_ink = RGB(0, 0, 0);
        t.menu_shadow_far = RGB(20, 20, 22);
        t.menu_shadow_outer = RGB(24, 24, 26);
        t.menu_shadow_inner = RGB(32, 33, 35);
        t.dialog_bg = blend_color(RGB(44, 45, 47), system_accent, 0.04);
        t.dialog_border = blend_color(RGB(70, 72, 75), system_accent, 0.08);

        t.separator = blend_color(RGB(56, 58, 60), system_accent, 0.06);
        t.column_separator = blend_color(t.content, t.text, 0.16);
        t.column_separator_hot = blend_color(t.content, accent, 0.65);
        t.column_drag_fill = blend_color(t.content, accent, 0.35);
        t.column_drag_border = blend_color(t.content, accent, 0.55);
        t.column_insert = accent;
        t.pane_divider = t.separator;
        t.nav_divider = t.separator;
        t.nav_section_sep = blend_color(RGB(68, 70, 73), system_accent, 0.08);
        t.scrollbar = RGB(112, 112, 112);
        t.scrollbar_hover = RGB(152, 152, 152);
        t.drive_track = blend_color(RGB(70, 72, 74), system_accent, 0.06);
        t.drive_fill = accent;
        t.drive_fill_low = blend_color(accent, RGB(255, 118, 100), 0.35);
        t.drive_bar_used = accent;
        t.drive_bar_free = t.drive_track;
        t.drive_bar_outline = blend_color(RGB(96, 98, 102), system_accent, 0.08);
        t.drive_led = RGB(98, 197, 98);
        t.windows_badge = accent;
        t.nav_disabled = RGB(100, 102, 104);
        t.drive_title = RGB(245, 245, 245);
        t.drive_free = RGB(174, 174, 174);
        t.group_header = lighten(accent, 0.35);
        t.caption_hover = blend_color(RGB(58, 58, 58), system_accent, 0.02);
        t.caption_pressed = blend_color(RGB(74, 74, 74), system_accent, 0.02);
        t.caption_close_hover = RGB(196, 43, 28);
        t.caption_close_pressed = RGB(170, 34, 22);
        t.caption_close_glyph = white;
        t.cat_system = RGB(111, 149, 209);
        t.cat_games = RGB(155, 132, 224);
        t.cat_images = RGB(224, 139, 102);
        t.cat_music = RGB(201, 130, 201);
        t.cat_videos = RGB(224, 115, 141);
        t.cat_documents = RGB(102, 179, 139);
        t.cat_archives = RGB(217, 183, 90);
        t.cat_diskimages = RGB(127, 174, 219);
        t.cat_development = RGB(76, 184, 170);
        t.cat_design = RGB(196, 130, 74);
        t.cat_other = RGB(138, 144, 150);
        return t;
    }

    // Light theme: crisp white content with near-white Mica-style tinted chrome and menus.
    COLORREF accent = system_accent;
    if (color_luminance(accent) > 0.82)
        accent = darken(accent, 0.18);
    if (color_luminance(accent) < 0.14)
        accent = lighten(accent, 0.15);

    t.base = white;
    t.content = white;
    t.card = white;
    t.edit_bg = white;

    const double tint = 0.06;
    const COLORREF title_light_left = blend_color(RGB(242, 244, 246), system_accent, 0.07);
    const COLORREF title_light_mid = blend_color(RGB(250, 250, 251), system_accent, 0.03);
    t.title_left = title_light_left;
    t.title_mid = title_light_mid;
    t.title_right = title_light_left;
    t.title_edge = blend_color(RGB(226, 229, 233), system_accent, 0.08);
    if (wallpaper_tint.valid) {
        // Light Mica: wallpaper samples washed near-white across the title band.
        t.title_left = blend_color(title_light_left, wallpaper_tint.left, 0.26);
        t.title_mid = blend_color(title_light_mid, wallpaper_tint.mid, 0.18);
        t.title_right = blend_color(title_light_left, wallpaper_tint.right, 0.26);
        t.title_edge = blend_color(t.title_edge, wallpaper_tint.left, 0.10);
    }
    t.chrome = blend_color(RGB(244, 244, 244), system_accent, 0.012);
    t.nav_row_divider = blend_color(RGB(226, 226, 226), system_accent, 0.01);
    t.command_bar = blend_color(RGB(250, 250, 250), system_accent, 0.004);
    t.status_bg = t.command_bar;
    t.card_hover = blend_color(RGB(245, 245, 246), system_accent, tint - 0.01);
    t.card_border = blend_color(RGB(229, 230, 232), system_accent, 0.06);

    t.control = blend_color(RGB(240, 241, 243), system_accent, 0.05);
    t.control_border = blend_color(RGB(222, 224, 227), system_accent, 0.08);
    t.control_border_bottom = t.control_border;
    t.control_focus_border = darken(accent, 0.18);
    t.field_fill = white;
    t.field_border = blend_color(RGB(220, 220, 220), system_accent, 0.02);
    t.field_focus_fill = white;
    t.field_underline = darken(accent, 0.12);
    t.edit_selection = blend_color(accent, white, 0.15);
    t.edit_selection_text = white;

    t.text = RGB(13, 13, 13);
    t.text_secondary = RGB(96, 96, 96);
    t.text_tertiary = RGB(92, 93, 93);
    t.text_disabled = RGB(143, 143, 143);
    t.title_text_active = RGB(26, 26, 26);
    t.title_text_inactive = RGB(58, 58, 60);
    t.breadcrumb_text = RGB(32, 32, 32);
    t.breadcrumb_chevron = RGB(62, 62, 64);
    t.search_placeholder = RGB(92, 93, 93);
    t.status_text = RGB(34, 34, 34);
    t.item_text = RGB(13, 13, 13);
    t.item_sub = RGB(100, 100, 100);
    t.cmd_text = RGB(34, 34, 34);
    t.cmd_icon = RGB(70, 70, 72);
    t.cmd_disabled_icon = RGB(172, 172, 172);
    t.nav_text = RGB(13, 13, 13);
    t.nav_pin = RGB(127, 134, 138);
    t.nav_chevron = RGB(109, 109, 109);

    t.accent = accent;
    t.accent_pressed = darken(accent, 0.12);
    t.on_accent = color_luminance(accent) > 0.62 ? RGB(16, 16, 16) : white;
    t.hover = blend_color(RGB(238, 239, 241), system_accent, 0.08);
    t.pressed = blend_color(RGB(224, 226, 229), system_accent, 0.10);
    t.hover_strong = blend_color(RGB(246, 246, 247), system_accent, 0.06);
    t.cmd_hover = blend_color(RGB(232, 234, 237), system_accent, 0.07);
    t.cmd_sep = blend_color(RGB(222, 224, 227), system_accent, 0.06);
    t.cmd_divider = blend_color(RGB(226, 228, 231), system_accent, 0.06);
    t.tab_hover = blend_color(RGB(236, 238, 240), system_accent, 0.07);
    t.tab_divider = t.title_edge;
    t.focus_border = RGB(26, 26, 26);
    t.marquee = accent;

    // Active selection: soft accent-tinted fill with a stronger accent border.
    t.sel_fill = blend_color(white, system_accent, 0.22);
    t.selected_bg = t.sel_fill;
    t.sel_border_single = blend_color(white, system_accent, 0.55);
    t.sel_border_multi = t.sel_border_single;
    t.selected_border = t.sel_border_multi;
    t.sel_inactive_fill = RGB(230, 230, 230);
    t.sel_inactive_border = RGB(191, 191, 191);
    // Sidebar selection: light neutral gray fill + neutral hairline border (Explorer capture).
    t.nav_selected = RGB(217, 217, 217);
    t.nav_selected_border = RGB(148, 148, 148);
    t.nav_sel_fill = t.nav_selected;
    t.nav_sel_border = t.nav_selected_border;

    // Native Win11 light popup: near-white flat surface (~#FAFAFA), 1 px hairline border
    // (~#E4E4E4) derived from the text blend, soft subtle elevation shadow, accent-tinted hover.
    t.menu_text = RGB(26, 26, 26);
    t.menu_bg = blend_color(RGB(250, 250, 250), system_accent, 0.01);
    t.menu_bg_top = t.menu_bg;
    t.menu_bg_bottom = t.menu_bg;
    t.menu_border = blend_color(blend_color(t.menu_bg, t.menu_text, 0.06), system_accent, 0.01);
    t.menu_border_bottom = t.menu_border;
    t.menu_hover = blend_color(RGB(240, 240, 240), system_accent, 0.10);
    t.menu_hover_classic = RGB(240, 240, 240);
    t.menu_sep = blend_color(t.menu_bg, t.menu_text, 0.085);
    t.menu_bullet = RGB(58, 58, 58);
    t.menu_check = RGB(58, 58, 58);
    t.menu_chevron = blend_color(t.menu_text, t.menu_bg, 0.30);
    t.menu_disabled = RGB(160, 160, 160);
    t.menu_shortcut = RGB(96, 96, 96);
    // Reference captures (Win11 light): classic #F9F9F9/#E5E5E5/6px; modern acrylic #FCFCFC,
    // rgba(0,0,0,.06) border, #EDEDED separators, #1A1A1A text, #605E5E shortcuts, #F6F6F6 bar.
    t.menu_classic_bg = RGB(249, 249, 249);
    t.menu_classic_border = RGB(229, 229, 229);
    t.menu_classic_sep = RGB(229, 229, 229);
    t.menu_classic_text = RGB(0, 0, 0);
    t.menu_classic_hover = RGB(229, 229, 229);
    t.menu_modern_bg = RGB(252, 252, 252);
    t.menu_modern_border = RGB(237, 237, 237);
    t.menu_modern_sep = RGB(237, 237, 237);
    t.menu_modern_text = RGB(26, 26, 26);
    t.menu_modern_shortcut = RGB(96, 94, 94);
    t.menu_modern_hover = RGB(242, 242, 242);
    t.menu_modern_bar_bg = RGB(246, 246, 246);
    t.menu_modern_bar_divider = RGB(232, 232, 232);
    t.menu_shadow_ink = RGB(0, 0, 0);
    t.menu_shadow_far = blend_color(blend_color(white, t.menu_text, 0.035), system_accent, 0.03);
    t.menu_shadow_outer = blend_color(blend_color(white, t.menu_text, 0.07), system_accent, 0.03);
    t.menu_shadow_inner = blend_color(blend_color(white, t.menu_text, 0.115), system_accent, 0.03);
    t.dialog_bg = blend_color(RGB(249, 250, 251), system_accent, 0.03);
    t.dialog_border = blend_color(RGB(222, 224, 227), system_accent, 0.08);

    t.separator = blend_color(RGB(229, 230, 232), system_accent, 0.05);
    t.column_separator = blend_color(t.content, t.text_secondary, 0.22);
    t.column_separator_hot = blend_color(t.content, accent, 0.55);
    t.column_drag_fill = blend_color(t.content, accent, 0.20);
    t.column_drag_border = blend_color(t.content, accent, 0.45);
    t.column_insert = accent;
    t.pane_divider = t.separator;
    t.nav_divider = t.separator;
    t.nav_section_sep = blend_color(RGB(229, 230, 232), system_accent, 0.08);
    t.scrollbar = RGB(194, 194, 194);
    t.scrollbar_hover = RGB(138, 138, 138);
    t.drive_track = RGB(214, 216, 219);
    t.drive_fill = darken(accent, 0.12);
    t.drive_fill_low = blend_color(accent, RGB(196, 43, 28), 0.20);
    t.drive_bar_used = t.drive_fill;
    t.drive_bar_free = t.drive_track;
    t.drive_bar_outline = blend_color(RGB(170, 172, 176), system_accent, 0.06);
    t.drive_led = RGB(98, 197, 98);
    t.windows_badge = darken(accent, 0.15);
    t.nav_disabled = RGB(141, 143, 144);
    t.drive_title = t.text;
    t.drive_free = t.item_sub;
    t.group_header = darken(accent, 0.22);
    t.caption_hover = blend_color(RGB(227, 227, 227), system_accent, 0.012);
    t.caption_pressed = blend_color(RGB(209, 209, 209), system_accent, 0.012);
    t.caption_close_hover = RGB(196, 43, 28);
    t.caption_close_pressed = RGB(170, 34, 22);
    t.caption_close_glyph = white;
    t.cat_system = RGB(74, 111, 165);
    t.cat_games = RGB(123, 97, 201);
    t.cat_images = RGB(217, 115, 78);
    t.cat_music = RGB(176, 91, 176);
    t.cat_videos = RGB(201, 79, 109);
    t.cat_documents = RGB(63, 143, 107);
    t.cat_archives = RGB(201, 162, 63);
    t.cat_diskimages = RGB(94, 143, 191);
    t.cat_development = RGB(42, 157, 143);
    t.cat_design = RGB(181, 101, 29);
    t.cat_other = RGB(154, 160, 166);
    // Embedded terminal pane: dark console surface in both app themes so ANSI output stays
    // legible regardless of the file manager palette.
    t.terminal_bg = RGB(12, 12, 12);
    t.terminal_fg = RGB(204, 204, 204);
    t.terminal_cursor = RGB(245, 245, 245);
    t.terminal_header_bg = RGB(32, 32, 32);
    t.terminal_header_text = RGB(230, 230, 230);
    t.terminal_header_border = RGB(56, 56, 56);
    t.terminal_exited = RGB(150, 150, 150);
    t.terminal_scrollbar = RGB(96, 96, 96);
    static const COLORREF ansi[16] = {
        RGB(12, 12, 12),   RGB(197, 15, 31),  RGB(19, 161, 14),  RGB(193, 156, 0),
        RGB(0, 55, 218),   RGB(136, 23, 152), RGB(58, 150, 221), RGB(204, 204, 204),
        RGB(118, 118, 118), RGB(231, 72, 86), RGB(22, 198, 12),  RGB(249, 241, 165),
        RGB(59, 120, 255), RGB(180, 0, 158),  RGB(97, 214, 214), RGB(242, 242, 242),
    };
    for (int i = 0; i < 16; ++i)
        t.terminal_ansi[i] = ansi[i];
    return t;
}

Theme load_theme(int theme_mode, bool refresh_system)
{
    const bool dark = theme_mode == 2 ? true : theme_mode == 1 ? false : !system_uses_light_theme();
    return make_theme(dark, system_accent_color(), system_title_tint(refresh_system));
}

Theme load_theme_quick(int theme_mode)
{
    const bool dark = theme_mode == 2 ? true : theme_mode == 1 ? false : !system_uses_light_theme();
    return make_theme(dark, system_accent_color(), system_title_tint_quick());
}

void apply_window_theme(HWND hwnd, const Theme& theme)
{
    if (!hwnd)
        return;
    const DWORD dark = theme.dark ? 1u : 0u;
    // DWMWA_USE_IMMERSIVE_DARK_MODE (20; 19 on older Win10 builds).
    dwm_set(hwnd, 20, dark);
    dwm_set(hwnd, 19, dark);
    // DWMWA_WINDOW_CORNER_PREFERENCE (33): 2 = DWMWCP_ROUND.
    dwm_set(hwnd, 33, 2);
    // DWMWA_SYSTEMBACKDROP_TYPE (38): 4 = Mica Alt (tabbed window).
    dwm_set(hwnd, 38, 4);
    // DWMWA_BORDER_COLOR / CAPTION_COLOR / TEXT_COLOR (Win11).
    dwm_set(hwnd, 34, static_cast<DWORD>(theme.title_edge));
    dwm_set(hwnd, 35, static_cast<DWORD>(theme.title_mid));
    dwm_set(hwnd, 36, static_cast<DWORD>(theme.text));
}

bool apply_window_cloak(HWND hwnd, bool cloaked)
{
    if (!hwnd)
        return false;
    // DWMWA_CLOAK (13): DWM skips compositing while the first frame paints.
    return dwm_set(hwnd, 13, cloaked ? 1u : 0u);
}

COLORREF blend_color(COLORREF a, COLORREF b, double t)
{
    if (t < 0.0)
        t = 0.0;
    if (t > 1.0)
        t = 1.0;
    auto mix = [t](int x, int y) {
        return static_cast<int>(std::lround(x * (1.0 - t) + y * t));
    };
    return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)),
               mix(GetBValue(a), GetBValue(b)));
}
