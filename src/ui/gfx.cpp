#include "gfx.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace {

inline uint32_t pixel_value(COLORREF color)
{
    return (static_cast<uint32_t>(GetRValue(color)) << 16) |
           (static_cast<uint32_t>(GetGValue(color)) << 8) |
           static_cast<uint32_t>(GetBValue(color));
}

/* Per-radius corner coverage LUT (0..16 per pixel, indexed by pixel offset
   from the corner center in [-radius, radius)^2), ported from LightMusic.
   Radii above 64 fall back to direct supersampling. */
const std::vector<uint8_t>* corner_cover_lut(int radius)
{
    if (radius <= 0 || radius > 64)
        return nullptr;
    thread_local std::unordered_map<int, std::vector<uint8_t>> cache;
    auto it = cache.find(radius);
    if (it != cache.end())
        return &it->second;
    const int n = 2 * radius;
    const double r2 = static_cast<double>(radius) * static_cast<double>(radius);
    std::vector<uint8_t> lut(static_cast<size_t>(n) * static_cast<size_t>(n), 0);
    for (int oy = -radius; oy < radius; ++oy) {
        for (int ox = -radius; ox < radius; ++ox) {
            int cover = 0;
            for (int i = 0; i < 4; ++i) {
                for (int j = 0; j < 4; ++j) {
                    const double dx = ox + (i + 0.5) / 4.0;
                    const double dy = oy + (j + 0.5) / 4.0;
                    if (dx * dx + dy * dy <= r2)
                        ++cover;
                }
            }
            lut[static_cast<size_t>(oy + radius) * static_cast<size_t>(n) +
                static_cast<size_t>(ox + radius)] = static_cast<uint8_t>(cover);
        }
    }
    auto inserted = cache.emplace(radius, std::move(lut));
    return &inserted.first->second;
}

inline int corner_cover(const std::vector<uint8_t>* lut, int radius, int ox, int oy)
{
    if (lut && ox >= -radius && ox < radius && oy >= -radius && oy < radius) {
        const int n = 2 * radius;
        return (*lut)[static_cast<size_t>(oy + radius) * static_cast<size_t>(n) +
                      static_cast<size_t>(ox + radius)];
    }
    const double r2 = static_cast<double>(radius) * static_cast<double>(radius);
    int cover = 0;
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            const double dx = ox + (i + 0.5) / 4.0;
            const double dy = oy + (j + 0.5) / 4.0;
            if (dx * dx + dy * dy <= r2)
                ++cover;
        }
    }
    return cover;
}

void release_gdi(HDC& dc, HBITMAP& bitmap, HGDIOBJ& old_bitmap, uint32_t*& pixels,
                 IDWriteBitmapRenderTarget*& target)
{
    if (target) {
        text_release_render_target(target);
        target = nullptr;
    }
    if (dc) {
        if (old_bitmap)
            SelectObject(dc, old_bitmap);
        if (bitmap)
            DeleteObject(bitmap);
        DeleteDC(dc);
    }
    dc = nullptr;
    bitmap = nullptr;
    old_bitmap = nullptr;
    pixels = nullptr;
}

// Owns one GDI DIB surface and its DirectWrite render target. The thread-local
// cache keeps the common case alive across begin/end calls of the same size.
struct Surface {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ old_bitmap = nullptr;
    uint32_t* pixels = nullptr;
    IDWriteBitmapRenderTarget* target = nullptr;
    int width = 0;
    int height = 0;

    void release()
    {
        release_gdi(dc, bitmap, old_bitmap, pixels, target);
        width = 0;
        height = 0;
    }

    bool create(HDC reference, int w, int h)
    {
        release();

        HDC new_dc = CreateCompatibleDC(reference);
        if (!new_dc)
            return false;

        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        HBITMAP new_bitmap = CreateDIBSection(reference, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!new_bitmap) {
            DeleteDC(new_dc);
            return false;
        }

        dc = new_dc;
        bitmap = new_bitmap;
        pixels = static_cast<uint32_t*>(bits);
        old_bitmap = SelectObject(dc, bitmap);
        target = text_create_render_target(dc, w, h);
        width = w;
        height = h;
        return true;
    }

    bool prepare(HDC reference, int w, int h)
    {
        // Grow-only surface: small dirty-rect repaints reuse the existing DIB
        // and DirectWrite render target instead of recreating them each paint.
        if (dc && width >= w && height >= h) {
            if (!target && pixels)
                target = text_create_render_target(dc, width, height);
            return true;
        }
        return create(reference, std::max(w, width), std::max(h, height));
    }
};

struct ThreadSurfaceCache {
    Surface surface;
    bool in_use = false;

    ~ThreadSurfaceCache() { surface.release(); }
};

ThreadSurfaceCache& thread_cache()
{
    thread_local ThreadSurfaceCache cache;
    return cache;
}

} // namespace

Canvas::~Canvas()
{
    cleanup();
}

void Canvas::release_thread_cache()
{
    ThreadSurfaceCache& cache = thread_cache();
    if (!cache.in_use)
        cache.surface.release();
}

void Canvas::cleanup()
{
    if (using_cache_) {
        thread_cache().in_use = false;
        using_cache_ = false;
    }
    if (owns_surface_) {
        release_gdi(dc_, bitmap_, old_bitmap_, pixels_, text_target_);
        owns_surface_ = false;
    }
    target_ = nullptr;
    dc_ = nullptr;
    bitmap_ = nullptr;
    old_bitmap_ = nullptr;
    pixels_ = nullptr;
    text_target_ = nullptr;
    w_ = 0;
    h_ = 0;
    stride_ = 0;
    ox_ = 0;
    oy_ = 0;
}

bool Canvas::begin(HDC target, int width, int height, COLORREF background, int dpi,
                   int origin_x, int origin_y, bool clear)
{
    if (width <= 0 || height <= 0)
        return false;

    cleanup();
    target_ = target;
    w_ = width;
    h_ = height;
    ox_ = origin_x;
    oy_ = origin_y;
    dpi_ = dpi > 0 ? dpi : 96;
    clip_l_ = 0;
    clip_t_ = 0;
    clip_r_ = width;
    clip_b_ = height;

    ThreadSurfaceCache& cache = thread_cache();
    if (!cache.in_use) {
        cache.in_use = true;
        using_cache_ = true;
        if (!cache.surface.prepare(target, width, height)) {
            cleanup();
            return false;
        }
        dc_ = cache.surface.dc;
        bitmap_ = cache.surface.bitmap;
        old_bitmap_ = cache.surface.old_bitmap;
        pixels_ = cache.surface.pixels;
        text_target_ = cache.surface.target;
        stride_ = cache.surface.width;
    } else {
        // Nested begin on the same thread: keep a private surface so the
        // outer Canvas's cached surface is not overwritten.
        Surface surface;
        if (!surface.prepare(target, width, height)) {
            cleanup();
            return false;
        }
        dc_ = surface.dc;
        bitmap_ = surface.bitmap;
        old_bitmap_ = surface.old_bitmap;
        pixels_ = surface.pixels;
        text_target_ = surface.target;
        stride_ = surface.width;
        surface.dc = nullptr;
        surface.bitmap = nullptr;
        surface.old_bitmap = nullptr;
        surface.pixels = nullptr;
        surface.target = nullptr;
        owns_surface_ = true;
    }

    if (clear) {
        const uint32_t value = pixel_value(background);
        for (int y = 0; y < height; ++y)
            std::fill_n(pixels_ + static_cast<size_t>(y) * static_cast<size_t>(stride_),
                        static_cast<size_t>(width), value);
    }
    return true;
}

void Canvas::end(int x, int y)
{
    if (!dc_) {
        cleanup();
        return;
    }
    // One flush before the final blit; pixel writes need no flush between
    // Canvas calls (see fill_rect).
    GdiFlush();
    BitBlt(target_, x, y, w_, h_, dc_, 0, 0, SRCCOPY);
    // Flush after the blit so the cached surface is fully consumed before
    // a later begin() reuses it.
    GdiFlush();
    cleanup();
}

void Canvas::discard()
{
    cleanup();
}

void Canvas::set_clip(int l, int t, int r, int b)
{
    clip_l_ = std::clamp(l - ox_, 0, w_);
    clip_t_ = std::clamp(t - oy_, 0, h_);
    clip_r_ = std::clamp(r - ox_, 0, w_);
    clip_b_ = std::clamp(b - oy_, 0, h_);
    if (clip_r_ < clip_l_)
        clip_r_ = clip_l_;
    if (clip_b_ < clip_t_)
        clip_b_ = clip_t_;
}

void Canvas::clear_clip()
{
    clip_l_ = 0;
    clip_t_ = 0;
    clip_r_ = w_;
    clip_b_ = h_;
}

void Canvas::fill_rect(int l, int t, int r, int b, COLORREF color)
{
    l -= ox_;
    t -= oy_;
    r -= ox_;
    b -= oy_;
    l = std::max(l, clip_l_);
    t = std::max(t, clip_t_);
    r = std::min(r, clip_r_);
    b = std::min(b, clip_b_);
    if (r <= l || b <= t || !pixels_)
        return;

    // Pure pixel writes: no GdiFlush needed between Canvas calls (GDI
    // ordering handles interleaved BitBlt/DrawIconEx in paint order).
    const uint32_t value = pixel_value(color);
    const size_t span = static_cast<size_t>(r - l);
    for (int y = t; y < b; ++y) {
        uint32_t* row = pixels_ + static_cast<size_t>(y) * static_cast<size_t>(stride_);
        std::fill_n(row + l, span, value);
    }
}

void Canvas::fill_rect_alpha(int l, int t, int r, int b, COLORREF color, int alpha)
{
    if (alpha <= 0)
        return;
    if (alpha >= 255) {
        fill_rect(l, t, r, b, color);
        return;
    }
    l -= ox_;
    t -= oy_;
    r -= ox_;
    b -= oy_;
    l = std::max(l, clip_l_);
    t = std::max(t, clip_t_);
    r = std::min(r, clip_r_);
    b = std::min(b, clip_b_);
    if (r <= l || b <= t || !pixels_)
        return;
    GdiFlush();
    const int sr = GetRValue(color);
    const int sg = GetGValue(color);
    const int sb = GetBValue(color);
    const int inv = 255 - alpha;
    for (int y = t; y < b; ++y) {
        uint32_t* row = pixels_ + static_cast<size_t>(y) * static_cast<size_t>(stride_);
        for (int x = l; x < r; ++x) {
            const uint32_t d = row[x];
            const int nr = (sr * alpha + static_cast<int>((d >> 16) & 255) * inv + 127) / 255;
            const int ng = (sg * alpha + static_cast<int>((d >> 8) & 255) * inv + 127) / 255;
            const int nb = (sb * alpha + static_cast<int>(d & 255) * inv + 127) / 255;
            row[x] = (static_cast<uint32_t>(std::min(nr, 255)) << 16) |
                     (static_cast<uint32_t>(std::min(ng, 255)) << 8) | static_cast<uint32_t>(std::min(nb, 255));
        }
    }
}

void Canvas::round_fill(int l, int t, int r, int b, int radius, COLORREF color)
{
    round_fill_corners(l, t, r, b, radius, color, true, true, true, true);
}

void Canvas::round_fill_corners(int l, int t, int r, int b, int radius, COLORREF color,
                                bool round_tl, bool round_tr, bool round_br, bool round_bl)
{
    l -= ox_;
    t -= oy_;
    r -= ox_;
    b -= oy_;
    if (r <= l || b <= t || !pixels_)
        return;
    if (radius < 0)
        radius = 0;
    radius = std::min(radius, std::min((r - l) / 2, (b - t) / 2));
    if (radius == 0) {
        // l/t/r/b are already origin-relative; fill_rect subtracts again.
        fill_rect(l + ox_, t + oy_, r + ox_, b + oy_, color);
        return;
    }

    const int cr = GetRValue(color);
    const int cg = GetGValue(color);
    const int cb = GetBValue(color);

    const int y0 = std::max(t, clip_t_);
    const int y1 = std::min(b, clip_b_);
    const int x0 = std::max(l, clip_l_);
    const int x1 = std::min(r, clip_r_);
    if (x1 <= x0 || y1 <= y0)
        return; // fully off-canvas: spans below would underflow

    const uint32_t value = (static_cast<uint32_t>(cr) << 16) |
                           (static_cast<uint32_t>(cg) << 8) | static_cast<uint32_t>(cb);
    const std::vector<uint8_t>* lut = corner_cover_lut(radius);
    const int left_cx = l + radius;
    const int right_cx = r - radius;
    const int top_cy = t + radius;
    const int bottom_cy = b - radius;

    // Span-based fill: only corner squares need per-pixel coverage (LUT);
    // middle rows and middle spans are solid fills.
    auto corner_pixel = [&](uint32_t* row, int x, int y, int cx, int cy) {
        const int cover = corner_cover(lut, radius, x - cx, y - cy);
        uint32_t& px = row[x];
        if (cover == 16) {
            px = value;
            return;
        }
        if (cover == 0)
            return;
        const uint32_t old = px;
        const int nr = (cr * cover + static_cast<int>((old >> 16) & 255) * (16 - cover)) / 16;
        const int ng = (cg * cover + static_cast<int>((old >> 8) & 255) * (16 - cover)) / 16;
        const int nb = (cb * cover + static_cast<int>(old & 255) * (16 - cover)) / 16;
        px = (static_cast<uint32_t>(nr) << 16) | (static_cast<uint32_t>(ng) << 8) |
             static_cast<uint32_t>(nb);
    };

    for (int y = y0; y < y1; ++y) {
        uint32_t* row = pixels_ + static_cast<size_t>(y) * static_cast<size_t>(stride_);
        const bool top = y < top_cy;
        const bool bottom = y >= bottom_cy;
        if (!top && !bottom) {
            std::fill_n(row + x0, static_cast<size_t>(x1 - x0), value);
            continue;
        }
        const int cy = top ? top_cy : bottom_cy;
        const bool round_left = top ? round_tl : round_bl;
        const bool round_right = top ? round_tr : round_br;
        int span_l = x0;
        int span_r = x1;
        if (round_left) {
            for (int x = x0; x < std::min(x1, left_cx); ++x)
                corner_pixel(row, x, y, left_cx, cy);
            span_l = std::max(span_l, left_cx);
        }
        if (round_right) {
            for (int x = std::max(x0, right_cx); x < x1; ++x)
                corner_pixel(row, x, y, right_cx, cy);
            span_r = std::min(span_r, right_cx);
        }
        if (span_r > span_l)
            std::fill_n(row + span_l, static_cast<size_t>(span_r - span_l), value);
    }
}

void Canvas::fill_rect_top_right_rounded(int l, int t, int r, int b, int radius, COLORREF color)
{
    l -= ox_;
    t -= oy_;
    r -= ox_;
    b -= oy_;
    if (r <= l || b <= t || !pixels_)
        return;
    if (radius <= 0) {
        fill_rect(l + ox_, t + oy_, r + ox_, b + oy_, color);
        return;
    }
    radius = std::min(radius, std::min(r - l, b - t));
    const int cr = GetRValue(color);
    const int cg = GetGValue(color);
    const int cb = GetBValue(color);
    const uint32_t value = (static_cast<uint32_t>(cr) << 16) |
                           (static_cast<uint32_t>(cg) << 8) | static_cast<uint32_t>(cb);
    const int y0 = std::max(t, clip_t_);
    const int y1 = std::min(b, clip_b_);
    const int x0 = std::max(l, clip_l_);
    const int x1 = std::min(r, clip_r_);
    if (x1 <= x0 || y1 <= y0)
        return;
    const std::vector<uint8_t>* lut = corner_cover_lut(radius);
    const int corner_cx = r - radius;
    const int corner_cy = t + radius;
    for (int y = y0; y < y1; ++y) {
        uint32_t* row = pixels_ + static_cast<size_t>(y) * static_cast<size_t>(stride_);
        if (y >= corner_cy) {
            std::fill_n(row + x0, static_cast<size_t>(x1 - x0), value);
            continue;
        }
        const int split = std::clamp(corner_cx, x0, x1);
        if (split > x0)
            std::fill_n(row + x0, static_cast<size_t>(split - x0), value);
        for (int x = split; x < x1; ++x) {
            const int cover = corner_cover(lut, radius, x - corner_cx, y - corner_cy);
            if (cover >= 16) {
                row[x] = value;
            } else if (cover > 0) {
                const uint32_t old = row[x];
                const int nr = (cr * cover + static_cast<int>((old >> 16) & 255) * (16 - cover)) / 16;
                const int ng = (cg * cover + static_cast<int>((old >> 8) & 255) * (16 - cover)) / 16;
                const int nb = (cb * cover + static_cast<int>(old & 255) * (16 - cover)) / 16;
                row[x] = (static_cast<uint32_t>(nr) << 16) | (static_cast<uint32_t>(ng) << 8) |
                         static_cast<uint32_t>(nb);
            }
        }
    }
}

void Canvas::round_fill_vertical(int l, int t, int r, int b, int radius, COLORREF top, COLORREF bottom)
{
    l -= ox_;
    t -= oy_;
    r -= ox_;
    b -= oy_;
    if (r <= l || b <= t || !pixels_)
        return;
    if (radius < 0)
        radius = 0;
    radius = std::min(radius, std::min((r - l) / 2, (b - t) / 2));

    const int y0 = std::max(t, clip_t_);
    const int y1 = std::min(b, clip_b_);
    const int x0 = std::max(l, clip_l_);
    const int x1 = std::min(r, clip_r_);
    if (x1 <= x0 || y1 <= y0)
        return;
    const int span_h = b - t;
    const std::vector<uint8_t>* lut = radius > 0 ? corner_cover_lut(radius) : nullptr;
    const int left_cx = l + radius;
    const int right_cx = r - radius;
    const int top_cy = t + radius;
    const int bottom_cy = b - radius;
    const int tr = GetRValue(top), tg = GetGValue(top), tb = GetBValue(top);
    const int br = GetRValue(bottom), bg = GetGValue(bottom), bb = GetBValue(bottom);

    for (int y = y0; y < y1; ++y) {
        const double f = span_h > 1 ? static_cast<double>(y - t) / static_cast<double>(span_h - 1) : 0.0;
        const int cr = static_cast<int>(std::lround(tr * (1.0 - f) + br * f));
        const int cg = static_cast<int>(std::lround(tg * (1.0 - f) + bg * f));
        const int cb = static_cast<int>(std::lround(tb * (1.0 - f) + bb * f));
        const uint32_t value = (static_cast<uint32_t>(cr) << 16) | (static_cast<uint32_t>(cg) << 8) |
                               static_cast<uint32_t>(cb);
        uint32_t* row = pixels_ + static_cast<size_t>(y) * static_cast<size_t>(stride_);
        if (radius == 0) {
            std::fill_n(row + x0, static_cast<size_t>(x1 - x0), value);
            continue;
        }
        const bool top_band = y < top_cy;
        const bool bottom_band = y >= bottom_cy;
        if (!top_band && !bottom_band) {
            std::fill_n(row + x0, static_cast<size_t>(x1 - x0), value);
            continue;
        }
        const int cy = top_band ? top_cy : bottom_cy;
        const int mid_l = std::max(x0, left_cx);
        const int mid_r = std::min(x1, right_cx);
        if (mid_r > mid_l)
            std::fill_n(row + mid_l, static_cast<size_t>(mid_r - mid_l), value);
        auto corner_pixel = [&](int x, int cx) {
            const int cover = corner_cover(lut, radius, x - cx, y - cy);
            uint32_t& px = row[x];
            if (cover == 16) {
                px = value;
                return;
            }
            if (cover == 0)
                return;
            const uint32_t old = px;
            const int inv = 16 - cover;
            const int nr = (cr * cover + static_cast<int>((old >> 16) & 255) * inv) / 16;
            const int ng = (cg * cover + static_cast<int>((old >> 8) & 255) * inv) / 16;
            const int nb = (cb * cover + static_cast<int>(old & 255) * inv) / 16;
            px = (static_cast<uint32_t>(nr) << 16) | (static_cast<uint32_t>(ng) << 8) |
                 static_cast<uint32_t>(nb);
        };
        for (int x = x0; x < std::min(x1, left_cx); ++x)
            corner_pixel(x, left_cx);
        for (int x = std::max(x0, right_cx); x < x1; ++x)
            corner_pixel(x, right_cx);
    }
}

void Canvas::boxed(int l, int t, int r, int b, int radius, COLORREF fill, COLORREF edge)
{
    ring(l, t, r, b, radius, 1, edge, fill);
}

void Canvas::fill_circle(int cx, int cy, int radius, COLORREF color)
{
    if (radius <= 0)
        return;
    round_fill(cx - radius, cy - radius, cx + radius, cy + radius, radius, color);
}

namespace {

inline void blend_cov_pixel(uint32_t* row, int x, int cr, int cg, int cb, int cover16)
{
    if (cover16 <= 0)
        return;
    if (cover16 >= 16) {
        row[x] = (static_cast<uint32_t>(cr) << 16) | (static_cast<uint32_t>(cg) << 8) |
                 static_cast<uint32_t>(cb);
        return;
    }
    const uint32_t old = row[x];
    const int inv = 16 - cover16;
    const int nr = (cr * cover16 + static_cast<int>((old >> 16) & 255) * inv) / 16;
    const int ng = (cg * cover16 + static_cast<int>((old >> 8) & 255) * inv) / 16;
    const int nb = (cb * cover16 + static_cast<int>(old & 255) * inv) / 16;
    row[x] = (static_cast<uint32_t>(nr) << 16) | (static_cast<uint32_t>(ng) << 8) |
             static_cast<uint32_t>(nb);
}

}  // namespace

void Canvas::fill_disc(double cx, double cy, double radius, COLORREF color)
{
    if (!pixels_ || radius <= 0.0)
        return;
    const double r2 = radius * radius;
    const int cr = GetRValue(color), cg = GetGValue(color), cb = GetBValue(color);
    const int y_start = std::max(clip_t_, static_cast<int>(std::floor(cy - radius - 1.0)) - oy_);
    const int y_end = std::min(clip_b_, static_cast<int>(std::ceil(cy + radius + 1.0)) - oy_);
    const int x_start = std::max(clip_l_, static_cast<int>(std::floor(cx - radius - 1.0)) - ox_);
    const int x_end = std::min(clip_r_, static_cast<int>(std::ceil(cx + radius + 1.0)) - ox_);
    for (int y = y_start; y < y_end; ++y) {
        uint32_t* row = pixels_ + static_cast<size_t>(y) * static_cast<size_t>(stride_);
        for (int x = x_start; x < x_end; ++x) {
            int cover = 0;
            for (int sy = 0; sy < 4; ++sy) {
                for (int sx = 0; sx < 4; ++sx) {
                    const double qx = x + ox_ + (sx + 0.5) / 4.0 - cx;
                    const double qy = y + oy_ + (sy + 0.5) / 4.0 - cy;
                    if (qx * qx + qy * qy <= r2)
                        ++cover;
                }
            }
            blend_cov_pixel(row, x, cr, cg, cb, cover);
        }
    }
}

void Canvas::line(int x0, int y0, int x1, int y1, int thickness, COLORREF color)
{
    if (!pixels_ || thickness <= 0)
        return;
    const double half = std::max(0.5, thickness / 2.0);
    const double min_x = std::min(x0, x1) - half - 1.0;
    const double max_x = std::max(x0, x1) + half + 1.0;
    const double min_y = std::min(y0, y1) - half - 1.0;
    const double max_y = std::max(y0, y1) + half + 1.0;
    const int y_start = std::max(clip_t_, static_cast<int>(std::floor(min_y)) - oy_);
    const int y_end = std::min(clip_b_, static_cast<int>(std::ceil(max_y)) + 1 - oy_);
    const int x_start = std::max(clip_l_, static_cast<int>(std::floor(min_x)) - ox_);
    const int x_end = std::min(clip_r_, static_cast<int>(std::ceil(max_x)) + 1 - ox_);
    const int cr = GetRValue(color), cg = GetGValue(color), cb = GetBValue(color);
    const double dx = x1 - x0, dy = y1 - y0;
    const double len2 = dx * dx + dy * dy;
    for (int y = y_start; y < y_end; ++y) {
        uint32_t* row = pixels_ + static_cast<size_t>(y) * static_cast<size_t>(stride_);
        const double py = y + oy_ + 0.5;
        for (int x = x_start; x < x_end; ++x) {
            const double px = x + ox_ + 0.5;
            if ((px - (std::min(x0, x1) - half)) < 0 || (px - (std::max(x0, x1) + half)) > 0 ||
                (py - (std::min(y0, y1) - half)) < 0 || (py - (std::max(y0, y1) + half)) > 0)
                continue;
            int cover = 0;
            for (int sy = 0; sy < 4; ++sy) {
                for (int sx = 0; sx < 4; ++sx) {
                    const double qx = px - 0.5 + (sx + 0.5) / 4.0;
                    const double qy = py - 0.5 + (sy + 0.5) / 4.0;
                    double t = len2 > 0.0 ? ((qx - x0) * dx + (qy - y0) * dy) / len2 : 0.0;
                    t = std::clamp(t, 0.0, 1.0);
                    const double cx = x0 + t * dx, cy = y0 + t * dy;
                    const double ddx = qx - cx, ddy = qy - cy;
                    if (ddx * ddx + ddy * ddy <= half * half)
                        ++cover;
                }
            }
            blend_cov_pixel(row, x, cr, cg, cb, cover);
        }
    }
}

void Canvas::circle_ring(int cx, int cy, int radius, int thickness, COLORREF color)
{
    if (!pixels_ || radius <= 0 || thickness <= 0)
        return;
    const double r_out = radius;
    const double r_in = std::max(0.0, static_cast<double>(radius - thickness));
    const int y_start = std::max(clip_t_, cy - radius - 1 - oy_);
    const int y_end = std::min(clip_b_, cy + radius + 2 - oy_);
    const int x_start = std::max(clip_l_, cx - radius - 1 - ox_);
    const int x_end = std::min(clip_r_, cx + radius + 2 - ox_);
    const int cr = GetRValue(color), cg = GetGValue(color), cb = GetBValue(color);
    for (int y = y_start; y < y_end; ++y) {
        uint32_t* row = pixels_ + static_cast<size_t>(y) * static_cast<size_t>(stride_);
        for (int x = x_start; x < x_end; ++x) {
            int cover = 0;
            for (int sy = 0; sy < 4; ++sy) {
                for (int sx = 0; sx < 4; ++sx) {
                    const double qx = x + ox_ + (sx + 0.5) / 4.0 - cx;
                    const double qy = y + oy_ + (sy + 0.5) / 4.0 - cy;
                    const double d2 = qx * qx + qy * qy;
                    if (d2 <= r_out * r_out && d2 >= r_in * r_in)
                        ++cover;
                }
            }
            blend_cov_pixel(row, x, cr, cg, cb, cover);
        }
    }
}

void Canvas::ring(int l, int t, int r, int b, int radius, int thickness, COLORREF edge,
                  COLORREF fill)
{
    if (r <= l || b <= t)
        return;
    if (thickness < 1)
        thickness = 1;
    round_fill(l, t, r, b, radius, edge);
    const int inner_radius = radius > thickness ? radius - thickness : 0;
    round_fill(l + thickness, t + thickness, r - thickness, b - thickness, inner_radius, fill);
}

void Canvas::text(const UiFont& font, const std::wstring& value, RECT rect, UINT format,
                  COLORREF color)
{
    if (!dc_ || !pixels_ || !text_target_)
        return;
    if (rect.right <= ox_ || rect.left >= ox_ + w_ || rect.bottom <= oy_ ||
        rect.top >= oy_ + h_)
        return;
    rect.left -= ox_;
    rect.top -= oy_;
    rect.right -= ox_;
    rect.bottom -= oy_;
    text_draw(text_target_, dc_, w_, h_, pixels_, stride_, font, value, rect,
              format | DT_VCENTER | DT_SINGLELINE, color, clip_l_, clip_t_, clip_r_, clip_b_);
}

void Canvas::blend_premul(int l, int t, int w, int h, const uint32_t* bgra_premul, int src_stride_bytes)
{
    if (!pixels_ || !bgra_premul || w <= 0 || h <= 0)
        return;
    l -= ox_;
    t -= oy_;
    const int y0 = std::max({ 0, -t, clip_t_ - t });
    const int y1 = std::min({ h, h_ - t, clip_b_ - t });
    const int x0 = std::max({ 0, -l, clip_l_ - l });
    const int x1 = std::min({ w, w_ - l, clip_r_ - l });
    if (x1 <= x0 || y1 <= y0)
        return;

    // Flush so prior GDI/DirectWrite output in the DIB is ordered before
    // these pixel writes blend over it.
    GdiFlush();
    const int src_stride = src_stride_bytes / 4;
    for (int y = y0; y < y1; ++y) {
        const uint32_t* src_row = bgra_premul + static_cast<size_t>(y) * src_stride;
        uint32_t* dst_row = pixels_ + static_cast<size_t>(t + y) * stride_ + (l + x0);
        for (int x = x0; x < x1; ++x) {
            const uint32_t s = src_row[x];
            const uint32_t a = s >> 24;
            if (a == 0)
                continue;
            if (a == 255) {
                dst_row[x - x0] = (s & 0x00FFFFFFu) | 0xFF000000u;
                continue;
            }
            const uint32_t d = dst_row[x - x0];
            const uint32_t inv = 255 - a;
            const uint32_t sr = (s >> 16) & 0xFF, sg = (s >> 8) & 0xFF, sb = s & 0xFF;
            const uint32_t dr = (d >> 16) & 0xFF, dg = (d >> 8) & 0xFF, db = d & 0xFF;
            const uint32_t r = sr + (dr * inv + 127) / 255;
            const uint32_t g = sg + (dg * inv + 127) / 255;
            const uint32_t b = sb + (db * inv + 127) / 255;
            dst_row[x - x0] = 0xFF000000u | (std::min(r, 255u) << 16) | (std::min(g, 255u) << 8) |
                              std::min(b, 255u);
        }
    }
}

void Canvas::blend_premul_rounded(int l, int t, int w, int h, const uint32_t* bgra_premul,
                                  int src_stride_bytes, int radius)
{
    if (!pixels_ || !bgra_premul || w <= 0 || h <= 0)
        return;
    radius = std::clamp(radius, 0, std::min(w, h) / 2);
    if (radius <= 0) {
        blend_premul(l, t, w, h, bgra_premul, src_stride_bytes);
        return;
    }
    // Convert client coordinates to surface-local (dirty-rect surfaces carry an origin).
    l -= ox_;
    t -= oy_;
    const int left_cx = l + radius;
    const int right_cx = l + w - radius;
    const int top_cy = t + radius;
    const int bottom_cy = t + h - radius;
    const std::vector<uint8_t>* lut = corner_cover_lut(radius);
    GdiFlush();
    const int src_stride = src_stride_bytes / 4;
    for (int y = 0; y < h; ++y) {
        const int dy = t + y;
        if (dy < clip_t_ || dy >= clip_b_)
            continue;
        const bool top = y < radius;
        const bool bottom = y >= h - radius;
        const uint32_t* src_row = bgra_premul + static_cast<size_t>(y) * src_stride;
        uint32_t* dst_row = pixels_ + static_cast<size_t>(dy) * stride_;
        for (int x = 0; x < w; ++x) {
            const int dx = l + x;
            if (dx < clip_l_ || dx >= clip_r_)
                continue;
            int cover = 16;
            if (top || bottom) {
                const bool left = x < radius;
                const bool right = x >= w - radius;
                if (left || right) {
                    const int cx = left ? left_cx : right_cx;
                    const int cy = top ? top_cy : bottom_cy;
                    cover = corner_cover(lut, radius, dx - cx, dy - cy);
                    if (cover <= 0)
                        continue;
                }
            }
            uint32_t s = src_row[x];
            uint32_t a = s >> 24;
            if (a == 0)
                continue;
            if (cover < 16)
                a = (a * static_cast<uint32_t>(cover) + 8) / 16;
            if (a == 0)
                continue;
            if (a >= 255) {
                dst_row[dx] = (s & 0x00FFFFFFu) | 0xFF000000u;
                continue;
            }
            const uint32_t s_pr = ((s >> 16) & 0xFF) * a / (s >> 24);
            const uint32_t s_pg = ((s >> 8) & 0xFF) * a / (s >> 24);
            const uint32_t s_pb = (s & 0xFF) * a / (s >> 24);
            const uint32_t d = dst_row[dx];
            const uint32_t inv = 255 - a;
            const uint32_t r = std::min(255u, s_pr + (((d >> 16) & 0xFF) * inv + 127) / 255);
            const uint32_t g = std::min(255u, s_pg + (((d >> 8) & 0xFF) * inv + 127) / 255);
            const uint32_t b = std::min(255u, s_pb + ((d & 0xFF) * inv + 127) / 255);
            dst_row[dx] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
}

namespace {

uint32_t sample_bilinear(const uint32_t* pixels, int stride, int w, int h, double x, double y)
{
    x = std::clamp(x, 0.0, static_cast<double>(std::max(0, w - 1)));
    y = std::clamp(y, 0.0, static_cast<double>(std::max(0, h - 1)));
    const int x0 = static_cast<int>(std::floor(x));
    const int y0 = static_cast<int>(std::floor(y));
    const int x1 = std::min(x0 + 1, w - 1);
    const int y1 = std::min(y0 + 1, h - 1);
    const double fx = x - x0;
    const double fy = y - y0;
    const uint32_t p00 = pixels[static_cast<size_t>(y0) * static_cast<size_t>(stride) + x0];
    const uint32_t p10 = pixels[static_cast<size_t>(y0) * static_cast<size_t>(stride) + x1];
    const uint32_t p01 = pixels[static_cast<size_t>(y1) * static_cast<size_t>(stride) + x0];
    const uint32_t p11 = pixels[static_cast<size_t>(y1) * static_cast<size_t>(stride) + x1];
    auto mix = [&](int shift) {
        const double a = static_cast<double>((p00 >> shift) & 0xFF);
        const double b = static_cast<double>((p10 >> shift) & 0xFF);
        const double c = static_cast<double>((p01 >> shift) & 0xFF);
        const double d = static_cast<double>(((p11 >> shift) & 0xFF));
        const double top = a * (1.0 - fx) + b * fx;
        const double bottom = c * (1.0 - fx) + d * fx;
        return static_cast<uint32_t>(std::lround(top * (1.0 - fy) + bottom * fy));
    };
    return (mix(16) << 16) | (mix(8) << 8) | mix(0);
}

}  // namespace

void Canvas::capture_backdrop(const Canvas& dst, int dst_l, int dst_t, int dst_w, int dst_h)
{
    if (!pixels_ || !dst.pixels_ || w_ <= 0 || h_ <= 0 || dst_w <= 0 || dst_h <= 0)
        return;
    GdiFlush();
    for (int ly = 0; ly < h_; ++ly) {
        uint32_t* row = pixels_ + static_cast<size_t>(ly) * static_cast<size_t>(stride_);
        const double sy = dst_t + (ly + 0.5) * dst_h / h_ - 0.5 - dst.oy_;
        for (int lx = 0; lx < w_; ++lx) {
            const double sx = dst_l + (lx + 0.5) * dst_w / w_ - 0.5 - dst.ox_;
            row[lx] = sample_bilinear(dst.pixels_, dst.stride_, dst.w_, dst.h_, sx, sy);
        }
    }
}

void Canvas::blend_over(Canvas& dst, int dst_l, int dst_t, int dst_w, int dst_h, int alpha) const
{
    if (!pixels_ || !dst.pixels_ || w_ <= 0 || h_ <= 0 || dst_w <= 0 || dst_h <= 0 || alpha <= 0)
        return;
    if (alpha > 255)
        alpha = 255;
    GdiFlush();
    const int x0 = std::max(dst_l, dst.ox_);
    const int y0 = std::max(dst_t, dst.oy_);
    const int x1 = std::min(dst_l + dst_w, dst.ox_ + dst.w_);
    const int y1 = std::min(dst_t + dst_h, dst.oy_ + dst.h_);
    if (x1 <= x0 || y1 <= y0)
        return;
    if (alpha >= 255 && dst_w == w_ && dst_h == h_) {
        for (int dy = y0; dy < y1; ++dy) {
            const int ly = dy - dst_t;
            uint32_t* drow = dst.pixels_ + static_cast<size_t>(dy - dst.oy_) * static_cast<size_t>(dst.stride_);
            const uint32_t* srow = pixels_ + static_cast<size_t>(ly) * static_cast<size_t>(stride_);
            for (int dx = x0; dx < x1; ++dx)
                drow[dx - dst.ox_] = srow[dx - dst_l] | 0xFF000000u;
        }
        return;
    }
    const int inv = 255 - alpha;
    for (int dy = y0; dy < y1; ++dy) {
        uint32_t* drow = dst.pixels_ + static_cast<size_t>(dy - dst.oy_) * static_cast<size_t>(dst.stride_);
        const double sy = (dy + 0.5 - dst_t) * h_ / dst_h - 0.5;
        for (int dx = x0; dx < x1; ++dx) {
            const double sx = (dx + 0.5 - dst_l) * w_ / dst_w - 0.5;
            const uint32_t s = sample_bilinear(pixels_, stride_, w_, h_, sx, sy);
            const uint32_t d = drow[dx - dst.ox_];
            const int sr = (s >> 16) & 0xFF, sg = (s >> 8) & 0xFF, sb = s & 0xFF;
            const int dr = (d >> 16) & 0xFF, dg = (d >> 8) & 0xFF, db = d & 0xFF;
            const int nr = (sr * alpha + dr * inv + 127) / 255;
            const int ng = (sg * alpha + dg * inv + 127) / 255;
            const int nb = (sb * alpha + db * inv + 127) / 255;
            drow[dx - dst.ox_] = 0xFF000000u | (static_cast<uint32_t>(nr) << 16) |
                                 (static_cast<uint32_t>(ng) << 8) | static_cast<uint32_t>(nb);
        }
    }
}

SIZE Canvas::text_size(const UiFont& font, const std::wstring& value)
{
    return text_measure(font, value);
}
