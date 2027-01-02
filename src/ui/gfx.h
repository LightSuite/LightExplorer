#pragma once

#include <cstdint>
#include <string>

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "text.h"

// Off-screen 32-bit DIB surface with direct pixel access for anti-aliased
// rounded shapes and DirectWrite text. All drawing calls take pixel coordinates.
class Canvas {
public:
    Canvas() = default;
    ~Canvas();
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    // width/height describe the off-screen surface; origin_x/origin_y let a
    // small surface cover a dirty sub-rect of the client while all draw calls
    // keep using absolute client coordinates (they are clipped to the surface).
    // `clear = false` skips the initial background fill when the caller paints every pixel
    // (full-window host frame where ExplorerApp::paint fills the base itself).
    bool begin(HDC target, int width, int height, COLORREF background, int dpi,
               int origin_x = 0, int origin_y = 0, bool clear = true);
    void end(int x, int y);
    void discard();

    // Releases the calling thread's cached off-screen surface. Call before
    // DirectWrite shutdown (text_shutdown does this) so no render target
    // outlives the factory.
    static void release_thread_cache();

    int s(int logical) const { return MulDiv(logical, dpi_, 96); }
    int dpi() const { return dpi_; }
    int width() const { return w_; }
    int height() const { return h_; }
    int origin_x() const { return ox_; }
    int origin_y() const { return oy_; }
    // True when the client-coordinate rect intersects this (possibly dirty-rect) surface.
    bool intersects(int l, int t, int r, int b) const
    {
        return pixels_ && l < ox_ + w_ && r > ox_ && t < oy_ + h_ && b > oy_;
    }
    HDC dc() const { return dc_; }
    // Direct read access to the surface pixels (0xAARRGGBB layout, row stride in pixels)
    // for supersampled vector/icon rendering and high-quality downsampling.
    const uint32_t* pixels() const { return pixels_; }
    int stride() const { return stride_; }
    void sync_gdi() { GdiFlush(); }
    // Rectangular pixel clip in client coordinates (intersected with the surface). Applies to
    // every primitive including text; clear_clip() restores the full surface.
    void set_clip(int l, int t, int r, int b);
    void clear_clip();

    void fill_rect(int l, int t, int r, int b, COLORREF color);
    // Source-over fill of a solid colour with 0..255 alpha (marquee band, overlays).
    void fill_rect_alpha(int l, int t, int r, int b, COLORREF color, int alpha);
    void round_fill(int l, int t, int r, int b, int radius, COLORREF color);
    // Rounded rect with selectable corners (top/bottom command-bar caps inside a menu panel).
    void round_fill_corners(int l, int t, int r, int b, int radius, COLORREF color,
                            bool round_tl, bool round_tr, bool round_br, bool round_bl);
    // Solid fill clipped only by a rounded top-right outer window corner (caption hover).
    void fill_rect_top_right_rounded(int l, int t, int r, int b, int radius, COLORREF color);
    // Anti-aliased rounded rect filled with a vertical gradient (top -> bottom).
    void round_fill_vertical(int l, int t, int r, int b, int radius, COLORREF top, COLORREF bottom);
    void boxed(int l, int t, int r, int b, int radius, COLORREF fill, COLORREF edge);
    void fill_circle(int cx, int cy, int radius, COLORREF color);
    // Anti-aliased solid disc with sub-pixel center/radius (command-bar dots, bullets).
    void fill_disc(double cx, double cy, double radius, COLORREF color);
    // Anti-aliased capsule stroke between two points (thickness in pixels).
    void line(int x0, int y0, int x1, int y1, int thickness, COLORREF color);
    // Anti-aliased annulus outline (radius = outer radius, thickness in pixels).
    void circle_ring(int cx, int cy, int radius, int thickness, COLORREF color);
    // Rounded outline: outer rounded rect in edge, inner in fill.
    void ring(int l, int t, int r, int b, int radius, int thickness, COLORREF edge,
              COLORREF fill);

    void text(const UiFont& font, const std::wstring& value, RECT rect, UINT format,
              COLORREF color);
    // Blends a premultiplied BGRA image (source-over) at client coordinates.
    // Used for icons so their alpha edges never pick up a dark fringe.
    void blend_premul(int l, int t, int w, int h, const uint32_t* bgra_premul, int src_stride_bytes);
    // Same as blend_premul with anti-aliased rounded corners (thumbnails).
    void blend_premul_rounded(int l, int t, int w, int h, const uint32_t* bgra_premul,
                              int src_stride_bytes, int radius);
    // Menu animation layer: copies the destination backdrop under the destination rect into
    // this canvas's local pixels (sampled from dst when scaled), so uncovered pixels match
    // the underlying window during the fade.
    void capture_backdrop(const Canvas& dst, int dst_l, int dst_t, int dst_w, int dst_h);
    // Composites this canvas's whole surface over dst at the destination rect with bilinear
    // scaling and constant alpha (0..255). Used for Win11-style popup fade/slide frames.
    void blend_over(Canvas& dst, int dst_l, int dst_t, int dst_w, int dst_h, int alpha) const;
    SIZE text_size(const UiFont& font, const std::wstring& value);

private:
    void cleanup();

    HDC target_ = nullptr;
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ old_bitmap_ = nullptr;
    uint32_t* pixels_ = nullptr;
    IDWriteBitmapRenderTarget* text_target_ = nullptr;
    int w_ = 0;
    int h_ = 0;
    int stride_ = 0;
    int ox_ = 0;
    int oy_ = 0;
    int dpi_ = 96;
    // Surface-local clip bounds [clip_l_, clip_r_) x [clip_t_, clip_b_).
    int clip_l_ = 0;
    int clip_t_ = 0;
    int clip_r_ = 0;
    int clip_b_ = 0;
    bool using_cache_ = false;
    bool owns_surface_ = false;
};
