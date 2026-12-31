#pragma once

#include <cstdint>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

struct IDWriteBitmapRenderTarget;

struct UiFont {
    std::wstring face;
    float pixel_size = 0.0f;
    int weight = 400;
};

bool text_init();
void text_shutdown();

// Builds a DPI-scaled DirectWrite font descriptor, falling back to Segoe UI
// when the preferred variable family is unavailable (Windows 10).
UiFont make_ui_font(int logical_px, int weight, const wchar_t* preferred_face, int dpi);

// Icon font: Segoe Fluent Icons (Windows 11), then Segoe MDL2 Assets (Windows 10).
UiFont make_icon_font(int logical_px, int dpi);

// Embedded terminal font: Windows 11 Cascadia Mono (CascadiaMono.ttf, then Cascadia Code,
// then Consolas), detected in %WINDIR%\Fonts and %LOCALAPPDATA%\Microsoft\Windows\Fonts.
UiFont make_terminal_font(int logical_px, int weight, int dpi);

IDWriteBitmapRenderTarget* text_create_render_target(HDC reference_dc, int width, int height);
void text_release_render_target(IDWriteBitmapRenderTarget* target);

// Draws a single-line string. DT_END_ELLIPSIS trims long text with an ellipsis;
// DT_LEFT / DT_CENTER / DT_RIGHT pick horizontal alignment, vertical is centered.
void text_draw(IDWriteBitmapRenderTarget* target, HDC canvas_dc, int canvas_width,
               int canvas_height, uint32_t* canvas_pixels, int canvas_stride,
               const UiFont& font, const std::wstring& value, const RECT& rect, UINT format,
               COLORREF color, int clip_l = 0, int clip_t = 0, int clip_r = -1, int clip_b = -1);
SIZE text_measure(const UiFont& font, const std::wstring& value);

// Word-wraps `text` to `max_width` using the same measurement as Canvas::text_size, so layout
// and paint can share the exact line count (no Canvas needed in layout).
std::vector<std::wstring> text_wrap_measure(const UiFont& font, const std::wstring& text,
                                            int max_width, int max_lines);
