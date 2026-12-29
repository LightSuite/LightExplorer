#include "preview_decode.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <functional>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <roapi.h>
#include <winstring.h>
#include <wincodec.h>
#include <shlwapi.h>
#include <gdiplus.h>

#include "core/model.h"
#include "core/ooxml.h"
#include "core/preview_formats.h"
#include "core/zip_reader.h"
#include "platform/shell_image.h"

namespace platform {

namespace {

template <typename Fn>
Fn vt(void* obj, int slot)
{
    return reinterpret_cast<Fn>((*reinterpret_cast<void***>(obj))[slot]);
}

void release_com(void* p)
{
    if (p)
        vt<ULONG(__stdcall*)(void*)>(p, 2)(p);
}

bool read_file_prefix(const std::wstring& path, size_t max_bytes, std::vector<unsigned char>& out)
{
    out.clear();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size{};
    size_t want = max_bytes;
    if (GetFileSizeEx(file, &size))
        want = static_cast<size_t>(std::min<LONGLONG>(size.QuadPart, static_cast<LONGLONG>(max_bytes)));
    out.resize(want);
    size_t total = 0;
    while (total < want) {
        DWORD got = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(want - total, 256 * 1024));
        if (!ReadFile(file, out.data() + total, chunk, &got, nullptr) || got == 0)
            break;
        total += got;
    }
    out.resize(total);
    CloseHandle(file);
    return true;
}

std::wstring decode_text(const std::vector<unsigned char>& bytes)
{
    if (bytes.empty())
        return std::wstring();
    if (bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
        const size_t count = (bytes.size() - 2) / 2;
        std::wstring out(count, L'\0');
        if (count)
            std::memcpy(out.data(), bytes.data() + 2, count * sizeof(wchar_t));
        return out;
    }
    size_t offset = 0;
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
        offset = 3;
    const unsigned char* data = bytes.data() + offset;
    const size_t size = bytes.size() - offset;
    if (size == 0)
        return std::wstring();
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int need = MultiByteToWideChar(cp, flags, reinterpret_cast<const char*>(data), static_cast<int>(size), nullptr, 0);
    if (need <= 0) {
        cp = CP_ACP;
        flags = 0;
        need = MultiByteToWideChar(cp, flags, reinterpret_cast<const char*>(data), static_cast<int>(size), nullptr, 0);
    }
    if (need <= 0)
        return std::wstring();
    std::wstring out(static_cast<size_t>(need), L'\0');
    MultiByteToWideChar(cp, flags, reinterpret_cast<const char*>(data), static_cast<int>(size), out.data(), need);
    for (wchar_t& ch : out) {
        if (ch == L'\0' || ch == L'\t')
            ch = L' ';
    }
    return out;
}

// WIC decode from an IStream scaled to fit the preview box (keeps aspect; premultiplied BGRA).
bool decode_wic_stream(IStream* stream, int max_w, int max_h, core::CancelToken* cancel, core::PreviewResult& result)
{
    if (!stream || max_w <= 0 || max_h <= 0)
        return false;
    bool ok = false;
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* converter = nullptr;
    do {
        if (cancel && cancel->cancelled.load())
            break;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                                    reinterpret_cast<void**>(&factory))) ||
            !factory)
            break;
        if (FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
            !decoder)
            break;
        if (FAILED(decoder->GetFrame(0, &frame)) || !frame)
            break;
        UINT src_w = 0, src_h = 0;
        if (FAILED(frame->GetSize(&src_w, &src_h)) || src_w == 0 || src_h == 0 || src_w > 65535 || src_h > 65535)
            break;
        if (cancel && cancel->cancelled.load())
            break;
        const double scale = std::min(static_cast<double>(max_w) / src_w, static_cast<double>(max_h) / src_h);
        const double capped = std::min(scale, 3.0);
        const UINT tw = std::max<UINT>(1, static_cast<UINT>(std::lround(src_w * capped)));
        const UINT th = std::max<UINT>(1, static_cast<UINT>(std::lround(src_h * capped)));
        IWICBitmapSource* source = frame;
        if (tw != src_w || th != src_h) {
            if (FAILED(factory->CreateBitmapScaler(&scaler)) || !scaler ||
                FAILED(scaler->Initialize(frame, tw, th, WICBitmapInterpolationModeFant)))
                break;
            source = scaler;
        }
        if (FAILED(factory->CreateFormatConverter(&converter)) || !converter ||
            FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom)))
            break;
        const UINT stride = tw * 4;
        const UINT bytes = stride * th;
        std::vector<unsigned char> pixels(bytes);
        if (FAILED(converter->CopyPixels(nullptr, stride, bytes, pixels.data())))
            break;
        if (cancel && cancel->cancelled.load())
            break;
        result.w = static_cast<int>(tw);
        result.h = static_cast<int>(th);
        result.bgra.resize(static_cast<size_t>(tw) * static_cast<size_t>(th));
        std::memcpy(result.bgra.data(), pixels.data(), bytes);
        result.ok = true;
        ok = true;
    } while (false);
    release_com(converter);
    release_com(scaler);
    release_com(frame);
    release_com(decoder);
    release_com(factory);
    return ok;
}

bool decode_wic_file(const std::wstring& path, int max_w, int max_h, core::CancelToken* cancel,
                     core::PreviewResult& result)
{
    IStream* stream = nullptr;
    if (FAILED(SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, FILE_ATTRIBUTE_NORMAL, FALSE,
                                      nullptr, &stream)) ||
        !stream)
        return false;
    const bool ok = decode_wic_stream(stream, max_w, max_h, cancel, result);
    release_com(stream);
    return ok;
}

// Bilinear down/up-scale of premultiplied BGRA to fit the pane box (keeps aspect ratio).
bool scale_premul_fit(const std::vector<uint32_t>& src, int sw, int sh, int max_w, int max_h,
                      core::PreviewResult& result)
{
    if (sw <= 0 || sh <= 0 || src.size() < static_cast<size_t>(sw) * static_cast<size_t>(sh) || max_w <= 0 ||
        max_h <= 0)
        return false;
    const double scale = std::min(static_cast<double>(max_w) / sw, static_cast<double>(max_h) / sh);
    const double capped = std::min(scale, 3.0);
    const int dw = std::max(1, static_cast<int>(std::lround(sw * capped)));
    const int dh = std::max(1, static_cast<int>(std::lround(sh * capped)));
    result.w = dw;
    result.h = dh;
    result.bgra.assign(static_cast<size_t>(dw) * static_cast<size_t>(dh), 0);
    if (dw == sw && dh == sh) {
        result.bgra = src;
        return true;
    }
    const double sx = static_cast<double>(sw) / dw;
    const double sy = static_cast<double>(sh) / dh;
    for (int y = 0; y < dh; ++y) {
        const double fy = std::max(0.0, (y + 0.5) * sy - 0.5);
        const int y0 = std::min(sh - 1, static_cast<int>(std::floor(fy)));
        const int y1 = std::min(sh - 1, y0 + 1);
        const double ty = std::clamp(fy - y0, 0.0, 1.0);
        for (int x = 0; x < dw; ++x) {
            const double fx = std::max(0.0, (x + 0.5) * sx - 0.5);
            const int x0 = std::min(sw - 1, static_cast<int>(std::floor(fx)));
            const int x1 = std::min(sw - 1, x0 + 1);
            const double tx = std::clamp(fx - x0, 0.0, 1.0);
            const uint32_t p00 = src[static_cast<size_t>(y0) * sw + x0];
            const uint32_t p10 = src[static_cast<size_t>(y0) * sw + x1];
            const uint32_t p01 = src[static_cast<size_t>(y1) * sw + x0];
            const uint32_t p11 = src[static_cast<size_t>(y1) * sw + x1];
            auto ch = [&](int shift) {
                const double c00 = (p00 >> shift) & 0xFF;
                const double c10 = (p10 >> shift) & 0xFF;
                const double c01 = (p01 >> shift) & 0xFF;
                const double c11 = (p11 >> shift) & 0xFF;
                const double top = c00 + (c10 - c00) * tx;
                const double bot = c01 + (c11 - c01) * tx;
                return static_cast<uint32_t>(std::clamp(std::lround(top + (bot - top) * ty), 0L, 255L));
            };
            result.bgra[static_cast<size_t>(y) * dw + x] =
                (ch(24) << 24) | (ch(16) << 16) | (ch(8) << 8) | ch(0);
        }
    }
    return true;
}

bool decode_wic_bytes(const std::vector<unsigned char>& bytes, int max_w, int max_h, core::CancelToken* cancel,
                      core::PreviewResult& result)
{
    if (bytes.empty())
        return false;
    IStream* stream = SHCreateMemStream(bytes.data(), static_cast<UINT>(bytes.size()));
    if (!stream)
        return false;
    const bool ok = decode_wic_stream(stream, max_w, max_h, cancel, result);
    release_com(stream);
    return ok;
}

bool shell_fallback(const std::wstring& path, int max_w, int max_h, core::CancelToken* cancel,
                    core::PreviewResult& result)
{
    const int px = std::max(1, std::min(max_w, max_h));
    core::IconImage image;
    if (!shell_image::shell_thumbnail_from_path(path, px, image, cancel ? &cancel->cancelled : nullptr))
        return false;
    if (image.w <= 0 || image.h <= 0 || image.bgra.empty())
        return false;
    result.w = image.w;
    result.h = image.h;
    result.bgra = std::move(image.bgra);
    result.ok = true;
    return true;
}

// ---- Windows.Data.Pdf via raw WinRT ABI (no Windows.Data.Pdf.idl/header in MinGW) ----

const GUID kIID_IStorageFileStatics = { 0x5984C710, 0xDAF2, 0x43C8,
                                        { 0x8B, 0xB4, 0xA4, 0xD3, 0xEA, 0xCF, 0xD0, 0x3F } };
const GUID kIID_IPdfDocumentStatics = { 0x433A0B5F, 0xC007, 0x4788,
                                        { 0x90, 0xF2, 0x08, 0x14, 0x3D, 0x92, 0x25, 0x99 } };
const GUID kIID_IPdfPageRenderOptions = { 0x3C98056F, 0xB7CF, 0x4C29,
                                          { 0x9A, 0x04, 0x52, 0xD9, 0x02, 0x67, 0xF4, 0x25 } };
const GUID kIID_IRandomAccessStream = { 0x905A0FE1, 0xBC53, 0x11DF,
                                        { 0x8C, 0x49, 0x00, 0x1E, 0x4F, 0xC6, 0x86, 0xDA } };
const GUID kIID_IAsyncInfo = { 0x00000036, 0x0000, 0x0000,
                               { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };

HSTRING make_hstring(const wchar_t* s)
{
    HSTRING h = nullptr;
    if (s && *s)
        WindowsCreateString(s, static_cast<UINT32>(wcslen(s)), &h);
    return h;
}

// WinRT async completion: poll IAsyncInfo::Status (Started=0, Completed=1) and fetch results.
bool wait_async(void* op, void** out, core::CancelToken* cancel, DWORD timeout_ms = 6000)
{
    if (!op)
        return false;
    void* info = nullptr;
    if (FAILED(reinterpret_cast<IUnknown*>(op)->QueryInterface(kIID_IAsyncInfo, &info)) || !info) {
        release_com(info);
        return false;
    }
    typedef HRESULT (__stdcall *GetStatusFn)(void*, int*);
    const ULONGLONG start = GetTickCount64();
    bool done = false;
    bool failed = false;
    while (GetTickCount64() - start < timeout_ms) {
        if (cancel && cancel->cancelled.load()) {
            failed = true;
            break;
        }
        int status = 0;
        if (FAILED(vt<GetStatusFn>(info, 7)(info, &status)) || status == 2 || status == 3) {
            failed = true;
            break;
        }
        if (status == 1) {
            done = true;
            break;
        }
        Sleep(4);
    }
    release_com(info);
    if (!done || failed)
        return false;
    typedef HRESULT (__stdcall *GetResultsFn)(void*, void**);
    return SUCCEEDED(vt<GetResultsFn>(op, 8)(op, out));
}

bool render_pdf_first_page(const std::wstring& path, int max_w, int max_h, core::CancelToken* cancel,
                           core::PreviewResult& result)
{
    bool ok = false;
    HSTRING hStorageClass = nullptr, hPdfClass = nullptr, hPath = nullptr;
    HSTRING hStreamClass = nullptr, hOptsClass = nullptr;
    void* storageStatics = nullptr;
    void* fileOp = nullptr;
    void* file = nullptr;
    void* pdfStatics = nullptr;
    void* docOp = nullptr;
    void* doc = nullptr;
    void* page = nullptr;
    IInspectable* streamInst = nullptr;
    void* stream = nullptr;
    IInspectable* optsInst = nullptr;
    void* opts = nullptr;
    void* renderOp = nullptr;
    IStream* classic = nullptr;
    HMODULE shcore = nullptr;
    bool ro_ok = false;
    do {
        if (cancel && cancel->cancelled.load())
            break;
        const HRESULT ro = RoInitialize(RO_INIT_SINGLETHREADED);
        if (FAILED(ro))
            break;
        ro_ok = true;
        hStorageClass = make_hstring(L"Windows.Storage.StorageFile");
        wchar_t full_path[4096] = {};
        const DWORD full_len = GetFullPathNameW(path.c_str(), 4096, full_path, nullptr);
        hPath = (full_len > 0 && full_len < 4096) ? make_hstring(full_path) : make_hstring(path.c_str());
        hPdfClass = make_hstring(L"Windows.Data.Pdf.PdfDocument");
        if (!hStorageClass || !hPath || !hPdfClass)
            break;
        if (FAILED(RoGetActivationFactory(hStorageClass, kIID_IStorageFileStatics, &storageStatics)) ||
            !storageStatics)
            break;
        typedef HRESULT (__stdcall *GetFileFromPathFn)(void*, HSTRING, void**);
        if (FAILED(vt<GetFileFromPathFn>(storageStatics, 6)(storageStatics, hPath, &fileOp)) || !fileOp)
            break;
        if (!wait_async(fileOp, &file, cancel) || !file)
            break;
        if (FAILED(RoGetActivationFactory(hPdfClass, kIID_IPdfDocumentStatics, &pdfStatics)) || !pdfStatics)
            break;
        typedef HRESULT (__stdcall *LoadPdfFn)(void*, void*, void**);
        if (FAILED(vt<LoadPdfFn>(pdfStatics, 6)(pdfStatics, file, &docOp)) || !docOp)
            break;
        if (!wait_async(docOp, &doc, cancel) || !doc)
            break;
        typedef HRESULT (__stdcall *GetPageCountFn)(void*, UINT32*);
        typedef HRESULT (__stdcall *GetPageFn)(void*, UINT32, void**);
        UINT32 count = 0;
        if (FAILED(vt<GetPageCountFn>(doc, 7)(doc, &count)) || count == 0)
            break;
        if (FAILED(vt<GetPageFn>(doc, 6)(doc, 0, &page)) || !page)
            break;
        typedef HRESULT (__stdcall *GetSizeFn)(void*, float*);
        float size[2] = { 0.0f, 0.0f };
        if (FAILED(vt<GetSizeFn>(page, 10)(page, size)) || size[0] <= 0.0f || size[1] <= 0.0f)
            break;
        const double scale =
            std::min(static_cast<double>(max_w) / size[0], static_cast<double>(max_h) / size[1]);
        const UINT dw = std::max(1u, static_cast<UINT>(std::lround(size[0] * std::min(scale, 4.0))));
        const UINT dh = std::max(1u, static_cast<UINT>(std::lround(size[1] * std::min(scale, 4.0))));
        hStreamClass = make_hstring(L"Windows.Storage.Streams.InMemoryRandomAccessStream");
        hOptsClass = make_hstring(L"Windows.Data.Pdf.PdfPageRenderOptions");
        if (!hStreamClass || !hOptsClass)
            break;
        if (FAILED(RoActivateInstance(hStreamClass, &streamInst)) || !streamInst)
            break;
        if (FAILED(streamInst->QueryInterface(kIID_IRandomAccessStream, &stream)) || !stream)
            break;
        if (FAILED(RoActivateInstance(hOptsClass, &optsInst)) || !optsInst)
            break;
        if (FAILED(optsInst->QueryInterface(kIID_IPdfPageRenderOptions, &opts)) || !opts)
            break;
        typedef HRESULT (__stdcall *PutU32Fn)(void*, UINT32);
        if (FAILED(vt<PutU32Fn>(opts, 9)(opts, dw)) || FAILED(vt<PutU32Fn>(opts, 11)(opts, dh)))
            break;
        if (cancel && cancel->cancelled.load())
            break;
        typedef HRESULT (__stdcall *RenderFn)(void*, void*, void*, void**);
        if (FAILED(vt<RenderFn>(page, 7)(page, stream, opts, &renderOp)) || !renderOp)
            break;
        if (!wait_async(renderOp, nullptr, cancel, 10000))
            break;
        if (cancel && cancel->cancelled.load())
            break;
        shcore = LoadLibraryW(L"shcore.dll");
        if (!shcore)
            break;
        typedef HRESULT (__stdcall *CreateClassicStreamFn)(IUnknown*, REFIID, void**);
        auto createClassic = reinterpret_cast<CreateClassicStreamFn>(
            reinterpret_cast<void*>(GetProcAddress(shcore, "CreateStreamOverRandomAccessStream")));
        if (!createClassic)
            break;
        if (FAILED(createClassic(static_cast<IUnknown*>(stream), IID_IStream, reinterpret_cast<void**>(&classic))) ||
            !classic)
            break;
        if (decode_wic_stream(classic, max_w, max_h, cancel, result)) {
            ok = true;
            break;
        }
    } while (false);
    if (shcore)
        FreeLibrary(shcore);
    release_com(classic);
    release_com(renderOp);
    release_com(opts);
    release_com(optsInst);
    release_com(stream);
    release_com(streamInst);
    release_com(page);
    release_com(doc);
    release_com(docOp);
    release_com(pdfStatics);
    release_com(file);
    release_com(fileOp);
    release_com(storageStatics);
    if (hStorageClass) WindowsDeleteString(hStorageClass);
    if (hPdfClass) WindowsDeleteString(hPdfClass);
    if (hPath) WindowsDeleteString(hPath);
    if (hStreamClass) WindowsDeleteString(hStreamClass);
    if (hOptsClass) WindowsDeleteString(hOptsClass);
    if (ro_ok)
        RoUninitialize();
    return ok;
}

std::wstring ext_label(const std::wstring& name)
{
    std::wstring ext = core::extension_lower(name);
    if (!ext.empty() && ext[0] == L'.')
        ext.erase(0, 1);
    for (wchar_t& ch : ext)
        ch = static_cast<wchar_t>(towupper(ch));
    return ext;
}

// Native TGA fallback (uncompressed/RLE true-color 24/32-bit and 8-bit grayscale) because this
// machine's WIC/shell have no TGA thumbnail provider.
bool decode_tga_bytes(const std::vector<unsigned char>& data, int max_w, int max_h, core::PreviewResult& result)
{
    if (data.size() < 18)
        return false;
    const int id_len = data[0];
    const int cmap_type = data[1];
    const int type = data[2];
    if (cmap_type != 0 || !(type == 2 || type == 3 || type == 10 || type == 11))
        return false;
    const int w = data[12] | (data[13] << 8);
    const int h = data[14] | (data[15] << 8);
    const int bpp = data[16];
    const int desc = data[17];
    const bool gray = type == 3 || type == 11;
    const bool rle = type == 10 || type == 11;
    const int bytespp = gray ? 1 : (bpp == 24 ? 3 : (bpp == 32 ? 4 : 0));
    if (w <= 0 || h <= 0 || bytespp == 0 || static_cast<uint64_t>(w) * h > 64u * 1024u * 1024u)
        return false;
    size_t pos = 18 + static_cast<size_t>(id_len);
    if (pos > data.size())
        return false;
    std::vector<unsigned char> raw(static_cast<size_t>(w) * h * bytespp);
    if (!rle) {
        if (data.size() - pos < raw.size())
            return false;
        std::memcpy(raw.data(), data.data() + pos, raw.size());
    } else {
        size_t out_pos = 0;
        while (out_pos < raw.size() && pos < data.size()) {
            const unsigned char packet = data[pos++];
            const size_t count = static_cast<size_t>(packet & 0x7F) + 1;
            if (packet & 0x80) {
                if (pos + bytespp > data.size())
                    return false;
                for (size_t i = 0; i < count && out_pos < raw.size(); ++i) {
                    std::memcpy(raw.data() + out_pos, data.data() + pos, bytespp);
                    out_pos += bytespp;
                }
                pos += bytespp;
            } else {
                const size_t bytes = count * bytespp;
                if (pos + bytes > data.size())
                    return false;
                const size_t take = std::min(bytes, raw.size() - out_pos);
                std::memcpy(raw.data() + out_pos, data.data() + pos, take);
                out_pos += take;
                pos += bytes;
            }
        }
        if (out_pos < raw.size())
            return false;
    }
    const bool top_origin = (desc & 0x20) != 0;
    const bool right_origin = (desc & 0x10) != 0;
    std::vector<uint32_t> full(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
        const int sy = top_origin ? y : (h - 1 - y);
        for (int x = 0; x < w; ++x) {
            const int sx = right_origin ? (w - 1 - x) : x;
            const unsigned char* p = raw.data() + (static_cast<size_t>(sy) * w + sx) * bytespp;
            uint32_t b = 0, g = 0, r = 0, a = 255;
            if (bytespp == 1) {
                b = g = r = p[0];
            } else if (bytespp == 3) {
                b = p[0]; g = p[1]; r = p[2];
            } else {
                b = p[0]; g = p[1]; r = p[2]; a = p[3];
                if (a != 255) {
                    r = (r * a + 127) / 255;
                    g = (g * a + 127) / 255;
                    b = (b * a + 127) / 255;
                }
            }
            full[static_cast<size_t>(y) * w + x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    return scale_premul_fit(full, w, h, max_w, max_h, result);
}

// ICO fallback: extracts the largest entry, decoding PNG-embedded icons via WIC or wrapping a
// BMP DIB entry into an in-memory BMP file.
bool decode_ico_bytes(const std::vector<unsigned char>& data, int max_w, int max_h, core::CancelToken* cancel,
                      core::PreviewResult& result)
{
    if (data.size() < 6 || data[0] != 0 || data[1] != 0 || data[2] != 1 || data[3] != 0)
        return false;
    const int count = data[4] | (data[5] << 8);
    if (count <= 0)
        return false;
    size_t best_off = 0, best_len = 0;
    int best_area = -1;
    for (int i = 0; i < count; ++i) {
        const size_t off = 6 + static_cast<size_t>(i) * 16;
        if (off + 16 > data.size())
            break;
        const int ew = data[off] == 0 ? 256 : data[off];
        const int eh = data[off + 1] == 0 ? 256 : data[off + 1];
        const uint32_t bytes = static_cast<uint32_t>(data[off + 8]) | (static_cast<uint32_t>(data[off + 9]) << 8) |
                               (static_cast<uint32_t>(data[off + 10]) << 16) |
                               (static_cast<uint32_t>(data[off + 11]) << 24);
        const uint32_t img_off = static_cast<uint32_t>(data[off + 12]) | (static_cast<uint32_t>(data[off + 13]) << 8) |
                                 (static_cast<uint32_t>(data[off + 14]) << 16) |
                                 (static_cast<uint32_t>(data[off + 15]) << 24);
        if (bytes == 0 || static_cast<uint64_t>(img_off) + bytes > data.size())
            continue;
        if (ew * eh > best_area) {
            best_area = ew * eh;
            best_off = img_off;
            best_len = bytes;
        }
    }
    if (best_len == 0)
        return false;
    const unsigned char* img = data.data() + best_off;
    if (best_len >= 8 && img[0] == 0x89 && img[1] == 'P' && img[2] == 'N' && img[3] == 'G') {
        std::vector<unsigned char> png(img, img + best_len);
        return decode_wic_bytes(png, max_w, max_h, cancel, result);
    }
    if (best_len < 40)
        return false;
    const uint32_t bi_size = static_cast<uint32_t>(img[0]) | (static_cast<uint32_t>(img[1]) << 8) |
                             (static_cast<uint32_t>(img[2]) << 16) | (static_cast<uint32_t>(img[3]) << 24);
    if (bi_size < 40 || bi_size > best_len)
        return false;
    std::vector<unsigned char> dib(img, img + best_len);
    int32_t bi_height = static_cast<int32_t>(dib[8] | (dib[9] << 8) | (dib[10] << 16) | (dib[11] << 24));
    if (bi_height > 0)
        bi_height /= 2;  // ICO DIB height covers XOR + AND masks
    dib[8] = static_cast<unsigned char>(bi_height & 0xFF);
    dib[9] = static_cast<unsigned char>((bi_height >> 8) & 0xFF);
    dib[10] = static_cast<unsigned char>((bi_height >> 16) & 0xFF);
    dib[11] = static_cast<unsigned char>((bi_height >> 24) & 0xFF);
    std::vector<unsigned char> bmp(14 + dib.size(), 0);
    const uint32_t file_size = static_cast<uint32_t>(bmp.size());
    bmp[0] = 'B';
    bmp[1] = 'M';
    bmp[2] = static_cast<unsigned char>(file_size & 0xFF);
    bmp[3] = static_cast<unsigned char>((file_size >> 8) & 0xFF);
    bmp[4] = static_cast<unsigned char>((file_size >> 16) & 0xFF);
    bmp[5] = static_cast<unsigned char>((file_size >> 24) & 0xFF);
    const uint32_t off_bits = 14 + static_cast<uint32_t>(dib.size());
    bmp[10] = static_cast<unsigned char>(off_bits & 0xFF);
    bmp[11] = static_cast<unsigned char>((off_bits >> 8) & 0xFF);
    bmp[12] = static_cast<unsigned char>((off_bits >> 16) & 0xFF);
    bmp[13] = static_cast<unsigned char>((off_bits >> 24) & 0xFF);
    std::memcpy(bmp.data() + 14, dib.data(), dib.size());
    return decode_wic_bytes(bmp, max_w, max_h, cancel, result);
}

// ---- Native OOXML Office rendering (GDI+ on a worker; rendered at target pane size) ----

constexpr int kMasterPreviewBox = 1280;  // raster/PSD/EPS/composite master decode box
constexpr int kShellMasterPx = 512;

Gdiplus::Color gdip_rgb(uint32_t rgb, BYTE a = 255)
{
    return Gdiplus::Color(a, static_cast<BYTE>((rgb >> 16) & 0xFF), static_cast<BYTE>((rgb >> 8) & 0xFF),
                          static_cast<BYTE>(rgb & 0xFF));
}

bool render_gdi_bitmap(int w, int h, const std::function<void(Gdiplus::Graphics&, int, int)>& draw,
                       core::PreviewResult& result)
{
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192 || static_cast<uint64_t>(w) * h > 32u * 1024u * 1024u)
        return false;
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token = 0;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok)
        return false;
    bool ok = false;
    {
        Gdiplus::Bitmap bmp(w, h, PixelFormat32bppPARGB);
        if (bmp.GetLastStatus() == Gdiplus::Ok) {
            {
                Gdiplus::Graphics g(&bmp);
                if (g.GetLastStatus() == Gdiplus::Ok) {
                    g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
                    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
                    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                    draw(g, w, h);
                    g.Flush(Gdiplus::FlushIntentionSync);
                }
            }
            Gdiplus::Rect rect(0, 0, w, h);
            Gdiplus::BitmapData bd{};
            if (bmp.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppPARGB, &bd) == Gdiplus::Ok && bd.Scan0) {
                result.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
                for (int y = 0; y < h; ++y) {
                    std::memcpy(result.bgra.data() + static_cast<size_t>(y) * w,
                                static_cast<const unsigned char*>(bd.Scan0) + static_cast<size_t>(y) * bd.Stride,
                                static_cast<size_t>(w) * 4);
                }
                bmp.UnlockBits(&bd);
                result.w = w;
                result.h = h;
                ok = true;
            }
        }
    }
    Gdiplus::GdiplusShutdown(token);
    return ok;
}

float measure_text_height(Gdiplus::Graphics& g, const std::wstring& text, float px, bool bold, float width)
{
    if (text.empty() || width <= 1.0f)
        return 0.0f;
    Gdiplus::FontFamily family(L"Segoe UI");
    Gdiplus::Font font(&family, std::max(6.0f, px),
                       bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::StringFormat fmt;
    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    Gdiplus::RectF layout(0, 0, std::max(1.0f, width), 100000.0f);
    Gdiplus::RectF measured;
    g.MeasureString(text.c_str(), static_cast<INT>(text.size()), &font, layout, &fmt, &measured);
    return measured.Height;
}

void draw_text(Gdiplus::Graphics& g, const std::wstring& text, float x, float y, float w, float h, float px,
               bool bold, uint32_t rgb)
{
    if (text.empty() || w <= 1.0f || h <= 1.0f)
        return;
    Gdiplus::FontFamily family(L"Segoe UI");
    Gdiplus::Font font(&family, std::max(6.0f, px), bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                       Gdiplus::UnitPixel);
    Gdiplus::StringFormat fmt;
    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    Gdiplus::RectF layout(x, y, w, h);
    Gdiplus::SolidBrush brush(gdip_rgb(rgb));
    g.DrawString(text.c_str(), static_cast<INT>(text.size()), &font, layout, &fmt, &brush);
}

bool render_docx_native(const core::DocxDocument& doc, int max_w, int max_h, core::PreviewResult& result)
{
    const double scale = std::min(static_cast<double>(max_w) / 850.0, static_cast<double>(max_h) / 1100.0);
    if (scale <= 0.0)
        return false;
    const int W = std::max(1, static_cast<int>(std::lround(850.0 * scale)));
    const int H = std::max(1, static_cast<int>(std::lround(1100.0 * scale)));
    const bool ok = render_gdi_bitmap(W, H, [&](Gdiplus::Graphics& g, int rw, int rh) {
        g.Clear(gdip_rgb(0xFAFAFA));
        const float margin_x = rw * 0.07f;
        const float margin_y = rh * 0.06f;
        const float content_w = rw - 2 * margin_x;
        const float body_px = std::max(8.0f, rw * 0.0195f);
        const float gap = std::max(3.0f, rw * 0.008f);
        float y = margin_y;
        for (const core::DocxBlock& b : doc.blocks) {
            if (y >= rh - margin_y - 2.0f)
                break;
            if (b.type == core::DocxBlock::Type::Table) {
                if (b.rows.empty())
                    continue;
                size_t cols = 0;
                for (const auto& row : b.rows)
                    cols = std::max(cols, row.size());
                if (cols == 0)
                    continue;
                std::vector<float> weights(cols, 8.0f);
                for (const auto& row : b.rows) {
                    for (size_t c = 0; c < row.size() && c < cols; ++c)
                        weights[c] = std::max(weights[c], std::min(36.0f, static_cast<float>(row[c].size()) + 3.0f));
                }
                float sum = 0.0f;
                for (float wgt : weights)
                    sum += wgt;
                const float table_px = std::max(7.5f, body_px * 0.9f);
                const float pad = std::max(2.0f, rw * 0.006f);
                std::vector<float> col_w(cols, 0.0f);
                float scale_w = content_w / std::max(1.0f, sum);
                for (size_t c = 0; c < cols; ++c)
                    col_w[c] = weights[c] * scale_w;
                for (size_t r = 0; r < b.rows.size(); ++r) {
                    const auto& row = b.rows[r];
                    const bool header = r == 0;
                    float row_h = table_px + 2 * pad + 2.0f;
                    for (size_t c = 0; c < row.size() && c < cols; ++c)
                        row_h = std::max(row_h, measure_text_height(g, row[c], table_px, header, col_w[c] - 2 * pad) +
                                                    2 * pad + 1.0f);
                    if (y + row_h > rh - margin_y)
                        break;
                    float x = margin_x;
                    for (size_t c = 0; c < cols; ++c) {
                        const float cw = col_w[c];
                        Gdiplus::SolidBrush fill(gdip_rgb(header ? 0xE2EEFA : ((r & 1) ? 0xFFFFFF : 0xF8FAFC)));
                        g.FillRectangle(&fill, x, y, cw, row_h);
                        if (c < row.size() && !row[c].empty()) {
                            draw_text(g, row[c], x + pad, y + pad, cw - 2 * pad, row_h - 2 * pad, table_px, header,
                                      header ? 0x143A73 : 0x262A32);
                        }
                        Gdiplus::Pen pen(gdip_rgb(0xCFD6DE), 1.0f);
                        g.DrawRectangle(&pen, x, y, cw, row_h);
                        x += cw;
                    }
                    y += row_h;
                }
                y += gap * 1.5f;
                continue;
            }
            const bool heading = b.type == core::DocxBlock::Type::Heading;
            float px = body_px;
            if (heading) {
                const int lvl = std::clamp(b.heading_level, 1, 6);
                px = std::max(body_px * 1.35f, rw * (lvl == 1 ? 0.036f : lvl == 2 ? 0.030f : 0.025f));
            }
            const bool bold = heading || b.bold;
            const uint32_t color = heading ? 0x1F4E9C : 0x262A32;
            const float avail_h = rh - margin_y - y;
            if (avail_h <= 2.0f)
                break;
            const float measured = measure_text_height(g, b.text, px, bold, content_w);
            const float draw_h = std::min(measured + 2.0f, avail_h);
            draw_text(g, b.text, margin_x, y, content_w, draw_h, px, bold, color);
            y += draw_h + (heading ? gap * 1.3f : gap);
        }
    }, result);
    if (ok) {
        result.kind = core::PreviewKind::Office;
        result.format = L"DOCX";
        result.vector_source = true;
        result.target_w = max_w;
        result.target_h = max_h;
        result.ok = true;
        result.text = doc.plain_text;
    }
    return ok;
}

bool render_xlsx_native(const core::SheetData& sheet, int max_w, int max_h, core::PreviewResult& result)
{
    const double scale = std::min(static_cast<double>(max_w) / 1000.0, static_cast<double>(max_h) / 625.0);
    if (scale <= 0.0)
        return false;
    const int W = std::max(1, static_cast<int>(std::lround(1000.0 * scale)));
    const int H = std::max(1, static_cast<int>(std::lround(625.0 * scale)));
    const bool ok = render_gdi_bitmap(W, H, [&](Gdiplus::Graphics& g, int rw, int rh) {
        g.Clear(gdip_rgb(0xFAFAFA));
        const float margin_x = rw * 0.04f;
        const float title_px = std::max(9.0f, rw * 0.032f);
        const float title_h = std::max(14.0f, rh * 0.09f);
        draw_text(g, sheet.name.empty() ? L"Sheet" : sheet.name, margin_x, rh * 0.04f, rw - 2 * margin_x, title_h,
                  title_px, true, 0x1F4E9C);
        const float table_x = margin_x;
        const float table_w = rw - 2 * margin_x;
        const float table_y = rh * 0.16f;
        const float bottom = rh * 0.96f;
        const int rows = std::max(1, sheet.max_row);
        const int cols = std::clamp(sheet.max_col, 1, 8);
        const float row_h = std::max(8.0f, rh * 0.11f);
        const int max_rows = std::max(1, static_cast<int>((bottom - table_y) / row_h));
        const int rows_shown = std::min(rows, std::min(max_rows, 60));
        std::vector<float> widths(static_cast<size_t>(cols), 8.43f);
        double total_w = 0.0;
        for (int c = 0; c < cols; ++c) {
            if (static_cast<size_t>(c) < sheet.col_widths.size())
                widths[static_cast<size_t>(c)] = static_cast<float>(std::clamp(sheet.col_widths[static_cast<size_t>(c)], 4.0, 40.0));
            total_w += widths[static_cast<size_t>(c)];
        }
        if (total_w <= 0.0)
            total_w = 1.0;
        const float table_px = std::max(8.0f, std::min(rh * 0.055f, row_h * 0.55f));
        for (int r = 1; r <= rows_shown; ++r) {
            const float y = table_y + static_cast<float>(r - 1) * row_h;
            float x = table_x;
            const bool header = r == 1;
            for (int c = 1; c <= cols; ++c) {
                const float cw = table_w * widths[static_cast<size_t>(c - 1)] / static_cast<float>(total_w);
                const uint32_t fill = header ? 0xE2EEFA : ((r & 1) ? 0xFFFFFF : 0xF8FAFC);
                Gdiplus::SolidBrush brush(gdip_rgb(fill));
                g.FillRectangle(&brush, x, y, cw, row_h);
                const auto rit = sheet.cells.find(r);
                if (rit != sheet.cells.end()) {
                    const auto cit = rit->second.find(c);
                    if (cit != rit->second.end() && !cit->second.text.empty()) {
                        const float pad = std::max(2.0f, rw * 0.006f);
                        draw_text(g, cit->second.text, x + pad, y + pad * 0.5f, cw - 2 * pad, row_h - pad,
                                  table_px, header, header ? 0x143A73 : 0x242830);
                    }
                }
                Gdiplus::Pen pen(gdip_rgb(0xCFD6DE), 1.0f);
                g.DrawRectangle(&pen, x, y, cw, row_h);
                x += cw;
            }
        }
        if (sheet.max_row == 0) {
            draw_text(g, L"Empty sheet", margin_x, table_y, table_w, row_h, table_px, false, 0x666E7A);
        }
    }, result);
    if (ok) {
        result.kind = core::PreviewKind::Office;
        result.format = L"XLSX";
        result.vector_source = true;
        result.target_w = max_w;
        result.target_h = max_h;
        result.ok = true;
        result.text = sheet.plain_text;
    }
    return ok;
}

bool render_pptx_native(const core::SlideData& slide, int max_w, int max_h, core::PreviewResult& result)
{
    const double sw_emu = slide.width_emu > 0 ? slide.width_emu : 9144000.0;
    const double sh_emu = slide.height_emu > 0 ? slide.height_emu : 6858000.0;
    const double aspect = sw_emu / sh_emu;
    const double base_h = 1000.0 / (aspect > 0.05 ? aspect : 4.0 / 3.0);
    const double scale = std::min(static_cast<double>(max_w) / 1000.0, static_cast<double>(max_h) / base_h);
    if (scale <= 0.0)
        return false;
    const int W = std::max(1, static_cast<int>(std::lround(1000.0 * scale)));
    const int H = std::max(1, static_cast<int>(std::lround(base_h * scale)));
    const bool ok = render_gdi_bitmap(W, H, [&](Gdiplus::Graphics& g, int rw, int rh) {
        g.Clear(gdip_rgb(0xFAFAFA));
        for (const core::SlideShape& s : slide.shapes) {
            const float x = static_cast<float>(s.x / sw_emu * rw);
            const float y = static_cast<float>(s.y / sh_emu * rh);
            const float cx = static_cast<float>(s.cx / sw_emu * rw);
            const float cy = static_cast<float>(s.cy / sh_emu * rh);
            if (cx <= 0 || cy <= 0)
                continue;
            if (s.has_fill) {
                Gdiplus::SolidBrush brush(gdip_rgb(s.fill_rgb));
                g.FillRectangle(&brush, x, y, cx, cy);
            }
            if (s.has_text && !s.text.empty()) {
                const float px = std::clamp(static_cast<float>(s.font_pt * rw * 12700.0 / sw_emu), 6.0f, rh * 0.5f);
                const float pad_x = std::max(2.0f, cx * 0.05f);
                const float pad_y = std::max(2.0f, cy * 0.06f);
                const uint32_t color = s.has_text_color ? s.text_rgb : 0x1E1E1E;
                draw_text(g, s.text, x + pad_x, y + pad_y, cx - 2 * pad_x, cy - 2 * pad_y, px, s.bold, color);
            }
        }
    }, result);
    if (ok) {
        result.kind = core::PreviewKind::Office;
        result.format = L"PPTX";
        result.vector_source = true;
        result.target_w = max_w;
        result.target_h = max_h;
        result.ok = true;
        result.text = slide.plain_text;
    }
    return ok;
}

// ZIP archive listing (central directory only; never writes/extracts host files).
bool decode_zip_listing(const std::wstring& path, core::PreviewResult& result)
{
    result.kind = core::PreviewKind::Archive;
    result.vector_source = false;
    std::vector<unsigned char> bytes;
    if (!read_file_prefix(path, 128u * 1024u * 1024u, bytes)) {
        result.message = L"Could not read this ZIP archive.";
        return false;
    }
    core::ZipArchive zip;
    if (!zip.parse(bytes, 2048)) {
        result.message = L"Could not read this ZIP archive.";
        return false;
    }
    result.archive_total = zip.total_entries();
    for (const core::ZipEntry& e : zip.entries()) {
        if (e.is_dir)
            ++result.archive_dirs;
        else
            ++result.archive_files;
        result.archive_uncompressed += e.uncomp_size;
        result.archive_compressed += e.comp_size;
        if (e.encrypted)
            result.archive_has_encrypted = true;
        if (result.archive_entries.size() < 200) {
            core::ArchiveEntry ae;
            ae.name = core::utf8_to_wstring(e.name);
            ae.uncompressed = e.uncomp_size;
            ae.compressed = e.comp_size;
            ae.is_dir = e.is_dir;
            ae.encrypted = e.encrypted;
            result.archive_entries.push_back(std::move(ae));
        }
    }
    result.archive_truncated = zip.entries_truncated() || result.archive_total > result.archive_entries.size();
    if (result.archive_total == 0)
        result.message = L"This ZIP archive is empty.";
    result.ok = true;
    return true;
}

}  // namespace

bool decode_preview_file(const std::wstring& path, int max_w, int max_h, core::CancelToken* cancel,
                         core::PreviewResult& result)
{
    result.path = path;
    result.max_w = max_w;
    result.max_h = max_h;
    result.ok = false;
    result.w = 0;
    result.h = 0;
    result.bgra.clear();
    result.text.clear();
    if (path.empty() || max_w <= 0 || max_h <= 0)
        return false;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const std::wstring name = core::file_name(path);
    const std::wstring ext = core::extension_lower(name);
    result.format = ext_label(name);
    bool ok = false;

    auto finish_image = [&]() {
        if (!result.ok || result.bgra.empty()) {
            result.ok = false;
            result.w = 0;
            result.h = 0;
            result.bgra.clear();
            return false;
        }
        return true;
    };

    if (core::is_text_file(name)) {
        result.kind = core::PreviewKind::Text;
        std::vector<unsigned char> bytes;
        if (read_file_prefix(path, 16384, bytes)) {
            result.text = decode_text(bytes);
            result.ok = true;
            ok = true;
        }
    } else if (ext == L".psd" || ext == L".psb") {
        result.kind = core::PreviewKind::Document;
        result.format = ext == L".psb" ? L"PSB" : L"PSD";
        std::vector<unsigned char> bytes, encoded;
        int cw = 0, ch = 0;
        std::vector<uint32_t> composite;
        if (!(cancel && cancel->cancelled.load()) && read_file_prefix(path, 128u * 1024u * 1024u, bytes) &&
            core::decode_psd_composite(bytes, cw, ch, composite) &&
            scale_premul_fit(composite, cw, ch, kMasterPreviewBox, kMasterPreviewBox, result)) {
            result.ok = true;
            ok = finish_image();
        } else if (!(cancel && cancel->cancelled.load()) &&
                   core::extract_psd_thumbnail(bytes, encoded) &&
                   decode_wic_bytes(encoded, kMasterPreviewBox, kMasterPreviewBox, cancel, result)) {
            ok = finish_image();
        } else if (!(cancel && cancel->cancelled.load())) {
            result.w = result.h = 0;
            result.bgra.clear();
            result.ok = false;
            ok = shell_fallback(path, kShellMasterPx, kShellMasterPx, cancel, result);
        }
    } else if (ext == L".ai") {
        result.kind = core::PreviewKind::Document;
        result.format = L"AI";
        std::vector<unsigned char> prefix, bytes, encoded;
        bool pdf = read_file_prefix(path, 4096, prefix) && core::preview_bytes_are_pdf(prefix);
        if (pdf) {
            result.kind = core::PreviewKind::Pdf;
            if (!(cancel && cancel->cancelled.load()) &&
                render_pdf_first_page(path, max_w, max_h, cancel, result)) {
                result.vector_source = true;
                result.target_w = max_w;
                result.target_h = max_h;
                result.format = L"AI";
                ok = finish_image();
            }
        } else if (!(cancel && cancel->cancelled.load()) && read_file_prefix(path, 32u * 1024u * 1024u, bytes)) {
            if ((core::extract_xmp_thumbnail(bytes, encoded) || core::extract_embedded_jpeg(bytes, encoded)) &&
                decode_wic_bytes(encoded, kMasterPreviewBox, kMasterPreviewBox, cancel, result)) {
                ok = finish_image();
            }
        }
        if (!ok && !(cancel && cancel->cancelled.load())) {
            result.vector_source = false;
            result.w = result.h = 0;
            result.bgra.clear();
            result.ok = false;
            result.format = L"AI";
            ok = shell_fallback(path, kShellMasterPx, kShellMasterPx, cancel, result);
        }
    } else if (ext == L".eps" || ext == L".epsi" || ext == L".epsf" || ext == L".epsf2") {
        result.kind = core::PreviewKind::Document;
        result.format = ext == L".epsi" ? L"EPSI" : L"EPS";
        std::vector<unsigned char> bytes, encoded;
        if (!(cancel && cancel->cancelled.load()) && read_file_prefix(path, 64u * 1024u * 1024u, bytes) &&
            core::extract_eps_preview(bytes, encoded) &&
            decode_wic_bytes(encoded, kMasterPreviewBox, kMasterPreviewBox, cancel, result)) {
            ok = finish_image();
        } else if (!(cancel && cancel->cancelled.load())) {
            ok = shell_fallback(path, kShellMasterPx, kShellMasterPx, cancel, result);
        }
    } else if (ext == L".indd" || ext == L".indt" || ext == L".indb" || ext == L".indl") {
        result.kind = core::PreviewKind::Document;
        result.format = ext == L".indt" ? L"INDT" : L"INDD";
        std::vector<unsigned char> bytes, encoded;
        if (!(cancel && cancel->cancelled.load()) && read_file_prefix(path, 32u * 1024u * 1024u, bytes)) {
            if ((core::extract_xmp_thumbnail(bytes, encoded) || core::extract_embedded_jpeg(bytes, encoded)) &&
                decode_wic_bytes(encoded, kMasterPreviewBox, kMasterPreviewBox, cancel, result)) {
                ok = finish_image();
            }
        }
        if (!ok && !(cancel && cancel->cancelled.load())) {
            result.w = result.h = 0;
            result.bgra.clear();
            result.ok = false;
            ok = shell_fallback(path, kShellMasterPx, kShellMasterPx, cancel, result);
        }
    } else if (ext == L".pdf") {
        result.kind = core::PreviewKind::Pdf;
        result.format = L"PDF";
        if (!(cancel && cancel->cancelled.load()) && render_pdf_first_page(path, max_w, max_h, cancel, result)) {
            result.vector_source = true;
            result.target_w = max_w;
            result.target_h = max_h;
            ok = finish_image();
        }
        if (!ok && !(cancel && cancel->cancelled.load())) {
            result.vector_source = false;
            result.w = result.h = 0;
            result.bgra.clear();
            result.ok = false;
            ok = shell_fallback(path, kShellMasterPx, kShellMasterPx, cancel, result);
        }
    } else if (core::is_image_file(name)) {
        result.kind = core::PreviewKind::Image;
        if (!(cancel && cancel->cancelled.load()) &&
            decode_wic_file(path, kMasterPreviewBox, kMasterPreviewBox, cancel, result)) {
            ok = finish_image();
        } else if (!(cancel && cancel->cancelled.load()) &&
                   (ext == L".ico" || ext == L".tga")) {
            std::vector<unsigned char> bytes;
            result.w = result.h = 0;
            result.bgra.clear();
            result.ok = false;
            if (read_file_prefix(path, ext == L".ico" ? 16u * 1024u * 1024u : 64u * 1024u * 1024u, bytes) &&
                ((ext == L".ico" && decode_ico_bytes(bytes, kMasterPreviewBox, kMasterPreviewBox, cancel, result)) ||
                 (ext == L".tga" && decode_tga_bytes(bytes, kMasterPreviewBox, kMasterPreviewBox, result)))) {
                result.ok = true;
                ok = finish_image();
            }
        }
        if (!ok && !(cancel && cancel->cancelled.load())) {
            result.w = result.h = 0;
            result.bgra.clear();
            result.ok = false;
            ok = shell_fallback(path, kShellMasterPx, kShellMasterPx, cancel, result);
        }
    } else if (core::is_audio_file(name)) {
        result.kind = core::PreviewKind::Audio;
        result.format = ext_label(name);
        if (!(cancel && cancel->cancelled.load()) && ext == L".mp3") {
            std::vector<unsigned char> bytes;
            if (read_file_prefix(path, 16u * 1024u * 1024u, bytes)) {
                result.text = core::extract_id3_summary(bytes);
                std::vector<unsigned char> art;
                if (core::extract_id3_apic(bytes, art) &&
                    decode_wic_bytes(art, kMasterPreviewBox, kMasterPreviewBox, cancel, result)) {
                    result.text = core::extract_id3_summary(bytes);
                    result.kind = core::PreviewKind::Audio;
                    ok = finish_image();
                }
            }
        }
        if (!ok && !(cancel && cancel->cancelled.load())) {
            result.w = result.h = 0;
            result.bgra.clear();
            result.ok = false;
            ok = shell_fallback(path, kShellMasterPx, kShellMasterPx, cancel, result);
            if (!ok)
                result.kind = core::PreviewKind::Audio;  // keeps metadata/fallback message
        }
    } else if (ext == L".mp4" || ext == L".mkv" || ext == L".avi" || ext == L".mov" || ext == L".wmv" ||
               ext == L".webm" || ext == L".m4v" || ext == L".flv" || ext == L".mpg" || ext == L".mpeg" ||
               ext == L".3gp" || ext == L".ts") {
        result.kind = core::PreviewKind::Video;
        result.format = ext_label(name);
        if (!(cancel && cancel->cancelled.load()))
            ok = shell_fallback(path, kShellMasterPx, kShellMasterPx, cancel, result);
    } else if (ext == L".docx" || ext == L".xlsx" || ext == L".pptx") {
        result.kind = core::PreviewKind::Office;
        result.format = ext_label(name);
        bool native_ok = false;
        std::vector<unsigned char> bytes;
        if (!(cancel && cancel->cancelled.load()) && read_file_prefix(path, 64u * 1024u * 1024u, bytes)) {
            core::ZipArchive zip;
            if (zip.parse(bytes, 2048)) {
                if (ext == L".docx") {
                    core::DocxDocument doc;
                    if (core::parse_docx(zip, doc))
                        native_ok = render_docx_native(doc, max_w, max_h, result);
                } else if (ext == L".xlsx") {
                    core::SheetData sheet;
                    if (core::parse_xlsx(zip, sheet))
                        native_ok = render_xlsx_native(sheet, max_w, max_h, result);
                } else {
                    core::SlideData slide;
                    if (core::parse_pptx(zip, slide))
                        native_ok = render_pptx_native(slide, max_w, max_h, result);
                }
            }
        }
        if (native_ok) {
            result.kind = core::PreviewKind::Office;
            result.ok = true;
            ok = finish_image();
        } else if (!(cancel && cancel->cancelled.load())) {
            result.w = result.h = 0;
            result.h = 0;
            result.bgra.clear();
            result.ok = false;
            result.vector_source = false;
            result.text.clear();
            result.kind = core::PreviewKind::Office;
            result.format = ext_label(name);
            ok = shell_fallback(path, kShellMasterPx, kShellMasterPx, cancel, result);
        }
    } else if (ext == L".doc" || ext == L".xls" || ext == L".ppt" || ext == L".odt" || ext == L".ods" ||
               ext == L".odp" || ext == L".rtf") {
        result.kind = core::PreviewKind::Office;
        result.format = ext_label(name);
        if (!(cancel && cancel->cancelled.load()))
            ok = shell_fallback(path, kShellMasterPx, kShellMasterPx, cancel, result);
    } else if (ext == L".aep" || ext == L".prproj" || ext == L".xd" || ext == L".aepx" ||
               ext == L".7z" || ext == L".rar") {
        result.kind = core::PreviewKind::Unsupported;
        ok = false;
    } else {
        // ZIP listing for .zip/.zipx/.cbz and any file carrying a ZIP signature (central
        // directory only; no extraction, no disk writes, no execution).
        std::vector<unsigned char> prefix;
        const bool zip_ext = ext == L".zip" || ext == L".zipx" || ext == L".cbz";
        bool zip_sig = false;
        if (!zip_ext && !(cancel && cancel->cancelled.load()) && read_file_prefix(path, 4, prefix) &&
            prefix.size() >= 2 && prefix[0] == 'P' && prefix[1] == 'K') {
            zip_sig = (prefix.size() >= 4 && (prefix[2] == 3 || prefix[2] == 5 || prefix[2] == 7));
        }
        if (zip_ext || zip_sig) {
            result.kind = core::PreviewKind::Archive;
            result.format = zip_ext ? ext_label(name) : L"ZIP";
            if (!(cancel && cancel->cancelled.load())) {
                const bool listed = decode_zip_listing(path, result);
                result.format = zip_ext ? ext_label(name) : L"ZIP";
                ok = listed;
                if (!listed)
                    result.ok = false;
            }
        } else {
            result.kind = core::PreviewKind::Unsupported;
            ok = false;
        }
    }
    if (cancel && cancel->cancelled.load()) {
        result.ok = false;
        result.cancelled = true;
        result.bgra.clear();
        result.text.clear();
        ok = false;
    }
    result.ok = ok && !result.cancelled;
    if (SUCCEEDED(com))
        CoUninitialize();
    return result.ok;
}

}  // namespace platform
