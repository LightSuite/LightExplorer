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

int image_list_index(int px)
{
    if (px <= 20)
        return SHIL_SMALL;
    if (px <= 40)
        return SHIL_LARGE;
    if (px <= 64)
        return SHIL_EXTRALARGE;
    return SHIL_JUMBO;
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
    return resize_premul(src, px, px);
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
            const bool ok = hicon_to_premul(sfi.hIcon, px, out);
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
        HICON hicon = nullptr;
        if (hicon_from_image_list(image_list_index(px), sfi.iIcon, hicon)) {
            const bool ok = hicon_to_premul(hicon, px, out);
            DestroyIcon(hicon);
            if (ok)
                return true;
        }
    }
    SHFILEINFOW direct{};
    const UINT flags = SHGFI_ICON | (px <= 20 ? SHGFI_SMALLICON : SHGFI_LARGEICON);
    if (SHGetFileInfoW(path.c_str(), 0, &direct, sizeof(direct), flags) && direct.hIcon) {
        const bool ok = hicon_to_premul(direct.hIcon, px, out);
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
        HICON hicon = nullptr;
        if (hicon_from_image_list(image_list_index(px), sfi.iIcon, hicon)) {
            const bool ok = hicon_to_premul(hicon, px, out);
            DestroyIcon(hicon);
            if (ok)
                return true;
        }
    }
    SHFILEINFOW direct{};
    const UINT flags = SHGFI_ICON | (px <= 20 ? SHGFI_SMALLICON : SHGFI_LARGEICON) | SHGFI_USEFILEATTRIBUTES;
    if (SHGetFileInfoW(probe.c_str(), attrs, &direct, sizeof(direct), flags) && direct.hIcon) {
        const bool ok = hicon_to_premul(direct.hIcon, px, out);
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
