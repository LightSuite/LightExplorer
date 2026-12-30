#include "icons.h"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <functional>
#include <list>
#include <string>
#include <unordered_map>
#include <vector>

namespace ui {

namespace {

constexpr COLORREF kWhite = RGB(255, 255, 255);
constexpr COLORREF kBadgeRed = RGB(164, 38, 44);
constexpr COLORREF kBadgeBlue = RGB(43, 92, 158);
constexpr COLORREF kBadgeGreen = RGB(43, 93, 68);
constexpr COLORREF kBadgeOrange = RGB(196, 62, 28);
constexpr COLORREF kZipTop = RGB(74, 58, 146);
constexpr COLORREF kZipBottom = RGB(109, 82, 169);
constexpr COLORREF kManilaTab = RGB(223, 181, 73);
constexpr COLORREF kManila = RGB(244, 204, 102);
constexpr COLORREF kManilaLight = RGB(252, 220, 124);
constexpr COLORREF kPageEdge = RGB(174, 180, 186);
constexpr float kPi = 3.14159265f;

// Tiny drawing helper working in a 16-unit grid scaled to the requested icon size.
// Fallback icons are rendered supersampled (ss = 4 device pixels per final pixel) and
// downsampled with an area filter into an exact pixel-size cache entry, so all edges are
// anti-aliased at 16..256 px instead of drawing hard integer-rounded shapes directly.
struct Art {
    Canvas& c;
    int x;
    int y;
    int s;
    int ss = 1;

    int Target() const { return std::max(1, s / std::max(1, ss)); }
    // Thin hairline outline/sheet weight scaled gently with the final icon size.
    int Hairline() const { return std::max(1, std::min(2, Target() / 96)); }
    int X(float u) const { return x + static_cast<int>(std::lround(u * s / 16.0)); }
    int Y(float v) const { return y + static_cast<int>(std::lround(v * s / 16.0)); }
    int L(float v) const { return std::max(1, static_cast<int>(std::lround(v * s / 16.0))); }
    int Px(float th) const { return L(th); }
    int DevPx(float target_px) const
    {
        return std::max(1, static_cast<int>(std::lround(target_px * std::max(1, ss))));
    }

    void fr(float l, float t, float r, float b, COLORREF col)
    {
        c.fill_rect(X(l), Y(t), std::max(X(l) + 1, X(r)), std::max(Y(t) + 1, Y(b)), col);
    }
    void rr(float l, float t, float r, float b, float rad, COLORREF col)
    {
        const int radius = std::max(1, static_cast<int>(std::lround(rad * s / 16.0)));
        c.round_fill(X(l), Y(t), X(r), Y(b), radius, col);
    }
    void box(float l, float t, float r, float b, float rad, COLORREF fill, COLORREF edge)
    {
        const int radius = rad > 0.0f ? std::max(1, static_cast<int>(std::lround(rad * s / 16.0))) : 0;
        const int th = DevPx(static_cast<float>(Hairline()));
        c.ring(X(l), Y(t), X(r), Y(b), radius, th, edge, fill);
    }
    void ln(float x0, float y0, float x1, float y1, float th, COLORREF col)
    {
        c.line(X(x0), Y(y0), X(x1), Y(y1), Px(th), col);
    }
    // Hairline stroke whose weight is specified in final target pixels (sheet folds/outlines).
    void ln_target(float x0, float y0, float x1, float y1, COLORREF col)
    {
        c.line(X(x0), Y(y0), X(x1), Y(y1), DevPx(static_cast<float>(Hairline())), col);
    }
    // Scanline polygon fill at device resolution (anti-aliased after supersample downsample).
    void poly(const float* gx, const float* gy, int n, COLORREF col)
    {
        if (n < 3)
            return;
        std::vector<double> dx(static_cast<size_t>(n)), dy(static_cast<size_t>(n));
        double min_y = 1e9, max_y = -1e9;
        for (int i = 0; i < n; ++i) {
            dx[static_cast<size_t>(i)] = x + static_cast<double>(gx[i]) * s / 16.0;
            dy[static_cast<size_t>(i)] = y + static_cast<double>(gy[i]) * s / 16.0;
            min_y = std::min(min_y, dy[static_cast<size_t>(i)]);
            max_y = std::max(max_y, dy[static_cast<size_t>(i)]);
        }
        const int y0 = static_cast<int>(std::floor(min_y));
        const int y1 = static_cast<int>(std::ceil(max_y));
        std::vector<double> xs;
        for (int yy = y0; yy < y1; ++yy) {
            const double sy = yy + 0.5;
            xs.clear();
            for (int i = 0; i < n; ++i) {
                const int j = (i + 1) % n;
                const double ay = dy[static_cast<size_t>(i)], by = dy[static_cast<size_t>(j)];
                if ((ay <= sy && by > sy) || (by <= sy && ay > sy)) {
                    const double t = (sy - ay) / (by - ay);
                    xs.push_back(dx[static_cast<size_t>(i)] + t * (dx[static_cast<size_t>(j)] - dx[static_cast<size_t>(i)]));
                }
            }
            std::sort(xs.begin(), xs.end());
            for (size_t k = 0; k + 1 < xs.size(); k += 2) {
                const int lx = static_cast<int>(std::lround(xs[k]));
                const int rx = static_cast<int>(std::lround(xs[k + 1]));
                if (rx > lx)
                    c.fill_rect(lx, yy, rx, yy + 1, col);
            }
        }
    }
    void disc(float cx, float cy, float r, COLORREF col)
    {
        c.fill_circle(X(cx), Y(cy), L(r), col);
    }
    void cring(float cx, float cy, float r, float th, COLORREF col)
    {
        c.circle_ring(X(cx), Y(cy), L(r), Px(th), col);
    }
    void tri_right(float tip_x, float tip_y, float base_x, float half_h, COLORREF col)
    {
        const int rows = std::max(5, s / 2);
        for (int i = 0; i < rows; ++i) {
            const float f0 = static_cast<float>(i) / rows;
            const float f1 = static_cast<float>(i + 1) / rows;
            const float dist = std::fabs((f0 + f1) * 2.0f - 1.0f);
            const float edge = base_x + (tip_x - base_x) * (1.0f - dist);
            const float t0 = tip_y - half_h + f0 * 2.0f * half_h;
            const float t1 = tip_y - half_h + f1 * 2.0f * half_h;
            if (edge > base_x)
                c.fill_rect(X(base_x), Y(t0), std::max(X(base_x) + 1, X(edge)), std::max(Y(t0) + 1, Y(t1)), col);
        }
    }
    void tri_left(float tip_x, float tip_y, float base_x, float half_h, COLORREF col)
    {
        const int rows = std::max(5, s / 2);
        for (int i = 0; i < rows; ++i) {
            const float f0 = static_cast<float>(i) / rows;
            const float f1 = static_cast<float>(i + 1) / rows;
            const float dist = std::fabs((f0 + f1) * 2.0f - 1.0f);
            const float edge = base_x + (tip_x - base_x) * (1.0f - dist);
            const float t0 = tip_y - half_h + f0 * 2.0f * half_h;
            const float t1 = tip_y - half_h + f1 * 2.0f * half_h;
            if (edge < base_x)
                c.fill_rect(X(edge), Y(t0), std::max(X(edge) + 1, X(base_x)), std::max(Y(t0) + 1, Y(t1)), col);
        }
    }
    void text_in(float l, float t, float r, float b, const wchar_t* text, COLORREF col, const Fonts* fonts,
                 float scale = 0.50f, float rad = 1.6f, COLORREF bg = 0, bool draw_bg = false)
    {
        if (draw_bg)
            rr(l, t, r, b, rad, bg);
        if (!fonts)
            return;
        UiFont tiny = fonts->small_strong;
        tiny.pixel_size = std::max(5.0f, static_cast<float>(s) * scale);
        tiny.weight = 700;
        c.text(tiny, text, RECT{ X(l), Y(t), X(r), Y(b) }, DT_CENTER | DT_END_ELLIPSIS, col);
    }
};

// Hollow rounded rectangle built from four sides + chamfered corners; never depends on the
// background color, so it works on menu surfaces, command bar and dark mode alike.
void rout(Art& a, float l, float t, float r, float b, float rad, float th, COLORREF col)
{
    const float k = 0.30f;
    a.ln(l + rad, t, r - rad, t, th, col);
    a.ln(l + rad, b, r - rad, b, th, col);
    a.ln(l, t + rad, l, b - rad, th, col);
    a.ln(r, t + rad, r, b - rad, th, col);
    a.ln(l, t + rad, l + rad * k, t + rad * k, th, col);
    a.ln(l + rad * k, t + rad * k, l + rad, t, th, col);
    a.ln(r, t + rad, r - rad * k, t + rad * k, th, col);
    a.ln(r - rad * k, t + rad * k, r - rad, t, th, col);
    a.ln(l, b - rad, l + rad * k, b - rad * k, th, col);
    a.ln(l + rad * k, b - rad * k, l + rad, b, th, col);
    a.ln(r, b - rad, r - rad * k, b - rad * k, th, col);
    a.ln(r - rad * k, b - rad * k, r - rad, b, th, col);
}

void page(Art& a)
{
    // Windows 11 Fluent generic page: white sheet, thin neutral outline, subtle folded
    // top-right dog-ear (light paper shade + hairline crease/diagonal), rendered supersampled.
    const float l = 3.3f, t = 1.8f, r = 12.7f, b = 14.2f;
    const float fold = 3.4f;
    const COLORREF shade = RGB(226, 231, 236);
    a.box(l, t, r, b, 1.25f, kWhite, kPageEdge);
    const float fx[3] = { r - fold, r, r };
    const float fy[3] = { t, t, t + fold };
    a.poly(fx, fy, 3, shade);
    a.ln_target(r - fold, t, r, t, kPageEdge);
    a.ln_target(r, t, r, t + fold, kPageEdge);
    a.ln_target(r - fold, t, r, t + fold, kPageEdge);
    a.ln_target(r - fold + 0.45f, t + 0.35f, r - 0.35f, t + fold - 0.45f, RGB(206, 212, 218));
}

void page_lines(Art& a, COLORREF line_color)
{
    const float ys[] = { 5.4f, 7.5f, 9.6f, 11.7f };
    for (float y : ys)
        a.fr(5.6f, y, 10.6f, y + 0.8f, line_color);
}

void purple_zip(Art& a, float l, float t, float r, float b)
{
    a.rr(l, t, r, b, 2.6f, kZipTop);
    a.rr(l + 0.3f, (t + b) * 0.5f, r - 0.3f, b, 2.4f, kZipBottom);
    const float cy = (t + b) * 0.5f;
    const float cx = (l + r) * 0.5f;
    a.tri_right(cx - 1.2f, cy, l + 3.2f, (b - t) * 0.24f, kWhite);
    a.tri_left(cx + 1.2f, cy, r - 3.2f, (b - t) * 0.24f, kWhite);
    a.fr(cx - 0.7f, cy - (b - t) * 0.28f, cx + 0.7f, cy + (b - t) * 0.28f, kWhite);
}

void manila_folder(Art& a, float l = 2.0f, float t = 4.0f, float r = 14.0f, float b = 12.5f)
{
    a.rr(l + 1.0f, t, l + (r - l) * 0.48f, t + 2.8f, 1.0f, kManilaTab);
    a.rr(l, t + 1.8f, r, b, 1.8f, kManila);
    a.rr(l + 0.7f, t + 2.2f, r - 0.7f, t + (b - t) * 0.45f, 1.3f, kManilaLight);
}

void badge_letter(Art& a, float l, float t, float r, float b, const wchar_t* label, COLORREF bg,
                  const Fonts* fonts)
{
    a.text_in(l, t, r, b, label, kWhite, fonts, 0.34f, 1.8f, bg, true);
}

void spiral_notepad(Art& a)
{
    a.rr(3.0f, 3.2f, 13.0f, 14.0f, 1.6f, RGB(122, 158, 164));
    a.rr(3.2f, 8.0f, 12.8f, 14.0f, 1.5f, RGB(91, 125, 131));
    a.box(4.6f, 5.0f, 11.4f, 12.6f, 0.8f, RGB(233, 238, 236), RGB(80, 110, 116));
    for (int i = 0; i < 4; ++i) {
        const float y = 4.2f + i * 1.7f;
        a.fr(4.4f, y, 7.2f, y + 0.9f, RGB(58, 82, 88));
        a.fr(8.8f, y, 11.6f, y + 0.9f, RGB(58, 82, 88));
    }
    a.fr(5.8f, 7.8f, 10.2f, 8.5f, RGB(120, 148, 152));
    a.fr(5.8f, 9.6f, 10.2f, 10.3f, RGB(120, 148, 152));
    a.fr(5.8f, 11.4f, 9.0f, 12.1f, RGB(120, 148, 152));
}

void eye_shape(Art& a, COLORREF color)
{
    a.ln(2.2f, 8.0f, 5.0f, 5.4f, 1.2f, color);
    a.ln(5.0f, 5.4f, 8.0f, 4.6f, 1.2f, color);
    a.ln(8.0f, 4.6f, 11.0f, 5.4f, 1.2f, color);
    a.ln(11.0f, 5.4f, 13.8f, 8.0f, 1.2f, color);
    a.ln(2.2f, 8.0f, 5.0f, 10.6f, 1.2f, color);
    a.ln(5.0f, 10.6f, 8.0f, 11.4f, 1.2f, color);
    a.ln(8.0f, 11.4f, 11.0f, 10.6f, 1.2f, color);
    a.ln(11.0f, 10.6f, 13.8f, 8.0f, 1.2f, color);
    a.cring(8.0f, 8.0f, 2.3f, 1.2f, color);
    a.disc(8.0f, 8.0f, 0.9f, color);
}

void star_shape(Art& a, COLORREF color)
{
    float px[10], py[10];
    for (int i = 0; i < 10; ++i) {
        const float ang = -kPi / 2.0f + i * kPi / 5.0f;
        const float rad = (i % 2 == 0) ? 5.8f : 2.6f;
        px[i] = 8.0f + std::cos(ang) * rad;
        py[i] = 8.6f + std::sin(ang) * rad;
    }
    for (int i = 0; i < 10; ++i)
        a.ln(px[i], py[i], px[(i + 1) % 10], py[(i + 1) % 10], 1.2f, color);
}

void dashed_frame(Art& a, COLORREF color)
{
    const float L = 2.4f, T = 2.4f, R = 13.6f, B = 13.6f;
    const float dash = 2.0f, gap = 1.2f;
    for (float x = L; x < R; x += dash + gap) {
        a.fr(x, T, std::min(R, x + dash), T + 0.8f, color);
        a.fr(x, B - 0.8f, std::min(R, x + dash), B, color);
    }
    for (float y = T; y < B; y += dash + gap) {
        a.fr(L, y, L + 0.8f, std::min(B, y + dash), color);
        a.fr(R - 0.8f, y, R, std::min(B, y + dash), color);
    }
}

struct CachedIconImage {
    int w = 0;
    int h = 0;
    std::vector<uint32_t> pixels;  // premultiplied 0xAARRGGBB
};

class FallbackIconCache {
public:
    static constexpr size_t kMaxEntries = 512;
    static constexpr size_t kMaxBytes = 24u * 1024u * 1024u;

    const CachedIconImage* find(const std::wstring& key)
    {
        auto it = map_.find(key);
        if (it == map_.end())
            return nullptr;
        order_.splice(order_.begin(), order_, it->second.it);
        return &it->second.image;
    }

    void insert(const std::wstring& key, CachedIconImage image)
    {
        if (key.empty() || image.pixels.empty())
            return;
        const size_t bytes = image.pixels.size() * sizeof(uint32_t);
        auto it = map_.find(key);
        if (it != map_.end()) {
            bytes_ = bytes_ > it->second.bytes ? bytes_ - it->second.bytes : 0;
            it->second.image = std::move(image);
            it->second.bytes = bytes;
            bytes_ += bytes;
            order_.splice(order_.begin(), order_, it->second.it);
        } else {
            order_.push_front(key);
            auto ins = map_.emplace(key, Slot{ std::move(image), order_.begin(), bytes });
            bytes_ += bytes;
            (void)ins;
        }
        while (!map_.empty() && (map_.size() > kMaxEntries || bytes_ > kMaxBytes)) {
            const std::wstring oldest = order_.back();
            order_.pop_back();
            auto victim = map_.find(oldest);
            if (victim == map_.end())
                continue;
            bytes_ = bytes_ > victim->second.bytes ? bytes_ - victim->second.bytes : 0;
            map_.erase(victim);
        }
    }

private:
    struct Slot {
        CachedIconImage image;
        std::list<std::wstring>::iterator it;
        size_t bytes = 0;
    };
    std::list<std::wstring> order_;
    std::unordered_map<std::wstring, Slot> map_;
    size_t bytes_ = 0;
};

FallbackIconCache& fallback_cache()
{
    thread_local FallbackIconCache cache;
    return cache;
}

// Renders a vector icon at ss× target size over white and black, then area-downsamples to
// the exact target pixel size and recovers premultiplied RGBA (exact anti-aliased edges).
bool rasterize_icon_premul(int target, int ss, const std::function<void(Canvas&, int, int)>& draw,
                           std::vector<uint32_t>& out)
{
    if (target <= 0 || ss <= 0)
        return false;
    const int dev = target * ss;
    HDC ref = GetDC(nullptr);
    if (!ref)
        return false;
    std::vector<uint32_t> white, black;
    auto render = [&](COLORREF bg, std::vector<uint32_t>& dst) -> bool {
        Canvas cv;
        if (!cv.begin(ref, dev, dev, bg, 96))
            return false;
        draw(cv, dev, ss);
        cv.sync_gdi();
        const uint32_t* src = cv.pixels();
        const int stride = cv.stride();
        if (!src || stride <= 0 || cv.width() < dev || cv.height() < dev) {
            cv.discard();
            return false;
        }
        dst.resize(static_cast<size_t>(dev) * static_cast<size_t>(dev));
        for (int y = 0; y < dev; ++y)
            std::copy_n(src + static_cast<size_t>(y) * static_cast<size_t>(stride),
                        static_cast<size_t>(dev),
                        dst.begin() + static_cast<size_t>(y) * static_cast<size_t>(dev));
        cv.discard();
        return true;
    };
    const bool ok = render(RGB(255, 255, 255), white) && render(RGB(0, 0, 0), black);
    ReleaseDC(nullptr, ref);
    if (!ok)
        return false;
    out.assign(static_cast<size_t>(target) * static_cast<size_t>(target), 0);
    const double inv_n = 1.0 / static_cast<double>(ss * ss);
    for (int ty = 0; ty < target; ++ty) {
        for (int tx = 0; tx < target; ++tx) {
            double wr = 0, wg = 0, wb = 0, br = 0, bg = 0, bb = 0;
            for (int sy = 0; sy < ss; ++sy) {
                const size_t row = static_cast<size_t>(ty * ss + sy) * static_cast<size_t>(dev);
                for (int sx = 0; sx < ss; ++sx) {
                    const size_t idx = row + static_cast<size_t>(tx * ss + sx);
                    const uint32_t pw = white[idx];
                    const uint32_t pb = black[idx];
                    wr += static_cast<double>((pw >> 16) & 0xFF);
                    wg += static_cast<double>((pw >> 8) & 0xFF);
                    wb += static_cast<double>(pw & 0xFF);
                    br += static_cast<double>((pb >> 16) & 0xFF);
                    bg += static_cast<double>((pb >> 8) & 0xFF);
                    bb += static_cast<double>(pb & 0xFF);
                }
            }
            wr *= inv_n; wg *= inv_n; wb *= inv_n;
            br *= inv_n; bg *= inv_n; bb *= inv_n;
            const double alpha = std::clamp(255.0 - ((wr - br) + (wg - bg) + (wb - bb)) / 3.0, 0.0, 255.0);
            const int a = static_cast<int>(std::lround(alpha));
            if (a <= 0)
                continue;
            const int r = std::clamp(static_cast<int>(std::lround(br)), 0, a);
            const int g = std::clamp(static_cast<int>(std::lround(bg)), 0, a);
            const int b = std::clamp(static_cast<int>(std::lround(bb)), 0, a);
            out[static_cast<size_t>(ty) * static_cast<size_t>(target) + static_cast<size_t>(tx)] =
                (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(r) << 16) |
                (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
        }
    }
    return true;
}

const CachedIconImage* cached_vector_icon(const std::wstring& key, int size,
                                          const std::function<void(Canvas&, int, int)>& draw)
{
    FallbackIconCache& cache = fallback_cache();
    if (const CachedIconImage* hit = cache.find(key))
        return hit;
    constexpr int kSupersample = 4;
    CachedIconImage image;
    image.w = size;
    image.h = size;
    if (!rasterize_icon_premul(size, kSupersample, draw, image.pixels))
        return nullptr;
    cache.insert(key, image);
    return cache.find(key);
}

void draw_icon_art(Canvas& c, int ss, IconId id, int x, int y, int size, COLORREF color,
                   COLORREF accent, const Fonts* fonts)
{
    if (id == IconId::None || size <= 0)
        return;
    Art a{ c, x, y, size, ss };
    const float th = 1.25f;
    switch (id) {
    case IconId::ViewExtraLarge:
        rout(a, 3.0f, 3.0f, 13.0f, 13.0f, 2.0f, th, color);
        break;
    case IconId::ViewLarge: {
        // Win11 "Large icons" status/menu glyph: a crisp monitor outline with a short stand/base.
        const float w = 1.5f;
        a.fr(2.0f, 2.0f, 14.0f, 2.0f + w, color);      // top edge
        a.fr(2.0f, 11.5f - w, 14.0f, 11.5f, color);    // bottom edge
        a.fr(2.0f, 2.0f, 2.0f + w, 11.5f, color);      // left edge
        a.fr(14.0f - w, 2.0f, 14.0f, 11.5f, color);    // right edge
        a.fr(7.25f, 11.5f, 8.75f, 12.5f, color);       // stand neck
        a.fr(4.5f, 12.5f, 11.5f, 14.0f, color);        // base line
        break;
    }
    case IconId::ViewMedium:
        rout(a, 4.6f, 3.8f, 11.4f, 10.6f, 1.5f, th, color);
        a.fr(4.2f, 12.6f, 11.8f, 13.4f, color);
        break;
    case IconId::ViewSmall:
        rout(a, 2.8f, 2.8f, 7.0f, 7.0f, 1.2f, 1.1f, color);
        rout(a, 9.0f, 2.8f, 13.2f, 7.0f, 1.2f, 1.1f, color);
        rout(a, 2.8f, 9.0f, 7.0f, 13.2f, 1.2f, 1.1f, color);
        rout(a, 9.0f, 9.0f, 13.2f, 13.2f, 1.2f, 1.1f, color);
        break;
    case IconId::ViewList:
        for (float yy : { 4.2f, 8.0f, 11.8f }) {
            a.disc(3.6f, yy, 1.0f, color);
            a.fr(6.0f, yy - 0.65f, 13.4f, yy + 0.65f, color);
        }
        break;
    case IconId::ViewDetails:
        // Win11 Details: four equal crisp horizontal lines (1.5 px weight, even spacing).
        for (float yy : { 3.5f, 6.5f, 9.5f, 12.5f })
            a.fr(2.5f, yy - 0.75f, 13.5f, yy + 0.75f, color);
        break;
    case IconId::ViewTiles:
        rout(a, 2.8f, 3.4f, 6.4f, 7.0f, 1.0f, 1.1f, color);
        a.fr(7.8f, 4.6f, 13.4f, 5.8f, color);
        rout(a, 2.8f, 9.0f, 6.4f, 12.6f, 1.0f, 1.1f, color);
        a.fr(7.8f, 10.2f, 13.4f, 11.4f, color);
        break;
    case IconId::ViewContent:
        rout(a, 2.8f, 3.0f, 6.2f, 6.4f, 1.0f, 1.1f, color);
        a.fr(7.6f, 3.6f, 13.4f, 4.6f, color);
        a.fr(7.6f, 5.6f, 12.0f, 6.6f, color);
        rout(a, 2.8f, 9.4f, 6.2f, 12.8f, 1.0f, 1.1f, color);
        a.fr(7.6f, 10.0f, 13.4f, 11.0f, color);
        a.fr(7.6f, 12.0f, 12.0f, 13.0f, color);
        break;
    case IconId::PaneDetails:
        rout(a, 2.2f, 3.0f, 13.8f, 13.0f, 2.0f, th, color);
        a.ln(8.9f, 3.4f, 8.9f, 12.6f, 1.1f, color);
        a.rr(9.7f, 4.3f, 12.7f, 11.7f, 0.9f, accent);
        a.fr(10.6f, 5.6f, 11.8f, 6.3f, kWhite);
        a.fr(10.6f, 7.6f, 11.8f, 8.3f, kWhite);
        a.fr(10.6f, 9.6f, 11.8f, 10.3f, kWhite);
        break;
    case IconId::PanePreview:
        rout(a, 2.2f, 3.0f, 13.8f, 13.0f, 2.0f, th, color);
        a.ln(8.9f, 3.4f, 8.9f, 12.6f, 1.1f, color);
        rout(a, 8.9f, 3.0f, 13.8f, 13.0f, 1.8f, th, accent);
        break;
    case IconId::ShowNavPane:
        rout(a, 2.2f, 3.0f, 13.8f, 13.0f, 2.0f, th, color);
        a.rr(3.5f, 4.3f, 5.9f, 11.7f, 0.7f, accent);
        break;
    case IconId::ShowCompact:
        a.ln(3.2f, 6.4f, 3.2f, 2.8f, 1.2f, accent);
        a.ln(2.0f, 4.0f, 3.2f, 2.8f, 1.2f, accent);
        a.ln(4.4f, 4.0f, 3.2f, 2.8f, 1.2f, accent);
        a.ln(3.2f, 9.6f, 3.2f, 13.2f, 1.2f, accent);
        a.ln(2.0f, 12.0f, 3.2f, 13.2f, 1.2f, accent);
        a.ln(4.4f, 12.0f, 3.2f, 13.2f, 1.2f, accent);
        for (float yy : { 4.2f, 8.0f, 11.8f })
            a.fr(6.2f, yy - 0.65f, 13.4f, yy + 0.65f, color);
        break;
    case IconId::ShowCheckBoxes:
        a.ln(2.0f, 5.2f, 2.0f, 12.6f, 1.2f, color);
        a.ln(2.0f, 5.2f, 6.4f, 5.2f, 1.2f, color);
        a.ln(6.4f, 5.2f, 7.4f, 4.0f, 1.2f, color);
        a.ln(7.4f, 4.0f, 9.6f, 4.0f, 1.2f, color);
        a.ln(2.0f, 12.6f, 8.0f, 12.6f, 1.2f, color);
        a.ln(11.8f, 5.4f, 14.0f, 5.4f, 1.2f, color);
        a.rr(8.4f, 7.8f, 14.2f, 13.6f, 1.6f, accent);
        a.ln(10.0f, 10.8f, 11.0f, 11.9f, 1.3f, kWhite);
        a.ln(11.0f, 11.9f, 13.0f, 9.3f, 1.3f, kWhite);
        break;
    case IconId::ShowExtensions:
        page(a);
        a.rr(8.2f, 5.4f, 9.8f, 11.2f, 0.6f, accent);
        break;
    case IconId::ShowHidden:
        eye_shape(a, color);
        break;
    case IconId::NewFolder:
        manila_folder(a, 2.4f, 4.2f, 13.6f, 12.6f);
        break;
    case IconId::NewShortcut:
        a.box(3.0f, 3.0f, 13.2f, 13.2f, 1.8f, kWhite, kPageEdge);
        a.ln(5.6f, 10.4f, 11.2f, 4.8f, 1.7f, accent);
        a.ln(8.2f, 4.8f, 11.2f, 4.8f, 1.7f, accent);
        a.ln(11.2f, 4.8f, 11.2f, 7.8f, 1.7f, accent);
        break;
    case IconId::NewAccess:
        page(a);
        badge_letter(a, 6.4f, 6.6f, 13.4f, 13.4f, L"A", kBadgeRed, fonts);
        break;
    case IconId::NewBitmap:
        a.box(2.4f, 3.4f, 13.6f, 12.6f, 1.8f, kWhite, kPageEdge);
        a.rr(4.0f, 5.0f, 12.0f, 11.2f, 0.8f, RGB(58, 140, 132));
        a.disc(10.0f, 7.0f, 1.0f, RGB(250, 232, 160));
        a.ln(4.3f, 10.8f, 7.0f, 8.1f, 1.3f, kWhite);
        a.ln(7.0f, 8.1f, 9.2f, 10.3f, 1.3f, kWhite);
        a.ln(8.4f, 10.0f, 10.0f, 8.6f, 1.2f, kWhite);
        a.ln(10.0f, 8.6f, 11.8f, 10.8f, 1.2f, kWhite);
        break;
    case IconId::NewWord:
        page(a);
        badge_letter(a, 6.4f, 6.6f, 13.4f, 13.4f, L"W", kBadgeBlue, fonts);
        break;
    case IconId::NewPowerPoint:
        page(a);
        badge_letter(a, 6.4f, 6.6f, 13.4f, 13.4f, L"P", kBadgeOrange, fonts);
        break;
    case IconId::NewExcel:
        page(a);
        badge_letter(a, 6.4f, 6.6f, 13.4f, 13.4f, L"X", kBadgeGreen, fonts);
        break;
    case IconId::NewZipFolder:
        manila_folder(a, 2.0f, 4.2f, 14.0f, 12.8f);
        a.rr(10.8f, 6.6f, 12.4f, 12.0f, 0.5f, accent);
        a.fr(10.1f, 7.6f, 10.8f, 8.3f, accent);
        a.fr(12.4f, 8.8f, 13.1f, 9.5f, accent);
        a.fr(10.1f, 10.0f, 10.8f, 10.7f, accent);
        a.fr(12.4f, 11.2f, 13.1f, 12.0f, accent);
        break;
    case IconId::NewArchive:
        purple_zip(a, 2.2f, 2.2f, 13.8f, 13.8f);
        break;
    case IconId::NewText:
        page(a);
        page_lines(a, RGB(150, 156, 164));
        break;
    case IconId::MoreZip:
        page(a);
        a.rr(8.4f, 4.4f, 9.9f, 12.0f, 0.5f, accent);
        for (int i = 0; i < 4; ++i) {
            a.fr(7.6f, 5.2f + i * 1.7f, 8.4f, 6.0f + i * 1.7f, accent);
            a.fr(9.9f, 6.0f + i * 1.7f, 10.7f, 6.8f + i * 1.7f, accent);
        }
        break;
    case IconId::MoreFavorite:
        star_shape(a, accent);
        break;
    case IconId::MoreCopyPath:
        rout(a, 2.6f, 4.2f, 13.4f, 11.8f, 1.6f, th, color);
        a.ln(6.0f, 9.5f, 7.6f, 6.6f, 1.2f, accent);
        a.ln(8.4f, 9.5f, 10.0f, 6.6f, 1.2f, accent);
        a.disc(11.0f, 9.0f, 0.8f, accent);
        break;
    case IconId::MoreSelectAll:
        dashed_frame(a, color);
        a.rr(4.6f, 4.6f, 7.6f, 7.6f, 0.7f, accent);
        a.rr(8.6f, 4.6f, 11.6f, 7.6f, 0.7f, accent);
        a.rr(4.6f, 8.6f, 7.6f, 11.6f, 0.7f, accent);
        a.rr(8.6f, 8.6f, 11.6f, 11.6f, 0.7f, accent);
        break;
    case IconId::MoreSelectNone:
        rout(a, 4.2f, 4.2f, 7.6f, 7.6f, 0.8f, 1.1f, color);
        rout(a, 8.4f, 4.2f, 11.8f, 7.6f, 0.8f, 1.1f, color);
        rout(a, 4.2f, 8.4f, 7.6f, 11.8f, 0.8f, 1.1f, color);
        rout(a, 8.4f, 8.4f, 11.8f, 11.8f, 0.8f, 1.1f, color);
        break;
    case IconId::MoreInvert:
        dashed_frame(a, color);
        a.rr(4.6f, 4.6f, 7.6f, 7.6f, 0.7f, accent);
        a.rr(8.6f, 8.6f, 11.6f, 11.6f, 0.7f, accent);
        rout(a, 8.5f, 4.5f, 11.7f, 7.7f, 0.8f, 1.0f, color);
        rout(a, 4.5f, 8.5f, 7.7f, 11.7f, 0.8f, 1.0f, color);
        break;
    case IconId::MoreProperties:
        // Legacy More/Properties icon kept in sync with the refined wrench outline.
        a.ln(3.2f, 12.8f, 8.4f, 7.6f, 1.3f, color);
        a.ln(4.6f, 13.4f, 9.8f, 8.2f, 1.3f, color);
        a.ln(3.2f, 12.8f, 4.6f, 13.4f, 1.3f, color);
        a.cring(10.6f, 5.4f, 2.9f, 1.3f, color);
        break;
    case IconId::MoreOptions:
        a.cring(8.0f, 8.0f, 4.8f, 1.3f, color);
        for (int i = 0; i < 8; ++i) {
            const float ang = i * kPi / 4.0f;
            const float c0 = std::cos(ang), s0 = std::sin(ang);
            a.ln(8.0f + c0 * 5.0f, 8.0f + s0 * 5.0f, 8.0f + c0 * 6.6f, 8.0f + s0 * 6.6f, 1.5f, color);
        }
        a.disc(8.0f, 8.0f, 1.8f, accent);
        break;
    case IconId::CmdSort:
        a.ln(5.4f, 12.4f, 5.4f, 3.8f, 1.25f, color);
        a.ln(3.5f, 5.7f, 5.4f, 3.8f, 1.25f, color);
        a.ln(7.3f, 5.7f, 5.4f, 3.8f, 1.25f, color);
        a.ln(10.6f, 3.6f, 10.6f, 12.2f, 1.25f, accent);
        a.ln(8.7f, 10.3f, 10.6f, 12.2f, 1.25f, accent);
        a.ln(12.5f, 10.3f, 10.6f, 12.2f, 1.25f, accent);
        break;
    case IconId::CtxView:
        // Win11 View: 2x2 rounded-square grid outline.
        for (int r = 0; r < 2; ++r) {
            for (int c = 0; c < 2; ++c) {
                const float l = c ? 8.9f : 2.5f, t = r ? 8.9f : 2.5f;
                rout(a, l, t, l + 4.6f, t + 4.6f, 1.0f, 1.25f, color);
            }
        }
        break;
    case IconId::CtxSort:
        // Win11 Sort by: thin dark up arrow + accent-blue down arrow.
        a.ln(5.2f, 12.4f, 5.2f, 3.8f, 1.25f, color);
        a.ln(3.3f, 5.7f, 5.2f, 3.8f, 1.25f, color);
        a.ln(7.1f, 5.7f, 5.2f, 3.8f, 1.25f, color);
        a.ln(10.8f, 3.6f, 10.8f, 12.2f, 1.25f, accent);
        a.ln(8.9f, 10.3f, 10.8f, 12.2f, 1.25f, accent);
        a.ln(12.7f, 10.3f, 10.8f, 12.2f, 1.25f, accent);
        break;
    case IconId::CtxGroup:
        // Win11 Group by: accent bracket/section marker left + three dark lines.
        a.ln(2.6f, 3.2f, 2.6f, 12.8f, 1.4f, accent);
        a.ln(2.6f, 3.2f, 4.5f, 3.2f, 1.4f, accent);
        a.ln(2.6f, 12.8f, 4.5f, 12.8f, 1.4f, accent);
        for (float yy : { 4.4f, 8.0f, 11.6f })
            a.ln(6.2f, yy, 13.4f, yy, 1.3f, color);
        break;
    case IconId::CtxUndo: {
        // Win11 Undo Delete: curved undo arrow in accent blue.
        const float pts[][2] = { { 4.8f, 4.8f }, { 8.8f, 4.8f }, { 10.4f, 4.9f },
                                 { 11.5f, 5.7f }, { 12.0f, 7.0f }, { 12.2f, 8.6f },
                                 { 12.2f, 12.0f } };
        for (int i = 0; i + 1 < static_cast<int>(sizeof(pts) / sizeof(pts[0])); ++i)
            a.ln(pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], 1.5f, accent);
        a.ln(4.8f, 4.8f, 6.8f, 2.8f, 1.5f, accent);
        a.ln(4.8f, 4.8f, 6.8f, 6.8f, 1.5f, accent);
        break;
    }
    case IconId::CtxNew:
        // Win11 New: dark circle outline with accent-blue plus.
        a.cring(8.0f, 8.0f, 4.8f, 1.4f, color);
        a.ln(8.0f, 5.5f, 8.0f, 10.5f, 1.4f, accent);
        a.ln(5.5f, 8.0f, 10.5f, 8.0f, 1.4f, accent);
        break;
    case IconId::CtxProperties: {
        // Win11 Properties: wrench outline (open jaw + slim diagonal handle).
        a.ln(3.0f, 12.8f, 8.2f, 7.6f, 1.3f, color);
        a.ln(4.4f, 13.4f, 9.6f, 8.2f, 1.3f, color);
        a.ln(3.0f, 12.8f, 4.4f, 13.4f, 1.3f, color);
        const float cx = 10.6f, cy = 5.4f, rr = 2.9f;
        float px = cx + rr * std::cos(20.0f * kPi / 180.0f);
        float py = cy + rr * std::sin(20.0f * kPi / 180.0f);
        for (int deg = 40; deg <= 300; deg += 20) {
            const float ang = deg * kPi / 180.0f;
            const float nx = cx + rr * std::cos(ang), ny = cy + rr * std::sin(ang);
            a.ln(px, py, nx, ny, 1.3f, color);
            px = nx;
            py = ny;
        }
        break;
    }
    case IconId::CtxTerminal:
        // Win11 Open in Terminal: dark terminal rectangle with >_ prompt.
        a.rr(1.8f, 2.8f, 14.2f, 13.2f, 1.2f, RGB(30, 30, 30));
        a.ln(4.2f, 5.8f, 6.8f, 8.0f, 1.4f, accent);
        a.ln(6.8f, 8.0f, 4.2f, 10.2f, 1.4f, accent);
        a.fr(8.2f, 9.3f, 11.8f, 10.4f, accent);
        break;
    case IconId::CtxShowMore:
        // Win11 Show more options: two overlapping rounded windows + accent plus badge.
        rout(a, 2.4f, 2.6f, 10.0f, 10.0f, 1.4f, 1.25f, color);
        rout(a, 5.6f, 5.6f, 13.2f, 13.2f, 1.4f, 1.25f, color);
        a.rr(9.2f, 9.2f, 13.8f, 13.8f, 1.4f, accent);
        a.ln(11.5f, 10.4f, 11.5f, 12.6f, 1.4f, kWhite);
        a.ln(10.4f, 11.5f, 12.6f, 11.5f, 1.4f, kWhite);
        break;
    case IconId::CtxRefresh: {
        // Win11 Refresh: circular arrow outline with accent arrowhead.
        const float cx = 8.0f, cy = 8.0f, rr = 4.3f;
        float px = cx + rr * std::cos(40.0f * kPi / 180.0f);
        float py = cy + rr * std::sin(40.0f * kPi / 180.0f);
        for (int deg = 65; deg <= 330; deg += 25) {
            const float ang = deg * kPi / 180.0f;
            const float nx = cx + rr * std::cos(ang), ny = cy + rr * std::sin(ang);
            a.ln(px, py, nx, ny, 1.35f, color);
            px = nx;
            py = ny;
        }
        a.ln(px, py, px + 2.3f, py - 0.6f, 1.35f, accent);
        a.ln(px, py, px + 0.6f, py - 2.3f, 1.35f, accent);
        break;
    }
    case IconId::CtxOpen:
        // Win11 Open: window outline + accent open arrow.
        rout(a, 2.4f, 3.0f, 13.6f, 13.0f, 1.6f, 1.3f, color);
        a.ln(6.2f, 9.8f, 10.4f, 5.6f, 1.4f, accent);
        a.ln(7.6f, 5.6f, 10.4f, 5.6f, 1.4f, accent);
        a.ln(10.4f, 5.6f, 10.4f, 8.4f, 1.4f, accent);
        break;
    case IconId::CtxOpenWith:
        // Win11 Open with: window outline + accent plus badge.
        rout(a, 2.4f, 3.0f, 13.6f, 13.0f, 1.6f, 1.3f, color);
        a.ln(10.8f, 7.6f, 10.8f, 11.2f, 1.4f, accent);
        a.ln(9.0f, 9.4f, 12.6f, 9.4f, 1.4f, accent);
        break;
    case IconId::CmdMore:
        a.disc(3.8f, 8.0f, 1.5f, color);
        a.disc(8.0f, 8.0f, 1.5f, color);
        a.disc(12.2f, 8.0f, 1.5f, color);
        break;
    case IconId::ContextExtract:
        a.ln(2.0f, 5.6f, 2.0f, 13.0f, 1.3f, color);
        a.ln(2.0f, 5.6f, 6.2f, 5.6f, 1.3f, color);
        a.ln(6.2f, 5.6f, 7.2f, 4.4f, 1.3f, color);
        a.ln(7.2f, 4.4f, 9.6f, 4.4f, 1.3f, color);
        a.ln(2.0f, 13.0f, 8.4f, 13.0f, 1.3f, color);
        a.disc(11.2f, 9.8f, 3.8f, accent);
        a.tri_right(12.6f, 9.8f, 9.6f, 1.9f, kWhite);
        break;
    case IconId::CmdCut:
        a.cring(4.6f, 11.6f, 2.0f, 1.3f, color);
        a.cring(11.4f, 11.6f, 2.0f, 1.3f, color);
        a.ln(5.8f, 10.3f, 11.2f, 3.0f, 1.4f, accent);
        a.ln(10.2f, 10.3f, 4.8f, 3.0f, 1.4f, accent);
        break;
    case IconId::CmdCopy:
        rout(a, 2.8f, 2.8f, 9.8f, 9.8f, 1.4f, th, color);
        rout(a, 6.2f, 6.2f, 13.2f, 13.2f, 1.4f, th, accent);
        break;
    case IconId::CmdPaste:
        rout(a, 3.4f, 3.8f, 12.6f, 14.0f, 1.4f, th, color);
        a.rr(5.8f, 2.2f, 10.2f, 4.4f, 0.8f, color);
        a.fr(6.2f, 6.8f, 9.8f, 7.5f, color);
        a.fr(6.2f, 8.8f, 9.8f, 9.5f, color);
        a.fr(6.2f, 10.8f, 8.4f, 11.5f, color);
        break;
    case IconId::CmdRename:
        rout(a, 2.6f, 3.4f, 13.4f, 12.6f, 1.6f, th, color);
        a.text_in(5.0f, 5.0f, 9.8f, 11.2f, L"A", color, fonts, 0.62f);
        a.ln(10.8f, 5.0f, 10.8f, 11.0f, 1.4f, accent);
        break;
    case IconId::CmdShare:
    case IconId::ContextShare:
        a.ln(3.0f, 8.6f, 3.0f, 13.2f, 1.3f, color);
        a.ln(3.0f, 13.2f, 13.0f, 13.2f, 1.3f, color);
        a.ln(13.0f, 13.2f, 13.0f, 8.6f, 1.3f, color);
        a.ln(5.6f, 9.6f, 11.4f, 3.8f, 1.4f, accent);
        a.ln(8.2f, 3.8f, 11.4f, 3.8f, 1.4f, accent);
        a.ln(11.4f, 3.8f, 11.4f, 7.0f, 1.4f, accent);
        break;
    case IconId::CmdDelete:
        a.ln(3.2f, 5.0f, 12.8f, 5.0f, 1.4f, color);
        a.ln(6.0f, 5.0f, 6.4f, 3.0f, 1.3f, color);
        a.ln(6.4f, 3.0f, 9.6f, 3.0f, 1.3f, color);
        a.ln(9.6f, 3.0f, 10.0f, 5.0f, 1.3f, color);
        a.ln(4.4f, 5.4f, 5.4f, 13.6f, 1.4f, color);
        a.ln(5.4f, 13.6f, 10.6f, 13.6f, 1.4f, color);
        a.ln(10.6f, 13.6f, 11.6f, 5.4f, 1.4f, color);
        a.ln(6.8f, 7.6f, 7.2f, 11.6f, 1.2f, color);
        a.ln(9.2f, 7.6f, 8.8f, 11.6f, 1.2f, color);
        break;
    case IconId::ContextRunAsAdmin:
        a.ln(8.0f, 2.2f, 12.8f, 4.2f, 1.4f, accent);
        a.ln(12.8f, 4.2f, 12.4f, 9.6f, 1.4f, accent);
        a.ln(12.4f, 9.6f, 8.0f, 13.6f, 1.4f, accent);
        a.ln(8.0f, 13.6f, 3.6f, 9.6f, 1.4f, accent);
        a.ln(3.6f, 9.6f, 3.2f, 4.2f, 1.4f, accent);
        a.ln(3.2f, 4.2f, 8.0f, 2.2f, 1.4f, accent);
        a.rr(4.8f, 5.0f, 7.6f, 8.0f, 0.6f, RGB(232, 178, 48));
        a.rr(8.4f, 5.0f, 11.2f, 8.0f, 0.6f, RGB(232, 178, 48));
        a.rr(4.8f, 8.8f, 11.2f, 10.8f, 0.6f, RGB(232, 178, 48));
        break;
    case IconId::ContextPin:
    case IconId::PinIcon:
        a.cring(10.2f, 5.2f, 2.2f, 1.2f, color);
        a.ln(8.8f, 6.8f, 3.2f, 12.8f, 1.3f, color);
        a.ln(6.2f, 4.6f, 10.4f, 8.8f, 1.3f, color);
        break;
    case IconId::ContextTerminal:
        a.rr(1.8f, 3.0f, 14.2f, 13.0f, 1.8f, RGB(30, 30, 30));
        a.ln(4.0f, 6.0f, 6.6f, 8.0f, 1.4f, accent);
        a.ln(6.6f, 8.0f, 4.0f, 10.0f, 1.4f, accent);
        a.fr(8.2f, 9.4f, 11.8f, 10.3f, accent);
        break;
    case IconId::ContextOpenNew:
        rout(a, 2.4f, 2.8f, 9.4f, 9.8f, 1.4f, th, color);
        a.rr(6.6f, 6.6f, 13.4f, 13.4f, 1.4f, accent);
        a.ln(10.0f, 8.3f, 10.0f, 11.7f, 1.3f, kWhite);
        a.ln(8.3f, 10.0f, 11.7f, 10.0f, 1.3f, kWhite);
        break;
    case IconId::ContextPrint:
        rout(a, 4.4f, 2.4f, 11.6f, 5.8f, 0.8f, 1.1f, color);
        rout(a, 2.4f, 5.8f, 13.6f, 10.8f, 1.4f, th, color);
        rout(a, 4.6f, 9.6f, 11.4f, 13.6f, 0.8f, 1.1f, color);
        a.disc(11.2f, 7.4f, 0.8f, accent);
        break;
    case IconId::ContextShield: {
        const float pts[][2] = { { 8.0f, 2.2f }, { 12.8f, 4.2f }, { 12.4f, 9.6f }, { 8.0f, 13.6f },
                                  { 3.6f, 9.6f }, { 3.2f, 4.2f } };
        for (int i = 0; i < 6; ++i)
            a.ln(pts[i][0], pts[i][1], pts[(i + 1) % 6][0], pts[(i + 1) % 6][1], 1.4f, accent);
        a.rr(5.0f, 4.6f, 11.0f, 7.8f, 0.8f, blend_color(accent, RGB(255, 255, 255), 0.35));
        a.tri_right(9.8f, 8.8f, 6.2f, 2.0f, blend_color(accent, RGB(255, 255, 255), 0.35));
        break;
    }
    case IconId::ContextNewFolder:
        manila_folder(a, 2.0f, 3.4f, 12.4f, 12.2f);
        a.disc(11.6f, 11.6f, 3.6f, accent);
        a.ln(11.6f, 9.8f, 11.6f, 13.4f, 1.4f, kWhite);
        a.ln(9.8f, 11.6f, 13.4f, 11.6f, 1.4f, kWhite);
        break;
    case IconId::ChevronRight:
        a.ln(5.8f, 3.8f, 10.0f, 8.0f, th + 0.2f, color);
        a.ln(10.0f, 8.0f, 5.8f, 12.2f, th + 0.2f, color);
        break;
    case IconId::CheckMark:
        a.ln(3.2f, 8.4f, 6.4f, 11.6f, 1.6f, color);
        a.ln(6.4f, 11.6f, 12.8f, 4.4f, 1.6f, color);
        break;
    case IconId::AddressChevron:
        a.ln(6.2f, 4.2f, 10.0f, 8.0f, 1.1f, color);
        a.ln(10.0f, 8.0f, 6.2f, 11.8f, 1.1f, color);
        break;
    case IconId::Magnifier:
        a.cring(6.8f, 6.8f, 4.2f, 1.3f, color);
        a.ln(9.8f, 9.8f, 13.6f, 13.6f, 1.6f, color);
        break;
    case IconId::CloseIcon:
        a.ln(4.0f, 4.0f, 12.0f, 12.0f, 1.3f, color);
        a.ln(12.0f, 4.0f, 4.0f, 12.0f, 1.3f, color);
        break;
    case IconId::NewTabPlus:
        a.ln(8.0f, 3.6f, 8.0f, 12.4f, 1.4f, color);
        a.ln(3.6f, 8.0f, 12.4f, 8.0f, 1.4f, color);
        break;
    default:
        break;
    }
}

}  // namespace

void draw_icon(Canvas& c, IconId id, int x, int y, int size, COLORREF color, COLORREF accent,
               const Fonts* fonts)
{
    if (id == IconId::None || size <= 0)
        return;
    const std::wstring key = L"ui|" + std::to_wstring(static_cast<int>(id)) + L"|" +
                             std::to_wstring(size) + L"|" + std::to_wstring(color) + L"|" +
                             std::to_wstring(accent) + L"|" + (fonts ? L"1" : L"0");
    const CachedIconImage* img = cached_vector_icon(
        key, size, [&](Canvas& oc, int dev, int ss) {
            draw_icon_art(oc, ss, id, 0, 0, dev, color, accent, fonts);
        });
    if (!img || img->pixels.empty()) {
        draw_icon_art(c, 1, id, x, y, size, color, accent, fonts);
        return;
    }
    c.blend_premul(x, y, size, size, img->pixels.data(), size * 4);
}

void draw_file_icon_art(Canvas& c, int ss, const core::FileEntry& entry, int x, int y, int size,
                        const Fonts* fonts)
{
    if (size <= 0)
        return;
    Art a{ c, x, y, size, ss };
    if (entry.is_dir) {
        const std::wstring ext = core::extension_lower(entry.name);
        if (ext == L".zip" || ext == L".7z" || ext == L".rar")
            purple_zip(a, 2.0f, 2.0f, 14.0f, 14.0f);
        else
            manila_folder(a, 1.6f, 3.2f, 14.4f, 13.6f);
        return;
    }
    const std::wstring ext = core::extension_lower(entry.name);
    if (entry.is_image) {
        // Blue slate photo with layered frame (reference JPG tile art).
        a.rr(1.4f, 2.6f, 14.6f, 13.4f, 1.6f, RGB(47, 83, 117));
        a.rr(2.6f, 3.8f, 13.4f, 12.2f, 1.0f, RGB(60, 98, 137));
        a.box(4.2f, 5.2f, 11.8f, 11.0f, 0.5f, RGB(60, 98, 137), RGB(196, 184, 130));
        return;
    }
    if (core::is_video_file(entry.name)) {
        a.rr(2.0f, 4.0f, 14.0f, 12.0f, 1.6f, RGB(56, 77, 120));
        a.tri_right(10.2f, 8.0f, 6.8f, 4.2f, RGB(244, 246, 250));
        return;
    }
    if (core::is_audio_file(entry.name)) {
        a.rr(2.0f, 3.2f, 14.0f, 13.4f, 1.6f, RGB(80, 104, 150));
        a.disc(6.6f, 10.6f, 1.7f, RGB(244, 246, 250));
        a.ln(8.0f, 10.6f, 8.0f, 5.0f, 1.3f, RGB(244, 246, 250));
        a.ln(8.0f, 5.0f, 11.2f, 5.8f, 1.3f, RGB(244, 246, 250));
        return;
    }
    if (ext == L".exe" || ext == L".msi" || ext == L".com") {
        spiral_notepad(a);
        return;
    }
    if (ext == L".lnk" || ext == L".url") {
        a.box(3.0f, 3.0f, 13.2f, 13.2f, 1.8f, kWhite, kPageEdge);
        a.ln(5.6f, 10.4f, 11.2f, 4.8f, 1.7f, RGB(37, 104, 156));
        a.ln(8.2f, 4.8f, 11.2f, 4.8f, 1.7f, RGB(37, 104, 156));
        a.ln(11.2f, 4.8f, 11.2f, 7.8f, 1.7f, RGB(37, 104, 156));
        return;
    }
    if (ext == L".zip" || ext == L".7z" || ext == L".rar") {
        purple_zip(a, 2.0f, 2.0f, 14.0f, 14.0f);
        return;
    }
    page(a);
    if (ext == L".pdf") {
        a.rr(3.6f, 7.4f, 12.4f, 11.6f, 0.8f, RGB(155, 25, 35));
        a.text_in(3.8f, 7.5f, 12.2f, 11.5f, L"PDF", kWhite, fonts, 0.24f);
    } else if (ext == L".md") {
        a.rr(7.2f, 4.8f, 8.8f, 9.0f, 0.4f, RGB(84, 121, 137));
        a.tri_left(5.2f, 9.0f, 7.2f, 2.4f, RGB(84, 121, 137));
        a.tri_right(10.8f, 9.0f, 7.0f, 2.4f, RGB(84, 121, 137));
        a.tri_right(10.8f, 9.0f, 8.0f, 0.0f, RGB(84, 121, 137));
    } else if (ext == L".txt" || ext == L".log" || ext == L".ini" || ext == L".cfg") {
        page_lines(a, RGB(150, 156, 164));
    } else if (ext == L".xlsx" || ext == L".xls" || ext == L".csv") {
        for (int i = 0; i < 3; ++i)
            a.fr(5.4f, 5.2f + i * 1.7f, 9.6f, 5.9f + i * 1.7f, RGB(156, 174, 164));
        badge_letter(a, 7.2f, 7.0f, 13.6f, 13.6f, L"X", kBadgeGreen, fonts);
    } else if (ext == L".docx" || ext == L".doc") {
        badge_letter(a, 6.8f, 6.8f, 13.6f, 13.6f, L"W", kBadgeBlue, fonts);
    } else if (ext == L".pptx" || ext == L".ppt") {
        badge_letter(a, 6.8f, 6.8f, 13.6f, 13.6f, L"P", kBadgeOrange, fonts);
    } else if (ext == L".accdb" || ext == L".mdb") {
        badge_letter(a, 6.8f, 6.8f, 13.6f, 13.6f, L"A", kBadgeRed, fonts);
    } else {
        page_lines(a, RGB(150, 156, 164));
    }
}

void draw_file_icon_fallback(Canvas& c, const core::FileEntry& entry, int x, int y, int size,
                             const Fonts* fonts)
{
    if (size <= 0)
        return;
    const std::wstring ext = core::extension_lower(entry.name);
    std::wstring kind;
    if (entry.is_dir) {
        kind = (ext == L".zip" || ext == L".7z" || ext == L".rar") ? L"dirzip" : L"dir";
    } else if (entry.is_image) {
        kind = L"img";
    } else if (ext == L".exe" || ext == L".msi" || ext == L".com") {
        kind = L"exe";
    } else if (ext == L".lnk" || ext == L".url") {
        kind = L"lnk";
    } else if (ext == L".zip" || ext == L".7z" || ext == L".rar") {
        kind = L"zip";
    } else if (ext == L".pdf") {
        kind = L"pdf";
    } else if (ext == L".md") {
        kind = L"md";
    } else if (ext == L".txt" || ext == L".log" || ext == L".ini" || ext == L".cfg") {
        kind = L"txt";
    } else if (ext == L".xlsx" || ext == L".xls" || ext == L".csv") {
        kind = L"xlsx";
    } else if (ext == L".docx" || ext == L".doc") {
        kind = L"docx";
    } else if (ext == L".pptx" || ext == L".ppt") {
        kind = L"pptx";
    } else if (ext == L".accdb" || ext == L".mdb") {
        kind = L"accdb";
    } else {
        kind = L"generic";
    }
    const std::wstring key = L"file|" + kind + L"|" + std::to_wstring(size) + L"|" +
                             (fonts ? L"1" : L"0");
    const CachedIconImage* img = cached_vector_icon(
        key, size, [&](Canvas& oc, int dev, int ss) {
            draw_file_icon_art(oc, ss, entry, 0, 0, dev, fonts);
        });
    if (!img || img->pixels.empty()) {
        draw_file_icon_art(c, 1, entry, x, y, size, fonts);
        return;
    }
    c.blend_premul(x, y, size, size, img->pixels.data(), size * 4);
}

void draw_windows_badge(Canvas& c, int x, int y, int size, COLORREF square_color)
{
    if (size <= 2)
        return;
    const int gap = std::max(1, size / 8);
    const int cell = std::max(1, (size - gap) / 2);
    c.fill_rect(x, y, x + cell, y + cell, square_color);
    c.fill_rect(x + cell + gap, y, x + cell + gap + cell, y + cell, square_color);
    c.fill_rect(x, y + cell + gap, x + cell, y + cell + gap + cell, square_color);
    c.fill_rect(x + cell + gap, y + cell + gap, x + cell + gap + cell, y + cell + gap + cell, square_color);
}

void draw_pc_icon_art(Canvas& c, int ss, int x, int y, int size)
{
    Art a{ c, x, y, size, ss };
    const COLORREF top = RGB(64, 137, 163);
    const COLORREF bottom = RGB(37, 80, 107);
    a.rr(1.2f, 2.2f, 14.8f, 11.8f, 1.8f, top);
    a.rr(1.4f, 6.0f, 14.6f, 11.8f, 1.6f, bottom);
    a.rr(2.6f, 3.6f, 13.4f, 9.2f, 0.8f, RGB(92, 166, 190));
    a.rr(3.4f, 4.4f, 12.6f, 8.4f, 0.6f, RGB(170, 214, 226));
    a.fr(6.4f, 12.0f, 9.6f, 13.6f, bottom);
    a.fr(4.2f, 13.4f, 11.8f, 14.6f, bottom);
}

void draw_pc_icon(Canvas& c, int x, int y, int size)
{
    if (size <= 0)
        return;
    const std::wstring key = L"pc|" + std::to_wstring(size);
    const CachedIconImage* img = cached_vector_icon(
        key, size, [&](Canvas& oc, int dev, int ss) { draw_pc_icon_art(oc, ss, 0, 0, dev); });
    if (!img || img->pixels.empty()) {
        draw_pc_icon_art(c, 1, x, y, size);
        return;
    }
    c.blend_premul(x, y, size, size, img->pixels.data(), size * 4);
}

void draw_user_icon_art(Canvas& c, int ss, int x, int y, int size)
{
    Art a{ c, x, y, size, ss };
    // Dark portrait-style avatar thumbnail like the reference home row.
    a.rr(1.4f, 1.6f, 14.6f, 14.6f, 2.2f, RGB(54, 62, 72));
    a.rr(2.4f, 2.6f, 13.6f, 13.6f, 1.6f, RGB(84, 96, 108));
    a.disc(8.0f, 6.4f, 2.6f, RGB(206, 190, 174));
    a.rr(3.4f, 9.4f, 12.6f, 15.2f, 2.6f, RGB(48, 72, 96));
}

void draw_user_icon(Canvas& c, int x, int y, int size, COLORREF primary, COLORREF accent)
{
    (void)primary;
    (void)accent;
    if (size <= 0)
        return;
    const std::wstring key = L"user|" + std::to_wstring(size);
    const CachedIconImage* img = cached_vector_icon(
        key, size, [&](Canvas& oc, int dev, int ss) { draw_user_icon_art(oc, ss, 0, 0, dev); });
    if (!img || img->pixels.empty()) {
        draw_user_icon_art(c, 1, x, y, size);
        return;
    }
    c.blend_premul(x, y, size, size, img->pixels.data(), size * 4);
}

void draw_quick_access_icon_art(Canvas& c, int ss, int folder_kind, int x, int y, int size)
{
    if (size <= 0)
        return;
    Art a{ c, x, y, size, ss };
    switch (folder_kind) {
    case 0: {  // Desktop: blue-teal monitor with two small squares.
        const COLORREF c1 = RGB(64, 137, 163), c2 = RGB(37, 80, 107);
        a.rr(1.2f, 2.4f, 14.8f, 11.4f, 1.6f, c1);
        a.rr(1.6f, 6.0f, 14.4f, 11.4f, 1.4f, c2);
        a.rr(2.8f, 3.8f, 13.2f, 9.2f, 0.6f, RGB(126, 186, 204));
        a.fr(3.8f, 5.0f, 6.6f, 6.6f, kWhite);
        a.fr(9.4f, 5.0f, 12.2f, 6.6f, kWhite);
        a.fr(6.6f, 11.6f, 9.4f, 13.4f, c2);
        a.fr(4.4f, 13.2f, 11.6f, 14.4f, c2);
        break;
    }
    case 1: {  // Downloads: green-teal down arrow over a base line.
        a.ln(8.0f, 2.2f, 8.0f, 9.8f, 2.4f, RGB(60, 145, 134));
        a.tri_left(4.8f, 8.6f, 8.0f, 0.0f, RGB(60, 145, 134));
        a.tri_left(4.8f, 8.6f, 8.0f, 3.0f, RGB(86, 169, 133));
        a.fr(3.0f, 12.8f, 13.0f, 14.2f, RGB(60, 145, 134));
        break;
    }
    case 2:  // Documents: slate page with 3 white lines.
        a.rr(3.4f, 1.8f, 12.6f, 14.2f, 1.4f, RGB(111, 134, 160));
        a.rr(4.6f, 3.0f, 11.4f, 13.0f, 0.6f, RGB(232, 235, 238));
        for (float yy : { 5.4f, 8.0f, 10.6f })
            a.fr(5.8f, yy, 10.2f, yy + 0.9f, RGB(111, 134, 160));
        break;
    case 3:  // Pictures: blue rounded square with mountain + sun.
        a.rr(1.8f, 2.2f, 14.2f, 13.8f, 2.0f, RGB(55, 124, 164));
        a.disc(10.8f, 5.4f, 1.3f, RGB(250, 236, 176));
        a.tri_left(4.2f, 11.4f, 8.4f, 3.0f, kWhite);
        a.tri_left(8.8f, 11.4f, 12.6f, 2.2f, RGB(214, 232, 242));
        a.fr(2.4f, 11.2f, 13.6f, 13.4f, RGB(55, 124, 164));
        break;
    case 4:  // Music: terracotta circle with white eighth note.
        a.disc(8.0f, 8.0f, 6.6f, RGB(177, 121, 107));
        a.rr(9.0f, 4.0f, 10.4f, 10.2f, 0.4f, kWhite);
        a.fr(6.6f, 4.0f, 10.4f, 5.2f, kWhite);
        a.disc(6.6f, 10.2f, 1.9f, kWhite);
        break;
    case 5:  // Videos: purple film strip with white play triangle.
        a.rr(1.8f, 3.0f, 14.2f, 13.2f, 1.6f, RGB(116, 79, 168));
        a.rr(2.2f, 6.2f, 13.8f, 10.0f, 0.6f, RGB(141, 106, 181));
        for (float yy : { 4.4f, 11.0f }) {
            for (float xx : { 3.6f, 6.2f, 8.8f, 11.4f })
                a.fr(xx, yy, xx + 1.2f, yy + 1.2f, kWhite);
        }
        a.tri_right(10.4f, 8.1f, 6.2f, 1.9f, kWhite);
        break;
    default:
        manila_folder(a, 2.2f, 4.0f, 13.8f, 12.8f);
        break;
    }
}

void draw_quick_access_icon(Canvas& c, int folder_kind, int x, int y, int size)
{
    if (size <= 0)
        return;
    const std::wstring key = L"quick|" + std::to_wstring(folder_kind) + L"|" + std::to_wstring(size);
    const CachedIconImage* img = cached_vector_icon(
        key, size, [&](Canvas& oc, int dev, int ss) {
            draw_quick_access_icon_art(oc, ss, folder_kind, 0, 0, dev);
        });
    if (!img || img->pixels.empty()) {
        draw_quick_access_icon_art(c, 1, folder_kind, x, y, size);
        return;
    }
    c.blend_premul(x, y, size, size, img->pixels.data(), size * 4);
}

void draw_drive_box(Canvas& c, int x, int y, int w, int h, COLORREF led)
{
    if (w <= 0 || h <= 0)
        return;
    const int radius = std::max(2, h / 4);
    c.round_fill(x, y, x + w, y + h, radius, RGB(70, 70, 70));
    const int top_h = std::max(2, h / 2);
    c.round_fill(x, y, x + w, y + top_h + radius / 2, radius, RGB(94, 94, 94));
    c.fill_rect(x + 1, y + top_h + radius / 2 - 1, x + w - 1, y + h - 1, RGB(64, 64, 64));
    c.fill_rect(x + 2, y + top_h - 1, x + w - 2, y + top_h, RGB(50, 50, 50));
    const int lr = std::max(1, h / 9);
    c.fill_circle(x + w / 5, y + h - std::max(lr + 2, h / 4), lr, led);
}

void draw_drive_icon(Canvas& c, int x, int y, int w, int h, bool windows_badge, COLORREF led)
{
    if (windows_badge) {
        const int badge = std::max(8, static_cast<int>(std::lround(h * 0.64)));
        draw_windows_badge(c, x + w / 5, y - badge + std::max(2, h / 5), badge, RGB(62, 135, 173));
    }
    draw_drive_box(c, x, y, w, h, led);
}

}  // namespace ui
