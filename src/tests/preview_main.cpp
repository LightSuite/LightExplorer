// Dev-only real-fixture preview harness (not packaged): runs the actual platform preview
// decoder over generated fixture files under build/qa/preview-fixtures, validates dimensions,
// aspect ratio, sample colours, timing and graceful corrupt handling, and renders real
// preview-pane PNG captures through ExplorerApp.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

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

#include "core/model.h"
#include "fake_platform.h"
#include "platform/preview_decode.h"
#include "ui/explorer_app.h"
#include "ui/gfx.h"
#include "ui/metrics.h"
#include "ui/text.h"

using namespace ui;

namespace {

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

struct Row {
    std::wstring file;
    std::wstring mode;
    std::wstring kind;
    int min_w = 0, min_h = 0, lmin_w = 0, lmin_h = 0;
    double aspect = 0.0;
    std::wstring samples;
    std::wstring notes;
};

std::wstring widen(const std::string& s)
{
    if (s.empty())
        return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string narrow(const std::wstring& s)
{
    if (s.empty())
        return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring kind_name(core::PreviewKind kind)
{
    switch (kind) {
    case core::PreviewKind::Image: return L"Image";
    case core::PreviewKind::Text: return L"Text";
    case core::PreviewKind::Audio: return L"Audio";
    case core::PreviewKind::Video: return L"Video";
    case core::PreviewKind::Pdf: return L"Pdf";
    case core::PreviewKind::Office: return L"Office";
    case core::PreviewKind::Archive: return L"Archive";
    case core::PreviewKind::Document: return L"Document";
    case core::PreviewKind::Unsupported: return L"Unsupported";
    default: return L"None";
    }
}

struct Sample {
    double x = 0, y = 0;
    int r = 0, g = 0, b = 0;
};

std::vector<Sample> parse_samples(const std::wstring& spec)
{
    std::vector<Sample> out;
    std::wstringstream ss(spec);
    std::wstring item;
    while (std::getline(ss, item, L';')) {
        if (item.empty())
            continue;
        std::wstringstream is(item);
        std::wstring part;
        Sample s;
        int idx = 0;
        while (std::getline(is, part, L',')) {
            const double v = _wtof(part.c_str());
            if (idx == 0) s.x = v;
            else if (idx == 1) s.y = v;
            else if (idx == 2) s.r = static_cast<int>(v);
            else if (idx == 3) s.g = static_cast<int>(v);
            else if (idx == 4) s.b = static_cast<int>(v);
            ++idx;
        }
        if (idx == 5)
            out.push_back(s);
    }
    return out;
}

bool check_samples(const core::PreviewResult& r, const std::vector<Sample>& samples, std::wstring& detail)
{
    if (r.w <= 0 || r.h <= 0 || r.bgra.size() < static_cast<size_t>(r.w) * static_cast<size_t>(r.h))
        return false;
    const int tol = 52;
    for (const Sample& s : samples) {
        const int px = std::clamp(static_cast<int>(std::lround(s.x * (r.w - 1))), 0, r.w - 1);
        const int py = std::clamp(static_cast<int>(std::lround(s.y * (r.h - 1))), 0, r.h - 1);
        const uint32_t p = r.bgra[static_cast<size_t>(py) * r.w + px];
        const int a = static_cast<int>(p >> 24);
        int b = static_cast<int>(p & 0xFF);
        int g = static_cast<int>((p >> 8) & 0xFF);
        int rr = static_cast<int>((p >> 16) & 0xFF);
        if (a > 0 && a < 255) {
            b = std::min(255, b * 255 / a);
            g = std::min(255, g * 255 / a);
            rr = std::min(255, rr * 255 / a);
        }
        if (std::abs(rr - s.r) > tol || std::abs(g - s.g) > tol || std::abs(b - s.b) > tol) {
            detail += L" sample(" + std::to_wstring(s.x) + L"," + std::to_wstring(s.y) + L") got " +
                      std::to_wstring(rr) + L"," + std::to_wstring(g) + L"," + std::to_wstring(b) + L" want " +
                      std::to_wstring(s.r) + L"," + std::to_wstring(s.g) + L"," + std::to_wstring(s.b);
            return false;
        }
    }
    return true;
}

bool non_blank(const core::PreviewResult& r)
{
    if (r.w <= 0 || r.h <= 0 || r.bgra.size() < static_cast<size_t>(r.w) * static_cast<size_t>(r.h))
        return false;
    const uint32_t base = r.bgra[0] & 0x00FFFFFFu;
    size_t diff = 0;
    uint32_t distinct[8] = {};
    int nd = 0;
    for (uint32_t p : r.bgra) {
        const uint32_t c = p & 0x00FFFFFFu;
        if (c != base)
            ++diff;
        bool seen = false;
        for (int i = 0; i < nd; ++i)
            if (distinct[i] == c)
                seen = true;
        if (!seen && nd < 8)
            distinct[nd++] = c;
    }
    return diff >= static_cast<size_t>(r.w) * static_cast<size_t>(r.h) / 100 && nd >= 2;
}

bool contains_all(const std::wstring& text, std::initializer_list<const wchar_t*> needles)
{
    for (const wchar_t* n : needles)
        if (text.find(n) == std::wstring::npos)
            return false;
    return true;
}

// Office/ZIP content assertions per generated fixture.
bool check_office_archive_content(const std::wstring& file, const core::PreviewResult& r, std::wstring& why)
{
    if (file == L"sample.docx") {
        if (!contains_all(r.text, { L"Preview QA Heading", L"Word preview test paragraph", L"Alpha", L"Beta",
                                    L"Trailing summary line" })) {
            why += L" docx text missing";
            return false;
        }
        return true;
    }
    if (file == L"sample.xlsx") {
        if (!contains_all(r.text, { L"Item", L"Value", L"Alpha", L"Beta", L"Gamma", L"30" })) {
            why += L" xlsx text missing";
            return false;
        }
        return true;
    }
    if (file == L"sample.pptx") {
        if (!contains_all(r.text, { L"Preview QA Slide", L"Native PPTX preview test body" })) {
            why += L" pptx text missing";
            return false;
        }
        return true;
    }
    struct ZipExpect { const wchar_t* file; size_t total, files, dirs; bool encrypted; };
    static const ZipExpect kZip[] = {
        { L"sample.zip", 6, 4, 2, false }, { L"sample.cbz", 2, 2, 0, false },
        { L"sample.zipx", 6, 4, 2, false }, { L"unicode_long.zip", 3, 2, 1, false },
        { L"many.zip", 140, 130, 10, false }, { L"encrypted.zip", 3, 2, 1, true },
        { L"empty.zip", 0, 0, 0, false }, { L"zip64.zip", 1, 1, 0, false },
    };
    for (const ZipExpect& z : kZip) {
        if (file == z.file) {
            if (r.kind != core::PreviewKind::Archive || !r.ok || r.archive_total != z.total ||
                r.archive_files != z.files || r.archive_dirs != z.dirs ||
                r.archive_has_encrypted != z.encrypted) {
                why += L" zip summary mismatch total=" + std::to_wstring(r.archive_total) + L" files=" +
                       std::to_wstring(r.archive_files) + L" dirs=" + std::to_wstring(r.archive_dirs);
                return false;
            }
            if (r.archive_total > 0 && (r.archive_entries.empty() || r.archive_compressed == 0 ||
                                        r.archive_uncompressed == 0)) {
                why += L" zip entries/sizes missing";
                return false;
            }
            if (file == L"sample.zip") {
                if (r.archive_entries.size() != 6 || r.archive_entries[0].name != L"folder/" ||
                    !r.archive_entries[0].is_dir || r.archive_entries[5].name != L"notes.md") {
                    why += L" zip order/nested entries";
                    return false;
                }
            }
            if (file == L"unicode_long.zip") {
                if (r.archive_entries.size() != 3 ||
                    r.archive_entries[1].name != L"documentos/日本語ファイル名.txt") {
                    why += L" zip unicode name";
                    return false;
                }
            }
            if (file == L"many.zip" && r.archive_entries.size() != 140) {
                why += L" zip many entries count";
                return false;
            }
            if (file == L"encrypted.zip") {
                bool enc_seen = false;
                for (const auto& ae : r.archive_entries)
                    if (ae.encrypted && ae.name == L"secret.txt")
                        enc_seen = true;
                if (!enc_seen) {
                    why += L" encrypted entry flag";
                    return false;
                }
            }
            if (file == L"empty.zip" && r.message.empty()) {
                why += L" empty zip message";
                return false;
            }
            return true;
        }
    }
    return true;
}

struct DecodeOutcome {
    core::PreviewResult result;
    double ms = 0.0;
};

DecodeOutcome decode_one(const std::wstring& path, int box_w, int box_h)
{
    DecodeOutcome out;
    const auto t0 = std::chrono::steady_clock::now();
    platform::decode_preview_file(path, box_w, box_h, nullptr, out.result);
    const auto t1 = std::chrono::steady_clock::now();
    out.ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return out;
}

bool render_capture(const std::filesystem::path& out_png, const std::wstring& fixture_path,
                    const std::wstring& fixture_name, int w, int h, int dpi, int pane_width)
{
    tests::FakePlatform fake;
    fake.seed_standard();
    const std::wstring folder = L"C:\\PreviewQA";
    fake.put_dir(folder, 134116992000000000ull);
    const std::wstring full = core::join_path(folder, fixture_name);
    uint64_t size = 0;
    std::error_code ec;
    const auto sz = std::filesystem::file_size(std::filesystem::path(fixture_path), ec);
    if (!ec)
        size = static_cast<uint64_t>(sz);
    fake.put_file(full, size, 134116992000000000ull);
    const std::wstring real_fixture = fixture_path;
    fake.real_preview_decoder = [real_fixture](const std::wstring&, int max_w, int max_h,
                                               core::PreviewResult& result) {
        return platform::decode_preview_file(real_fixture, max_w, max_h, nullptr, result);
    };
    core::Settings s;
    s.theme_mode = 1;
    s.view_mode = static_cast<int>(core::ViewMode::Large);
    s.preview_pane = true;
    s.details_pane = false;
    s.preview_pane_width = pane_width;
    fake.set_settings(s);
    ExplorerApp app(fake, nullptr);
    app.set_dpi(dpi);
    app.set_size(w, h);
    app.initialize();
    app.navigate(folder);
    if (app.visuals().empty() || app.visuals()[0].item != 0)
        return false;
    const Visual v = app.visuals()[0];
    const RECT vp = app.layout().content_viewport;
    const int cx = static_cast<int>(vp.left + (v.rect.left + v.rect.right) / 2);
    const int cy = static_cast<int>(vp.top + (v.rect.top + v.rect.bottom) / 2) - app.tab().scroll_y;
    app.mouse_move(cx, cy);
    app.mouse_down(cx, cy, false, false, false, false);
    app.mouse_up(cx, cy, false);
    if (core::selected_count(app.tab().selected) != 1 || !app.preview_pane())
        return false;
    // First paint triggers the synchronous real decoder via the FakePlatform hook; second paint
    // reads the resolved cache entry (same frame path as the async UI).
    const auto px = render_pixels(app, w, h, dpi);
    std::error_code ec2;
    std::filesystem::create_directories(out_png.parent_path(), ec2);
    if (!write_png(out_png.wstring(), w, h, px))
        return false;
    return true;
}

struct MemStat {
    uint64_t ws_kb = 0;
    uint64_t private_kb = 0;
    double cpu_ms = 0.0;
};

MemStat sample_memory()
{
    MemStat m;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        m.ws_kb = pmc.WorkingSetSize / 1024;
        m.private_kb = pmc.PrivateUsage / 1024;
    }
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
        auto ft_ms = [](const FILETIME& ft) {
            const uint64_t v = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
            return static_cast<double>(v) / 10000.0;  // 100ns -> ms
        };
        m.cpu_ms = ft_ms(kernel) + ft_ms(user);
    }
    return m;
}

bool click_arr_item(ExplorerApp& app, int arr_index)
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
    const int x = static_cast<int>(vp.left + (found->rect.left + found->rect.right) / 2);
    const int y = static_cast<int>(vp.top + (found->rect.top + found->rect.bottom) / 2) - app.tab().scroll_y;
    app.mouse_move(x, y);
    app.mouse_down(x, y, false, false, false, false);
    app.mouse_up(x, y, false);
    return true;
}

void click_layout_rect(ExplorerApp& app, const RECT& r)
{
    const int cx = static_cast<int>((r.left + r.right) / 2);
    const int cy = static_cast<int>((r.top + r.bottom) / 2);
    app.mouse_move(cx, cy);
    app.mouse_down(cx, cy, false, false, false, false);
    app.mouse_up(cx, cy, false);
}

// Process-level preview-off/on cost probe: cache bytes/entries, pending requests, decode count,
// working set/private bytes and CPU time. Uses real fixture files through the real decoder.
bool run_cost_probe(const std::filesystem::path& fdir, const std::function<void(const std::wstring&)>& emit)
{
    struct Item { const wchar_t* name; };
    static const Item kItems[] = { { L"psd_highres.psd" }, { L"sample.pdf" }, { L"sample.docx" },
                                   { L"sample.xlsx" }, { L"sample.pptx" }, { L"sample.zip" } };
    tests::FakePlatform fake;
    fake.seed_standard();
    const std::wstring folder = L"C:\\PreviewCost";
    fake.put_dir(folder, 134116992000000000ull);
    std::map<std::wstring, std::wstring> real_by_name;
    for (const Item& it : kItems) {
        std::error_code ec;
        const std::filesystem::path abs = std::filesystem::absolute(fdir / it.name, ec);
        uint64_t size = 0;
        const auto fs = std::filesystem::file_size(abs, ec);
        if (!ec)
            size = static_cast<uint64_t>(fs);
        fake.put_file(core::join_path(folder, it.name), size, 134116992000000000ull);
        real_by_name[it.name] = abs.wstring();
    }
    fake.real_preview_decoder = [real_by_name](const std::wstring& path, int max_w, int max_h,
                                               core::PreviewResult& result) {
        const std::wstring name = core::file_name(path);
        const auto it = real_by_name.find(name);
        if (it == real_by_name.end())
            return false;
        return platform::decode_preview_file(it->second, max_w, max_h, nullptr, result);
    };
    core::Settings s;
    s.theme_mode = 1;
    s.view_mode = static_cast<int>(core::ViewMode::Large);
    s.preview_pane = false;
    s.details_pane = false;
    fake.set_settings(s);
    ExplorerApp app(fake, nullptr);
    app.set_dpi(96);
    app.set_size(1500, 900);
    app.initialize();
    app.navigate(folder);
    click_arr_item(app, 0);
    for (int i = 0; i < 2; ++i) {
        const auto px = render_pixels(app, 1500, 900, 96);
        (void)px;
    }
    const MemStat off = sample_memory();
    const int req_off = fake.preview_requests;
    const bool off_ok = req_off == 0 && app.preview_cache_size() == 0 && app.preview_cache_bytes() == 0 &&
                        app.preview_pending_count() == 0 && !app.preview_refresh_pending();
    emit(L"COST_PROBE preview_off ws_kb=" + std::to_wstring(off.ws_kb) + L" private_kb=" +
         std::to_wstring(off.private_kb) + L" cpu_ms=" + std::to_wstring(static_cast<int>(off.cpu_ms)) +
         L" requests=" + std::to_wstring(req_off) + L" cache=" + std::to_wstring(app.preview_cache_size()) +
         L" bytes=" + std::to_wstring(app.preview_cache_bytes()) + L" pending=" +
         std::to_wstring(app.preview_pending_count()) + (off_ok ? L" PASS" : L" FAIL"));

    click_layout_rect(app, app.layout().btn_preview);
    for (int i = 0; i < static_cast<int>(sizeof(kItems) / sizeof(kItems[0])); ++i) {
        click_arr_item(app, i);
        for (int p = 0; p < 2; ++p) {
            const auto px = render_pixels(app, 1500, 900, 96);
            (void)px;
        }
    }
    const MemStat on = sample_memory();
    const bool on_ok = app.preview_pane() && app.preview_cache_size() >= 4 && app.preview_cache_bytes() > 0 &&
                       fake.preview_requests >= 4 && app.preview_pending_count() == 0;
    emit(L"COST_PROBE preview_on ws_kb=" + std::to_wstring(on.ws_kb) + L" private_kb=" +
         std::to_wstring(on.private_kb) + L" cpu_ms=" + std::to_wstring(static_cast<int>(on.cpu_ms)) +
         L" requests=" + std::to_wstring(fake.preview_requests) + L" cache=" +
         std::to_wstring(app.preview_cache_size()) + L" bytes=" + std::to_wstring(app.preview_cache_bytes()) +
         L" pending=" + std::to_wstring(app.preview_pending_count()) + (on_ok ? L" PASS" : L" FAIL"));
    emit(L"COST_DELTA on_off ws_kb=" + std::to_wstring(on.ws_kb > off.ws_kb ? on.ws_kb - off.ws_kb : 0) +
         L" private_kb=" + std::to_wstring(on.private_kb > off.private_kb ? on.private_kb - off.private_kb : 0) +
         L" cpu_ms=" + std::to_wstring(static_cast<int>(on.cpu_ms - off.cpu_ms)));

    const int req_before_off = fake.preview_requests;
    click_layout_rect(app, app.layout().btn_preview);  // turn Preview off
    const bool cleared = !app.preview_pane() && app.preview_cache_size() == 0 &&
                         app.preview_cache_bytes() == 0 && app.preview_pending_count() == 0 &&
                         !app.preview_refresh_pending();
    click_arr_item(app, 1);
    for (int i = 0; i < 2; ++i) {
        const auto px = render_pixels(app, 1500, 900, 96);
        (void)px;
    }
    const MemStat off_after = sample_memory();
    const bool off_after_ok = cleared && fake.preview_requests == req_before_off &&
                              app.preview_cache_size() == 0 && app.preview_cache_bytes() == 0 &&
                              app.preview_pending_count() == 0 && !app.preview_refresh_pending();
    emit(L"COST_PROBE preview_off_after ws_kb=" + std::to_wstring(off_after.ws_kb) + L" private_kb=" +
         std::to_wstring(off_after.private_kb) + L" cpu_ms=" +
         std::to_wstring(static_cast<int>(off_after.cpu_ms)) + L" requests_delta=" +
         std::to_wstring(fake.preview_requests - req_before_off) + L" cache=" +
         std::to_wstring(app.preview_cache_size()) + L" bytes=" + std::to_wstring(app.preview_cache_bytes()) +
         L" pending=" + std::to_wstring(app.preview_pending_count()) + (off_after_ok ? L" PASS" : L" FAIL"));
    return off_ok && on_ok && off_after_ok;
}

std::wstring base_stem(const std::wstring& file)
{
    std::wstring out;
    out.reserve(file.size());
    for (wchar_t ch : file) {
        const bool ok = (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9');
        out.push_back(ok ? ch : L'_');
    }
    return out;
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    std::wstring fixtures = L"build\\qa\\preview-fixtures";
    std::wstring out_dir = L"build\\qa\\preview";
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--fixtures" && i + 1 < argc)
            fixtures = argv[++i];
        else if (a == L"--out" && i + 1 < argc)
            out_dir = argv[++i];
    }
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (!text_init()) {
        std::printf("PREVIEW_FAIL text_init\n");
        if (SUCCEEDED(com))
            CoUninitialize();
        return 1;
    }
    std::filesystem::path fdir(fixtures);
    std::filesystem::path odir(out_dir);
    std::error_code ec;
    std::filesystem::create_directories(odir, ec);
    std::ifstream in((fdir / "manifest.tsv").string());
    if (!in) {
        std::printf("PREVIEW_FAIL missing %ls\n", (fdir / "manifest.tsv").wstring().c_str());
        text_shutdown();
        if (SUCCEEDED(com))
            CoUninitialize();
        return 1;
    }
    std::vector<Row> rows;
    std::string line;
    std::getline(in, line);  // header
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        std::vector<std::string> cols;
        std::stringstream ss(line);
        std::string c;
        while (std::getline(ss, c, '\t'))
            cols.push_back(c);
        if (cols.size() < 10)
            continue;
        Row r;
        r.file = widen(cols[0]);
        r.mode = widen(cols[1]);
        r.kind = widen(cols[2]);
        r.min_w = std::atoi(cols[3].c_str());
        r.min_h = std::atoi(cols[4].c_str());
        r.lmin_w = std::atoi(cols[5].c_str());
        r.lmin_h = std::atoi(cols[6].c_str());
        r.aspect = std::atof(cols[7].c_str());
        r.samples = widen(cols[8]);
        r.notes = widen(cols[9]);
        rows.push_back(std::move(r));
    }

    int required_total = 0, required_pass = 0;
    int corrupt_total = 0, corrupt_pass = 0;
    int optional_total = 0, optional_pass = 0;
    int captures = 0, capture_fail = 0;
    std::wstring log;
    auto emit = [&](const std::wstring& s) {
        std::printf("%ls\n", s.c_str());
        log += s + L"\n";
    };

    bool probe_ok = run_cost_probe(fdir, emit);

    const int kBoxW = 448, kBoxH = 706;
    const int kLargeW = 900, kLargeH = 1300;
    for (const Row& r : rows) {
        std::error_code abs_ec;
        const std::wstring path =
            std::filesystem::absolute(fdir / r.file, abs_ec).wstring();
        std::error_code fec;
        if (!std::filesystem::exists(std::filesystem::path(path), fec)) {
            emit(L"PREVIEW " + r.file + L" FAIL missing-fixture");
            if (r.mode == L"required") {
                ++required_total;
            } else if (r.mode == L"corrupt") {
                ++corrupt_total;
            } else {
                ++optional_total;
            }
            continue;
        }
        const DecodeOutcome d = decode_one(path, kBoxW, kBoxH);
        const core::PreviewResult& res = d.result;
        const double aspect = res.h > 0 ? static_cast<double>(res.w) / res.h : 0.0;
        bool ok = false;
        std::wstring why;
        if (r.mode == L"corrupt") {
            ok = !res.ok;  // graceful rejection, no crash
            if (ok && r.kind == L"Unsupported" && res.kind != core::PreviewKind::Unsupported)
                ok = false;
            if (ok && r.kind == L"Archive" && (res.kind != core::PreviewKind::Archive || res.message.empty()))
                ok = false;
            if (ok && r.kind == L"Office" && res.kind != core::PreviewKind::Office)
                ok = false;
            if (!ok)
                why = L" corrupt fixture unexpectedly decoded";
        } else if (r.mode == L"optional") {
            ok = res.kind == core::PreviewKind::Audio && (res.ok || res.w == 0);
            if (res.ok && res.w > 0) {
                std::wstring sd;
                if (!check_samples(res, parse_samples(r.samples), sd)) {
                    ok = false;
                    why += sd;
                }
            }
        } else if (r.kind == L"Archive") {
            ok = res.ok && res.kind == core::PreviewKind::Archive;
            if (!ok)
                why = L" expected Archive ok";
            if (ok && !check_office_archive_content(r.file, res, why))
                ok = false;
        } else {
            ok = res.ok && kind_name(res.kind) == r.kind;
            if (!ok)
                why = L" expected kind " + r.kind + L" ok";
            if (ok && kind_name(res.kind) == L"Text") {
                ok = !res.text.empty();
                if (!ok)
                    why += L" empty-text";
            } else if (ok) {
                if (res.w <= 0 || res.h <= 0 || res.bgra.empty()) {
                    ok = false;
                    why += L" no-pixels";
                }
                if (ok && !non_blank(res)) {
                    ok = false;
                    why += L" blank-image";
                }
                if (ok && res.w < r.min_w)
                    why += L" width<" + std::to_wstring(r.min_w);
                if (ok && res.h < r.min_h)
                    why += L" height<" + std::to_wstring(r.min_h);
                if (ok && r.aspect > 0 && std::fabs(aspect - r.aspect) > 0.08)
                    why += L" aspect=" + std::to_wstring(aspect) + L" want " + std::to_wstring(r.aspect);
                if (ok) {
                    std::wstring sd;
                    if (!check_samples(res, parse_samples(r.samples), sd)) {
                        ok = false;
                        why += sd;
                    }
                }
                if (ok && r.kind == L"Office" && !check_office_archive_content(r.file, res, why))
                    ok = false;
                if (!why.empty())
                    ok = false;
            }
        }
        // Large/fullscreen decode check (sharpness at maximized 144 DPI-ish pane box).
        bool large_ok = true;
        std::wstring large_detail;
        if (r.mode == L"required" && r.lmin_w > 0) {
            const DecodeOutcome dl = decode_one(path, kLargeW, kLargeH);
            large_ok = dl.result.ok && dl.result.w >= r.lmin_w && dl.result.h >= r.lmin_h;
            if (large_ok && r.aspect > 0) {
                const double la = dl.result.h > 0 ? static_cast<double>(dl.result.w) / dl.result.h : 0.0;
                if (std::fabs(la - r.aspect) > 0.08)
                    large_ok = false;
            }
            if (large_ok) {
                std::wstring sd;
                if (!check_samples(dl.result, parse_samples(r.samples), sd)) {
                    large_ok = false;
                    large_detail = sd;
                }
                if (large_ok && (r.kind == L"Office" || !non_blank(dl.result))) {
                    if (r.kind == L"Office") {
                        if (!non_blank(dl.result) || !check_office_archive_content(r.file, dl.result, large_detail))
                            large_ok = false;
                    } else {
                        large_ok = false;
                        large_detail += L" blank-large";
                    }
                }
            } else if (large_detail.empty()) {
                large_detail = L" large w=" + std::to_wstring(dl.result.w) + L" h=" + std::to_wstring(dl.result.h) +
                               L" want>=" + std::to_wstring(r.lmin_w) + L"x" + std::to_wstring(r.lmin_h);
            }
            if (!large_ok)
                ok = false;
            emit(L"PREVIEW_LARGE " + r.file + (large_ok ? L" PASS" : L" FAIL") + L" w=" +
                 std::to_wstring(dl.result.w) + L" h=" + std::to_wstring(dl.result.h) + L" ms=" +
                 std::to_wstring(static_cast<int>(dl.ms)) + large_detail);
        }
        // Rendered preview-pane capture through the real app paint path.
        const std::wstring stem = base_stem(r.file);
        const std::wstring png = (odir / (L"pane_" + stem + L"_light-96.png")).wstring();
        if (!render_capture(png, path, r.file, 1600, 900, 96, 480)) {
            ++capture_fail;
            emit(L"CAPTURE " + r.file + L" FAIL");
        } else {
            ++captures;
        }
        // Large/fullscreen captures for the key visual formats (96 and 144 DPI).
        const bool large_visual =
            (r.file == L"sample.pdf" || r.file == L"sample.ai" || r.file == L"psd_highres.psd" ||
             r.file == L"psb_highres.psb" || r.file == L"eps_tiff.eps" || r.file == L"sample.png" ||
             r.file == L"wide.png" || r.file == L"tall.png" || r.file == L"psd_rle.psd" ||
             r.file == L"sample.docx" || r.file == L"sample.xlsx" || r.file == L"sample.pptx" ||
             r.file == L"sample.zip" || r.file == L"many.zip");
        if (large_visual) {
            const std::wstring png96 = (odir / (L"large_" + stem + L"_light-96.png")).wstring();
            if (!render_capture(png96, path, r.file, 1920, 1080, 96, 600))
                ++capture_fail;
            else
                ++captures;
            if (r.file == L"sample.pdf" || r.file == L"psd_highres.psd" || r.file == L"psb_highres.psb" ||
                r.file == L"eps_tiff.eps" || r.file == L"wide.png" || r.file == L"sample.docx" ||
                r.file == L"sample.xlsx" || r.file == L"sample.pptx" || r.file == L"sample.zip" ||
                r.file == L"many.zip") {
                const std::wstring png144 = (odir / (L"large_" + stem + L"_light-144.png")).wstring();
                if (!render_capture(png144, path, r.file, 2880, 1620, 144, 600))
                    ++capture_fail;
                else
                    ++captures;
            }
        }
        const bool sidebar_visual =
            (r.file == L"sample.png" || r.file == L"sample.pdf" || r.file == L"psd_highres.psd" ||
             r.file == L"sample.docx" || r.file == L"sample.xlsx" || r.file == L"sample.pptx" ||
             r.file == L"sample.zip" || r.file == L"many.zip");
        if (sidebar_visual) {
            const std::wstring png275 = (odir / (L"sidebar_" + stem + L"_light-96.png")).wstring();
            if (!render_capture(png275, path, r.file, 1600, 900, 96, 275))
                ++capture_fail;
            else
                ++captures;
        }

        if (r.mode == L"required") {
            ++required_total;
            if (ok)
                ++required_pass;
        } else if (r.mode == L"corrupt") {
            ++corrupt_total;
            if (ok)
                ++corrupt_pass;
        } else if (r.mode == L"optional") {
            ++optional_total;
            if (ok)
                ++optional_pass;
        }
        std::wstring line_out = L"PREVIEW " + r.file + L" mode=" + r.mode + L" kind=" + kind_name(res.kind) +
                                L" ok=" + (res.ok ? L"1" : L"0") + L" w=" + std::to_wstring(res.w) +
                                L" h=" + std::to_wstring(res.h) + L" aspect=" +
                                std::to_wstring(static_cast<int>(aspect * 1000) / 1000.0) + L" ms=" +
                                std::to_wstring(static_cast<int>(d.ms)) + (ok ? L" PASS" : L" FAIL") + why +
                                (r.mode == L"optional" ? (res.ok ? L" artwork" : L" fallback-no-art") : L"");
        emit(line_out);
    }
    const bool all_ok = required_pass == required_total && corrupt_pass == corrupt_total &&
                        optional_pass == optional_total && capture_fail == 0 && probe_ok;
    if (!probe_ok)
        emit(L"COST_PROBE_FAIL");
    std::wstring summary = L"PREVIEW_MATRIX total=" + std::to_wstring(rows.size()) +
                           L" required=" + std::to_wstring(required_pass) + L"/" + std::to_wstring(required_total) +
                           L" corrupt=" + std::to_wstring(corrupt_pass) + L"/" + std::to_wstring(corrupt_total) +
                           L" optional=" + std::to_wstring(optional_pass) + L"/" + std::to_wstring(optional_total) +
                           L" captures=" + std::to_wstring(captures) + L" capture_fails=" +
                           std::to_wstring(capture_fail);
    emit(summary);
    emit(all_ok ? L"PREVIEW_OK" : L"PREVIEW_FAILED");
    std::ofstream out((odir / "summary.txt").string());
    out << narrow(log);
    text_shutdown();
    if (SUCCEEDED(com))
        CoUninitialize();
    return all_ok ? 0 : 1;
}
