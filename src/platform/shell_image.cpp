#include "shell_image.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <commoncontrols.h>

#include "core/model.h"

namespace platform::shell_image {

namespace {

// IImageList ({46EB5926-582E-4017-9FDF-E8998DAA0950}); kept local so we do not depend on
// a uuid library symbol for SHGetImageList.
const GUID kIidImageList = { 0x46eb5926, 0x582e, 0x4017, { 0x9f, 0xdf, 0xe8, 0x99, 0x8d, 0xaa, 0x09, 0x50 } };

// Shell icon/thumbnail extraction is not reliably re-entrant across freshly created worker
// STA threads (concurrent first calls can drop shortcut overlays or return generic icons), so
// serialize the shell calls; the image conversion runs inside the lock and is cheap.
std::mutex& shell_call_mutex()
{
    static std::mutex mutex;
    return mutex;
}

struct ImageListBucket {
    int list;
    int native_px;
};

// System image list buckets by exact native icon size. Pick the smallest bucket whose native
// bitmap is >= the requested target so a 16/32 px icon is never stretched up to a large slot;
// larger sources are high-quality Lanczos-downscaled to the exact target pixel size.
ImageListBucket preferred_bucket(int px)
{
    if (px <= 16)
        return { SHIL_SMALL, 16 };
    if (px <= 32)
        return { SHIL_LARGE, 32 };
    if (px <= 48)
        return { SHIL_EXTRALARGE, 48 };
    return { SHIL_JUMBO, 256 };
}

uint32_t premultiply(uint32_t p)
{
    const uint32_t a = p >> 24;
    if (a == 0)
        return 0;
    if (a == 255)
        return p;
    const uint32_t r = (((p >> 16) & 0xFF) * a + 127) / 255;
    const uint32_t g = (((p >> 8) & 0xFF) * a + 127) / 255;
    const uint32_t b = ((p & 0xFF) * a + 127) / 255;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

core::IconImage resize_premul(const core::IconImage& src, int dw, int dh)
{
    core::IconImage out;
    if (src.w <= 0 || src.h <= 0 || src.bgra.empty() || dw <= 0 || dh <= 0)
        return out;
    out.w = dw;
    out.h = dh;
    out.bgra.assign(static_cast<size_t>(dw) * static_cast<size_t>(dh), 0);
    const double sx = static_cast<double>(src.w) / dw;
    const double sy = static_cast<double>(src.h) / dh;
    for (int y = 0; y < dh; ++y) {
        const double fy = std::max(0.0, (y + 0.5) * sy - 0.5);
        const int y0 = std::min(src.h - 1, static_cast<int>(std::floor(fy)));
        const int y1 = std::min(src.h - 1, y0 + 1);
        const double ty = std::clamp(fy - y0, 0.0, 1.0);
        for (int x = 0; x < dw; ++x) {
            const double fx = std::max(0.0, (x + 0.5) * sx - 0.5);
            const int x0 = std::min(src.w - 1, static_cast<int>(std::floor(fx)));
            const int x1 = std::min(src.w - 1, x0 + 1);
            const double tx = std::clamp(fx - x0, 0.0, 1.0);
            const uint32_t p00 = src.bgra[static_cast<size_t>(y0) * src.w + x0];
            const uint32_t p10 = src.bgra[static_cast<size_t>(y0) * src.w + x1];
            const uint32_t p01 = src.bgra[static_cast<size_t>(y1) * src.w + x0];
            const uint32_t p11 = src.bgra[static_cast<size_t>(y1) * src.w + x1];
            auto ch = [&](int shift) {
                const double c00 = (p00 >> shift) & 0xFF;
                const double c10 = (p10 >> shift) & 0xFF;
                const double c01 = (p01 >> shift) & 0xFF;
                const double c11 = (p11 >> shift) & 0xFF;
                const double top = c00 + (c10 - c00) * tx;
                const double bot = c01 + (c11 - c01) * tx;
                return static_cast<uint32_t>(std::clamp(std::lround(top + (bot - top) * ty), 0L, 255L));
            };
            out.bgra[static_cast<size_t>(y) * dw + x] =
                (ch(24) << 24) | (ch(16) << 16) | (ch(8) << 8) | ch(0);
        }
    }
    return out;
}

double lanczos3(double x)
{
    x = std::fabs(x);
    if (x < 1e-9)
        return 1.0;
    if (x >= 3.0)
        return 0.0;
    const double pix = 3.14159265358979323846 * x;
    return (std::sin(pix) / pix) * (std::sin(pix / 3.0) / (pix / 3.0));
}

// Separable Lanczos-3 resampler on premultiplied RGBA with proper antialias support when
// downscaling. Used for shell icons (e.g. 256px system image list -> large-icon grid size).
core::IconImage resize_premul_lanczos(const core::IconImage& src, int dw, int dh)
{
    core::IconImage out;
    if (src.w <= 0 || src.h <= 0 || src.bgra.empty() || dw <= 0 || dh <= 0)
        return out;
    if (src.w == dw && src.h == dh)
        return src;
    struct F4 { double a = 0, r = 0, g = 0, b = 0; };
    auto unpack = [](uint32_t p) -> F4 {
        return F4{ double(p >> 24), double((p >> 16) & 0xFF), double((p >> 8) & 0xFF), double(p & 0xFF) };
    };
    struct Tap { int idx; double w; };
    auto build_taps = [](int src_n, int dst_n) {
        std::vector<std::vector<Tap>> taps(static_cast<size_t>(dst_n));
        const double scale = static_cast<double>(src_n) / static_cast<double>(dst_n);
        const double support = 3.0 * std::max(1.0, scale);
        for (int d = 0; d < dst_n; ++d) {
            const double center = (d + 0.5) * scale - 0.5;
            const int left = static_cast<int>(std::floor(center - support));
            const int right = static_cast<int>(std::ceil(center + support));
            double sum = 0.0;
            for (int s = left; s <= right; ++s) {
                const double w = lanczos3((s - center) / std::max(1.0, scale));
                taps[static_cast<size_t>(d)].push_back(Tap{ s, w });
                sum += w;
            }
            if (sum != 0.0)
                for (Tap& t : taps[static_cast<size_t>(d)])
                    t.w /= sum;
        }
        return taps;
    };
    const auto xtaps = build_taps(src.w, dw);
    const auto ytaps = build_taps(src.h, dh);
    std::vector<F4> tmp(static_cast<size_t>(dw) * static_cast<size_t>(src.h));
    for (int y = 0; y < src.h; ++y) {
        for (int x = 0; x < dw; ++x) {
            F4 acc;
            for (const Tap& t : xtaps[static_cast<size_t>(x)]) {
                const int sx = std::clamp(t.idx, 0, src.w - 1);
                const F4 p = unpack(src.bgra[static_cast<size_t>(y) * src.w + sx]);
                acc.a += p.a * t.w;
                acc.r += p.r * t.w;
                acc.g += p.g * t.w;
                acc.b += p.b * t.w;
            }
            tmp[static_cast<size_t>(y) * dw + x] = acc;
        }
    }
    out.w = dw;
    out.h = dh;
    out.bgra.assign(static_cast<size_t>(dw) * static_cast<size_t>(dh), 0);
    for (int y = 0; y < dh; ++y) {
        for (int x = 0; x < dw; ++x) {
            F4 acc;
            for (const Tap& t : ytaps[static_cast<size_t>(y)]) {
                const int sy = std::clamp(t.idx, 0, src.h - 1);
                const F4 p = tmp[static_cast<size_t>(sy) * dw + x];
                acc.a += p.a * t.w;
                acc.r += p.r * t.w;
                acc.g += p.g * t.w;
                acc.b += p.b * t.w;
            }
            const int a = std::clamp(static_cast<int>(std::lround(acc.a)), 0, 255);
            if (a <= 0) {
                out.bgra[static_cast<size_t>(y) * dw + x] = 0;
                continue;
            }
            const int r = std::clamp(static_cast<int>(std::lround(acc.r)), 0, a);
            const int g = std::clamp(static_cast<int>(std::lround(acc.g)), 0, a);
            const int b = std::clamp(static_cast<int>(std::lround(acc.b)), 0, a);
            out.bgra[static_cast<size_t>(y) * dw + x] =
                (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(r) << 16) |
                (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
        }
    }
    return out;
}

template <typename T>
void release_com(T*& ptr)
{
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

bool hicon_from_image_list(int image_list, int index, HICON& hicon)
{
    hicon = nullptr;
    IImageList* list = nullptr;
    if (FAILED(SHGetImageList(image_list, kIidImageList, reinterpret_cast<void**>(&list))) || !list)
        return false;
    const HRESULT hr = list->GetIcon(index, ILD_TRANSPARENT, &hicon);
    list->Release();
    if (FAILED(hr) || !hicon) {
        hicon = nullptr;
        return false;
    }
    return true;
}

}  // namespace

bool hicon_to_premul(HICON hicon, int px, core::IconImage& out)
{
    if (!hicon || px <= 0)
        return false;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = px;
    bi.bmiHeader.biHeight = -px;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (bmp && bits) {
        HGDIOBJ old = SelectObject(dc, bmp);
        memset(bits, 0, static_cast<size_t>(px) * static_cast<size_t>(px) * 4);
        DrawIconEx(dc, 0, 0, hicon, px, px, 0, nullptr, DI_NORMAL);
        GdiFlush();
        const uint32_t* pixels = static_cast<const uint32_t*>(bits);
        const size_t count = static_cast<size_t>(px) * static_cast<size_t>(px);
        bool any_alpha = false;
        for (size_t i = 0; i < count; ++i) {
            if ((pixels[i] >> 24) != 0) {
                any_alpha = true;
                break;
            }
        }
        out.w = px;
        out.h = px;
        out.bgra.assign(count, 0);
        if (any_alpha) {
            // DrawIconEx renders 32-bit icons as premultiplied BGRA.
            memcpy(out.bgra.data(), pixels, count * sizeof(uint32_t));
        } else {
            for (size_t i = 0; i < count; ++i) {
                const uint32_t v = pixels[i];
                out.bgra[i] = (v & 0x00FFFFFFu) ? (0xFF000000u | (v & 0x00FFFFFFu)) : 0u;
            }
        }
        ok = true;
        SelectObject(dc, old);
    }
    if (bmp)
        DeleteObject(bmp);
    DeleteDC(dc);
    return ok;
}

bool hbitmap_to_premul(HBITMAP hbmp, core::IconImage& out)
{
    if (!hbmp)
        return false;
    BITMAP bm{};
    if (GetObjectW(hbmp, sizeof(bm), &bm) == 0 || bm.bmWidth <= 0 || bm.bmHeight <= 0)
        return false;
    const int w = bm.bmWidth;
    const int h = bm.bmHeight;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    std::vector<uint32_t> raw(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    HDC screen = GetDC(nullptr);
    if (!screen)
        return false;
    const int lines = GetDIBits(screen, hbmp, 0, static_cast<UINT>(h), raw.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, screen);
    if (lines <= 0)
        return false;
    bool any_alpha = false;
    for (uint32_t p : raw) {
        if ((p >> 24) != 0) {
            any_alpha = true;
            break;
        }
    }
    out.w = w;
    out.h = h;
    out.bgra.assign(raw.size(), 0);
    if (any_alpha) {
        // Shell image factory bitmaps carry straight alpha; premultiply for source-over blits.
        for (size_t i = 0; i < raw.size(); ++i)
            out.bgra[i] = premultiply(raw[i]);
    } else {
        for (size_t i = 0; i < raw.size(); ++i) {
            const uint32_t v = raw[i];
            out.bgra[i] = (v & 0x00FFFFFFu) ? (0xFF000000u | (v & 0x00FFFFFFu)) : 0u;
        }
    }
    return true;
}

core::IconImage scale_to_fit(const core::IconImage& src, int max_px)
{
    if (src.w <= 0 || src.h <= 0 || max_px <= 0)
        return core::IconImage{};
    if (src.w <= max_px && src.h <= max_px)
        return src;
    const double scale = std::min(static_cast<double>(max_px) / src.w, static_cast<double>(max_px) / src.h);
    const int dw = std::max(1, static_cast<int>(std::lround(src.w * scale)));
    const int dh = std::max(1, static_cast<int>(std::lround(src.h * scale)));
    return resize_premul(src, dw, dh);
}

core::IconImage scale_square(const core::IconImage& src, int px)
{
    if (src.w == px && src.h == px)
        return src;
    return resize_premul_lanczos(src, px, px);
}

// Loads an image-list icon at its native size (16/32/48/256 px) and scales it to the exact
// requested pixel size with Lanczos instead of letting DrawIconEx/GDI stretch it.
bool hicon_to_premul_scaled(HICON hicon, int native_px, int px, core::IconImage& out)
{
    if (!hicon || native_px <= 0 || px <= 0)
        return false;
    core::IconImage native;
    if (!hicon_to_premul(hicon, native_px, native))
        return false;
    if (native_px == px) {
        out = std::move(native);
        return true;
    }
    out = resize_premul_lanczos(native, px, px);
    return out.w == px && out.h == px && !out.bgra.empty();
}

bool load_image_list_icon(int icon_index, int px, core::IconImage& out)
{
    if (px <= 0 || icon_index <= 0)
        return false;
    static const ImageListBucket kBuckets[] = {
        { SHIL_SMALL, 16 }, { SHIL_LARGE, 32 }, { SHIL_EXTRALARGE, 48 }, { SHIL_JUMBO, 256 }
    };
    const ImageListBucket pref = preferred_bucket(px);
    int order[4];
    int count = 0;
    // Prefer the bucket matching the target band, then try larger sources (downscale) before
    // smaller ones so we avoid upscaling whenever possible.
    for (const ImageListBucket& b : kBuckets)
        if (b.list == pref.list) {
            order[count++] = b.list;
            break;
        }
    for (const ImageListBucket& b : kBuckets)
        if (b.list != pref.list && b.native_px >= pref.native_px)
            order[count++] = b.list;
    for (const ImageListBucket& b : kBuckets)
        if (b.native_px < pref.native_px)
            order[count++] = b.list;
    for (int i = 0; i < count; ++i) {
        int native = 0;
        for (const ImageListBucket& b : kBuckets)
            if (b.list == order[i]) {
                native = b.native_px;
                break;
            }
        HICON hicon = nullptr;
        if (!hicon_from_image_list(order[i], icon_index, hicon))
            continue;
        const bool ok = hicon_to_premul_scaled(hicon, native, px, out);
        DestroyIcon(hicon);
        if (ok && out.w == px && out.h == px && !out.bgra.empty())
            return true;
    }
    return false;
}

bool shell_icon_from_path(const std::wstring& path, int px, bool link_overlay, core::IconImage& out)
{
    if (path.empty() || px <= 0)
        return false;
    std::lock_guard<std::mutex> lock(shell_call_mutex());
    if (link_overlay) {
        SHFILEINFOW sfi{};
        const DWORD flags = SHGFI_ICON | (px <= 20 ? SHGFI_SMALLICON : SHGFI_LARGEICON) |
                            SHGFI_LINKOVERLAY | SHGFI_ADDOVERLAYS;
        if (SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), flags) && sfi.hIcon) {
            const bool ok = hicon_to_premul_scaled(sfi.hIcon, px <= 20 ? 16 : 32, px, out);
            DestroyIcon(sfi.hIcon);
            if (ok)
                return true;
        }
    }

    // IShellItemImageFactory returns crisp large icons for apps, folders, drives and
    // registered file types without going through the 32 px system image list.
    IShellItem* item = nullptr;
    IShellItemImageFactory* factory = nullptr;
    HBITMAP hbmp = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_IShellItem,
                                              reinterpret_cast<void**>(&item))) &&
        item) {
        if (SUCCEEDED(item->QueryInterface(IID_IShellItemImageFactory, reinterpret_cast<void**>(&factory))) &&
            factory) {
            const SIZE sz{ px, px };
            if (SUCCEEDED(factory->GetImage(sz, SIIGBF_ICONONLY, &hbmp)) && hbmp) {
                core::IconImage native;
                if (hbitmap_to_premul(hbmp, native)) {
                    out = scale_square(native, px);
                    DeleteObject(hbmp);
                    release_com(factory);
                    release_com(item);
                    if (out.w == px && out.h == px && !out.bgra.empty())
                        return true;
                } else {
                    DeleteObject(hbmp);
                }
            }
        }
    }
    release_com(factory);
    release_com(item);

    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX) && sfi.iIcon) {
        if (load_image_list_icon(sfi.iIcon, px, out))
            return true;
    }
    SHFILEINFOW direct{};
    const UINT flags = SHGFI_ICON | (px <= 20 ? SHGFI_SMALLICON : SHGFI_LARGEICON);
    if (SHGetFileInfoW(path.c_str(), 0, &direct, sizeof(direct), flags) && direct.hIcon) {
        const bool ok = hicon_to_premul_scaled(direct.hIcon, px <= 20 ? 16 : 32, px, out);
        DestroyIcon(direct.hIcon);
        if (ok)
            return true;
    }
    return false;
}

bool shell_icon_from_extension(const std::wstring& name, int px, core::IconImage& out)
{
    if (px <= 0)
        return false;
    std::lock_guard<std::mutex> lock(shell_call_mutex());
    const std::wstring ext = core::extension_lower(name);
    const std::wstring probe = ext.empty() ? std::wstring(L"file") : (L"file" + ext);
    const DWORD attrs = FILE_ATTRIBUTE_NORMAL;
    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(probe.c_str(), attrs, &sfi, sizeof(sfi),
                       SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES) &&
        sfi.iIcon) {
        if (load_image_list_icon(sfi.iIcon, px, out))
            return true;
    }
    SHFILEINFOW direct{};
    const UINT flags = SHGFI_ICON | (px <= 20 ? SHGFI_SMALLICON : SHGFI_LARGEICON) | SHGFI_USEFILEATTRIBUTES;
    if (SHGetFileInfoW(probe.c_str(), attrs, &direct, sizeof(direct), flags) && direct.hIcon) {
        const bool ok = hicon_to_premul_scaled(direct.hIcon, px <= 20 ? 16 : 32, px, out);
        DestroyIcon(direct.hIcon);
        if (ok)
            return true;
    }
    return false;
}

bool shell_folder_icon(int px, core::IconImage& out)
{
    if (px <= 0)
        return false;
    std::lock_guard<std::mutex> lock(shell_call_mutex());
    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi),
                       SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES) &&
        sfi.iIcon) {
        if (load_image_list_icon(sfi.iIcon, px, out))
            return true;
    }
    SHFILEINFOW direct{};
    const UINT flags = SHGFI_ICON | (px <= 20 ? SHGFI_SMALLICON : SHGFI_LARGEICON) |
                       SHGFI_USEFILEATTRIBUTES;
    if (SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &direct, sizeof(direct), flags) &&
        direct.hIcon) {
        const bool ok = hicon_to_premul_scaled(direct.hIcon, px <= 20 ? 16 : 32, px, out);
        DestroyIcon(direct.hIcon);
        if (ok)
            return true;
    }
    return false;
}

bool shell_thumbnail_from_path(const std::wstring& path, int px, core::IconImage& out,
                               const std::atomic<bool>* cancel)
{
    if (path.empty() || px <= 0)
        return false;
    std::lock_guard<std::mutex> lock(shell_call_mutex());
    if (cancel && cancel->load())
        return false;
    IShellItem* item = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_IShellItem,
                                           reinterpret_cast<void**>(&item))) ||
        !item)
        return false;
    IShellItemImageFactory* factory = nullptr;
    const HRESULT qi = item->QueryInterface(IID_IShellItemImageFactory, reinterpret_cast<void**>(&factory));
    item->Release();
    if (FAILED(qi) || !factory)
        return false;
    const SIZE sz{ px, px };
    HBITMAP hbmp = nullptr;
    const HRESULT hr = factory->GetImage(sz, SIIGBF_THUMBNAILONLY, &hbmp);
    factory->Release();
    if (FAILED(hr) || !hbmp)
        return false;
    core::IconImage native;
    const bool ok = hbitmap_to_premul(hbmp, native);
    DeleteObject(hbmp);
    if (!ok)
        return false;
    out = scale_to_fit(native, px);
    return out.w > 0 && out.h > 0 && !out.bgra.empty();
}

}  // namespace platform::shell_image
