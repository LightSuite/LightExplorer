#include "win32_platform.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cwchar>
#include <list>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include <initguid.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <knownfolders.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <exdisp.h>
#include <shldisp.h>
#include <shlwapi.h>
#include <tlhelp32.h>
#include <propidl.h>
#include <propsys.h>
#include <wincodec.h>
#include <gdiplus.h>

#include "app_version.h"
#include "core/diag_log.h"
#include "core/explorer_context.h"
#include "disk_scan.h"
#include "lightlink.h"
#include "preview_decode.h"
#include "recycle_bin.h"
#include "search_index.h"
#include "shell_image.h"
#include "shell_menu_host.h"
#include "taskbar_pin.h"
#include "update.h"
#include "work_pool.h"

namespace platform {

namespace {
constexpr const char* kLinkKeyExplorer = "explorer";
}

struct Win32Platform::Shared {
    Dispatch dispatch;
    std::mutex disk_usage_mu;
    std::shared_ptr<core::CancelToken> disk_usage_token;
};

namespace {

std::wstring win_error(DWORD err)
{
    wchar_t* buffer = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                       FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, err, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring text = (n && buffer) ? std::wstring(buffer, n) : (L"Error " + std::to_wstring(err));
    if (buffer)
        LocalFree(buffer);
    text = core::trim(text);
    while (!text.empty() && (text.back() == L'.' || text.back() == L' '))
        text.pop_back();
    return text;
}

// Human-readable OS/HRESULT error text for native operation failures and task dialogs.
std::wstring hr_error_text(HRESULT hr)
{
    if (hr == E_ABORT || hr == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        return L"The operation was canceled.";
    if (HRESULT_FACILITY(hr) == FACILITY_WIN32) {
        const std::wstring sys = win_error(static_cast<DWORD>(HRESULT_CODE(hr)));
        if (!sys.empty() && sys.rfind(L"Error ", 0) != 0)
            return sys;
    }
    wchar_t* buffer = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                       FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, static_cast<DWORD>(hr), 0,
                                   reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring text = (n && buffer) ? std::wstring(buffer, n) : std::wstring();
    if (buffer)
        LocalFree(buffer);
    text = core::trim(text);
    while (!text.empty() && (text.back() == L'.' || text.back() == L' '))
        text.pop_back();
    if (!text.empty())
        return text;
    wchar_t hex[32]{};
    swprintf(hex, 32, L"Error 0x%08X", static_cast<unsigned>(hr));
    return hex;
}

// Real shell type names (SHGetFileInfoW, respecting file associations such as .zip ->
// LightCompressor when installed), cached per extension/<dir> for the worker enumeration.
std::wstring shell_type_name_cached(const std::wstring& path, const std::wstring& name, bool is_dir)
{
    const std::wstring key = is_dir ? std::wstring(L"<dir>") : core::extension_lower(name);
    static std::mutex mu;
    static std::unordered_map<std::wstring, std::wstring> cache;
    {
        std::lock_guard<std::mutex> lock(mu);
        const auto it = cache.find(key);
        if (it != cache.end() && !it->second.empty())
            return it->second;
    }
    std::wstring type;
    // Association probe first (no per-file disk access): a real-path SHGetFileInfo call costs
    // ~3-4x more on cold shell association init and enumeration runs before the folder paints.
    const std::wstring ext = core::extension_lower(name);
    const std::wstring probe = is_dir ? std::wstring(L"folder")
                                      : (ext.empty() ? std::wstring(L"file") : (L"x" + ext));
    const DWORD attrs = is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(probe.c_str(), attrs, &sfi, sizeof(sfi),
                       SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES) &&
        sfi.szTypeName[0]) {
        type = sfi.szTypeName;
    } else if (SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_TYPENAME) && sfi.szTypeName[0]) {
        // Existing path fallback (no forced attributes) for shell types without an association.
        type = sfi.szTypeName;
    }
    if (type.empty())
        type = core::type_name_for(name, is_dir);
    std::lock_guard<std::mutex> lock(mu);
    if (cache.size() < 512)
        cache.emplace(key, type);
    return type;
}

std::wstring shell_known_folder(REFKNOWNFOLDERID id)
{
    PWSTR raw = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw)) && raw)
        out = raw;
    if (raw)
        CoTaskMemFree(raw);
    return out;
}

// The shell's Known Folder API can synchronously wait on profile/redirected-folder providers
// during login (seconds on domain machines or when folder redirection is still being applied).
// Read the same values from the already-expanded User Shell Folders registry key instead —
// always populated before any process starts, no shell provider involved.
static std::wstring startup_user_folder(const wchar_t* value_name, const std::wstring& fallback)
{
    wchar_t raw[32768]{};
    DWORD bytes = sizeof(raw);
    DWORD type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders",
                     value_name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, &type, raw, &bytes) != ERROR_SUCCESS ||
        raw[0] == L'\0')
        return fallback;
    wchar_t expanded[32768]{};
    const DWORD count = ExpandEnvironmentStringsW(raw, expanded, static_cast<DWORD>(std::size(expanded)));
    if (count == 0 || count > static_cast<DWORD>(std::size(expanded)))
        return raw;
    return expanded;
}

static std::wstring startup_env(const wchar_t* name)
{
    wchar_t value[32768]{};
    const DWORD n = GetEnvironmentVariableW(name, value, static_cast<DWORD>(std::size(value)));
    return (n > 0 && n < static_cast<DWORD>(std::size(value))) ? std::wstring(value, n) : std::wstring();
}

bool read_file_bytes(const std::wstring& path, std::vector<unsigned char>& out, size_t max_bytes,
                     bool& too_large)
{
    out.clear();
    too_large = false;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(file, &size) && size.QuadPart > static_cast<LONGLONG>(max_bytes)) {
        out.resize(max_bytes);
        too_large = true;
    } else {
        out.resize(static_cast<size_t>(std::min<LONGLONG>(size.QuadPart, static_cast<LONGLONG>(max_bytes))));
    }
    size_t total = 0;
    while (total < out.size()) {
        DWORD got = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(out.size() - total, 64 * 1024));
        if (!ReadFile(file, out.data() + total, want, &got, nullptr) || got == 0)
            break;
        total += got;
    }
    out.resize(total);
    CloseHandle(file);
    return true;
}

std::wstring utf8_to_wide(const unsigned char* data, size_t size)
{
    if (size == 0)
        return std::wstring();
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int need = MultiByteToWideChar(cp, flags, reinterpret_cast<const char*>(data), static_cast<int>(size),
                                   nullptr, 0);
    if (need <= 0) {
        cp = CP_ACP;
        flags = 0;
        need = MultiByteToWideChar(cp, flags, reinterpret_cast<const char*>(data), static_cast<int>(size),
                                   nullptr, 0);
    }
    if (need <= 0)
        return std::wstring();
    std::wstring out(static_cast<size_t>(need), L'\0');
    MultiByteToWideChar(cp, flags, reinterpret_cast<const char*>(data), static_cast<int>(size), out.data(), need);
    return out;
}

std::wstring decode_text_bytes(const std::vector<unsigned char>& bytes)
{
    if (bytes.empty())
        return std::wstring();
    // UTF-16 LE BOM.
    if (bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
        const size_t count = (bytes.size() - 2) / 2;
        std::wstring out(count, L'\0');
        if (count)
            memcpy(out.data(), bytes.data() + 2, count * sizeof(wchar_t));
        return out;
    }
    size_t offset = 0;
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
        offset = 3;
    return utf8_to_wide(bytes.data() + offset, bytes.size() - offset);
}

std::wstring read_utf8_file(const std::wstring& path, size_t max_bytes)
{
    std::vector<unsigned char> bytes;
    bool too_large = false;
    if (!read_file_bytes(path, bytes, max_bytes, too_large))
        return std::wstring();
    return decode_text_bytes(bytes);
}

bool write_text_atomic(const std::wstring& path, const std::wstring& text)
{
    const size_t slash = path.find_last_of(L'\\');
    const std::wstring dir = slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
    if (!dir.empty())
        CreateDirectoryW(dir.c_str(), nullptr);
    // UTF-8 with BOM.
    std::vector<unsigned char> bytes;
    bytes.reserve(3 + text.size() * 3);
    bytes.push_back(0xEF);
    bytes.push_back(0xBB);
    bytes.push_back(0xBF);
    if (!text.empty()) {
        const int need = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                             nullptr, nullptr);
        if (need > 0) {
            const size_t start = bytes.size();
            bytes.resize(start + static_cast<size_t>(need));
            WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                reinterpret_cast<char*>(bytes.data() + start), need, nullptr, nullptr);
        }
    }
    static std::atomic<uint64_t> temp_seq{ 0 };
    const std::wstring temp = core::unique_temp_file_path(
        path, static_cast<unsigned long>(GetCurrentProcessId()),
        static_cast<unsigned long>(GetCurrentThreadId()), temp_seq.fetch_add(1) + 1);
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    size_t written_total = 0;
    bool ok = true;
    while (written_total < bytes.size()) {
        DWORD written = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(bytes.size() - written_total, 64 * 1024));
        if (!WriteFile(file, bytes.data() + written_total, want, &written, nullptr) || written == 0) {
            ok = false;
            break;
        }
        written_total += written;
    }
    if (ok)
        FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(temp.c_str());
        return false;
    }
    bool moved = false;
    for (int attempt = 0; attempt < 6 && !moved; ++attempt) {
        moved = MoveFileExW(temp.c_str(), path.c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
        if (!moved)
            Sleep(static_cast<DWORD>(2 + attempt * 3));
    }
    if (!moved) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

std::vector<core::FileEntry> enumerate_impl(
    const std::wstring& path, bool show_hidden, core::CancelToken* cancel, std::wstring& error,
    bool& cancelled, const std::function<void(std::vector<core::FileEntry>)>& progress = {})
{
    cancelled = false;
    error.clear();
    std::vector<core::FileEntry> entries;
    if (cancel && cancel->cancelled.load()) {
        cancelled = true;
        return entries;
    }
    if (core::is_recycle_bin_path(path)) {
        entries = platform::enumerate_recycle_bin(error);
        if (cancel && cancel->cancelled.load())
            cancelled = true;
        return entries;
    }
    const std::wstring pattern = core::join_path(path, L"*");
    WIN32_FIND_DATAW fd{};
    HANDLE handle = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                     FIND_FIRST_EX_LARGE_FETCH);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD first = GetLastError();
        if (first == ERROR_INVALID_PARAMETER) {
            handle = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        }
        if (handle == INVALID_HANDLE_VALUE) {
            const DWORD err = GetLastError();
            if (err == ERROR_FILE_NOT_FOUND || err == ERROR_NO_MORE_FILES)
                return entries;  // empty directory
            error = win_error(err);
            return entries;
        }
    }
    // Progressive enumeration: deliver a small first batch quickly so slow/HDD folders start
    // painting items (and their async icons/thumbnails) while the rest of the directory loads.
    constexpr size_t kFirstBatch = 12;
    constexpr size_t kBatch = 64;
    constexpr uint64_t kBatchMs = 50;
    size_t batch_limit = kFirstBatch;
    uint64_t last_flush = GetTickCount64();
    size_t scanned = 0;
    do {
        if (cancel && ((++scanned & 63u) == 0) && cancel->cancelled.load()) {
            cancelled = true;
            break;
        }
        const DWORD attrs = fd.dwFileAttributes;
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0)))
            continue;
        const bool hidden = (attrs & FILE_ATTRIBUTE_HIDDEN) != 0;
        if (!show_hidden && (hidden || (attrs & FILE_ATTRIBUTE_SYSTEM) != 0))
            continue;
        core::FileEntry e;
        e.name = fd.cFileName;
        e.path = core::join_path(path, e.name);
        e.is_dir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        e.is_hidden = hidden;
        e.attrs = attrs;
        e.size = e.is_dir ? 0 : (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        e.mtime = (static_cast<uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
        e.ctime = (static_cast<uint64_t>(fd.ftCreationTime.dwHighDateTime) << 32) | fd.ftCreationTime.dwLowDateTime;
        e.is_image = !e.is_dir && core::is_image_file(e.name);
        e.is_text = !e.is_dir && core::is_text_file(e.name);
        e.type_name = shell_type_name_cached(e.path, e.name, e.is_dir);
        entries.push_back(std::move(e));
        if (progress) {
            const uint64_t now = GetTickCount64();
            if (entries.size() >= batch_limit ||
                (entries.size() >= kFirstBatch && now - last_flush >= kBatchMs)) {
                progress(std::move(entries));
                entries.clear();
                entries.reserve(kBatch);
                batch_limit = kBatch;
                last_flush = GetTickCount64();
            }
        }
    } while (FindNextFileW(handle, &fd));
    FindClose(handle);
    return entries;
}

// Worker-safe drives snapshot. GetDiskFreeSpaceExW/GetVolumeInformationW can block on slow or
// removable media, so request_drives() runs this off the UI thread.
std::vector<core::DriveInfo> list_drives_impl()
{
    std::vector<core::DriveInfo> out;
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if ((mask & (1u << i)) == 0)
            continue;
        const wchar_t letter = static_cast<wchar_t>(L'A' + i);
        std::wstring root;
        root.push_back(letter);
        root += L":\\";
        const UINT type = GetDriveTypeW(root.c_str());
        if (type == DRIVE_UNKNOWN || type == DRIVE_NO_ROOT_DIR)
            continue;
        core::DriveInfo d;
        d.letter = letter;
        d.root = root;
        d.drive_type = type;
        d.type_name = core::format_drive_type(type);
        wchar_t label[261]{};
        wchar_t fs[261]{};
        if (GetVolumeInformationW(root.c_str(), label, 261, nullptr, nullptr, nullptr, fs, 261)) {
            if (type != DRIVE_REMOTE)
                d.label = label;
            d.fs = fs;
        }
        ULARGE_INTEGER avail{}, total{}, free_total{};
        if (GetDiskFreeSpaceExW(root.c_str(), &avail, &total, &free_total)) {
            d.total = total.QuadPart;
            d.free = avail.QuadPart;
        }
        if (type == DRIVE_CDROM && d.total == 0)
            continue;
        d.display_name = core::format_drive_name(d.label, d.type_name, letter);
        out.push_back(std::move(d));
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

// WIC fallback for image files when the shell thumbnail provider is unavailable. The caller
// has already initialized COM for the worker thread.
bool decode_thumbnail_wic(const std::wstring& path, int px, core::CancelToken* cancel,
                          core::ThumbResult& result)
{
    bool ok = false;
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapSource* embedded = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* converter = nullptr;
    do {
        if (cancel && cancel->cancelled.load())
            break;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_IWICImagingFactory, reinterpret_cast<void**>(&factory))) ||
            !factory)
            break;
        if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                      WICDecodeMetadataCacheOnDemand, &decoder)) ||
            !decoder)
            break;
        if (FAILED(decoder->GetFrame(0, &frame)) || !frame)
            break;
        UINT src_w = 0, src_h = 0;
        if (FAILED(frame->GetSize(&src_w, &src_h)) || src_w == 0 || src_h == 0)
            break;
        const double scale = std::min(static_cast<double>(px) / src_w, static_cast<double>(px) / src_h);
        const UINT tw = std::max<UINT>(1, static_cast<UINT>(src_w * scale + 0.5));
        const UINT th = std::max<UINT>(1, static_cast<UINT>(src_h * scale + 0.5));
        if (cancel && cancel->cancelled.load())
            break;
        // Fast path: embedded decoder thumbnail (EXIF JPEG thumb) when it is at least as large
        // as the requested target (never upscale a tiny embedded preview); otherwise full frame.
        IWICBitmapSource* source = frame;
        if (SUCCEEDED(frame->GetThumbnail(&embedded)) && embedded) {
            UINT ew = 0, eh = 0;
            if (SUCCEEDED(embedded->GetSize(&ew, &eh)) && ew >= tw && eh >= th)
                source = embedded;
        }
        if (FAILED(factory->CreateBitmapScaler(&scaler)) || !scaler)
            break;
        if (FAILED(scaler->Initialize(source, tw, th, WICBitmapInterpolationModeFant)))
            break;
        if (FAILED(factory->CreateFormatConverter(&converter)) || !converter)
            break;
        if (FAILED(converter->Initialize(scaler, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                                         0.0, WICBitmapPaletteTypeCustom)))
            break;
        const UINT stride = tw * 4;
        const UINT size = stride * th;
        std::vector<unsigned char> bytes(size);
        if (FAILED(converter->CopyPixels(nullptr, stride, size, bytes.data())))
            break;
        result.w = static_cast<int>(tw);
        result.h = static_cast<int>(th);
        result.image_w = static_cast<int>(src_w);
        result.image_h = static_cast<int>(src_h);
        result.bgra.resize(static_cast<size_t>(tw) * static_cast<size_t>(th));
        memcpy(result.bgra.data(), bytes.data(), size);
        result.ok = true;
        ok = true;
    } while (false);
    release_com(converter);
    release_com(scaler);
    release_com(embedded);
    release_com(frame);
    release_com(decoder);
    release_com(factory);
    return ok;
}

bool query_image_dimensions_wic(const std::wstring& path, int& w, int& h)
{
    w = h = 0;
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    bool ok = false;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_IWICImagingFactory, reinterpret_cast<void**>(&factory))) ||
            !factory)
            break;
        if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                      WICDecodeMetadataCacheOnDemand, &decoder)) ||
            !decoder)
            break;
        if (FAILED(decoder->GetFrame(0, &frame)) || !frame)
            break;
        UINT sw = 0, sh = 0;
        if (SUCCEEDED(frame->GetSize(&sw, &sh)) && sw > 0 && sh > 0) {
            w = static_cast<int>(sw);
            h = static_cast<int>(sh);
            ok = true;
        }
    } while (false);
    release_com(frame);
    release_com(decoder);
    release_com(factory);
    return ok;
}

// Shell thumbnails first (images, videos, documents and folder content previews via
// IShellItemImageFactory::GetImage(SIIGBF_THUMBNAILONLY)); WIC decodes images as fallback.
bool decode_thumbnail(const std::wstring& path, int px, core::CancelToken* cancel, core::ThumbResult& result)
{
    result.path = path;
    result.size = px;
    result.ok = false;
    if (px <= 0)
        return false;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool ok = false;
    if (!cancel || !cancel->cancelled.load()) {
        const bool image = core::is_image_file(core::file_name(path));
        auto try_shell_thumb = [&]() -> bool {
            core::IconImage shell_thumb;
            if (platform::shell_image::shell_thumbnail_from_path(
                    path, px, shell_thumb, cancel ? &cancel->cancelled : nullptr) &&
                shell_thumb.w > 0 && shell_thumb.h > 0 && !shell_thumb.bgra.empty()) {
                result.w = shell_thumb.w;
                result.h = shell_thumb.h;
                result.bgra = std::move(shell_thumb.bgra);
                result.ok = true;
                if (image)
                    query_image_dimensions_wic(path, result.image_w, result.image_h);
                return true;
            }
            return false;
        };
        // Local images: WIC first (parallel, no shell mutex/COM server round-trip); shell
        // thumbnail provider only for formats WIC cannot decode (HEIC/AVIF/RAW/SVG...). Video,
        // audio and folder previews still use the shell provider first.
        if (image) {
            ok = decode_thumbnail_wic(path, px, cancel, result);
            if (!ok && (!cancel || !cancel->cancelled.load()))
                ok = try_shell_thumb();
        } else {
            ok = try_shell_thumb();
        }
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    return ok;
}

#ifndef FOF_WANTNUKEWARNING
#define FOF_WANTNUKEWARNING 0x00004000
#endif
#ifndef FOFX_RECYCLEONDELETE
#define FOFX_RECYCLEONDELETE 0x00080000
#endif
#ifndef FOFX_ADDUNDORECORD
#define FOFX_ADDUNDORECORD 0x20000000
#endif

// Native Windows delete: no FOF_NOCONFIRMATION, so IFileOperation shows its own Win11
// "Delete File / Folder / Multiple Items" dialog (recycle by default, permanent warning when
// FOF_ALLOWUNDO is absent). The owner window parents the modal shell dialog. Aborted maps to
// E_ABORT so the caller treats cancel as a non-error.
HRESULT delete_with_ifileop(const std::vector<std::wstring>& paths, bool permanent, void* owner,
                            bool& aborted_out)
{
    aborted_out = false;
    IFileOperation* op = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_IFileOperation,
                                  reinterpret_cast<void**>(&op));
    if (FAILED(hr) || !op)
        return FAILED(hr) ? hr : E_FAIL;
    if (owner)
        op->SetOwnerWindow(static_cast<HWND>(owner));
    DWORD flags = FOF_WANTNUKEWARNING | FOF_NOCONFIRMMKDIR | FOF_NOERRORUI;
    if (!permanent)
        flags |= FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD;
    op->SetOperationFlags(flags);
    for (const auto& path : paths) {
        IShellItem* item = nullptr;
        hr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_IShellItem, reinterpret_cast<void**>(&item));
        if (SUCCEEDED(hr) && item)
            hr = op->DeleteItem(item, nullptr);
        release_com(item);
        if (FAILED(hr))
            break;
    }
    if (SUCCEEDED(hr)) {
        hr = op->PerformOperations();
        if (SUCCEEDED(hr)) {
            BOOL aborted = FALSE;
            if (SUCCEEDED(op->GetAnyOperationsAborted(&aborted)) && aborted) {
                aborted_out = true;
                hr = E_ABORT;
            }
        }
    }
    release_com(op);
    return hr;
}

// Lists direct child names (files and folders) of `dir` for case-insensitive collision checks.
HRESULT list_child_names(const std::wstring& dir, std::vector<std::wstring>& names)
{
    names.clear();
    std::wstring pattern = dir;
    if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/')
        pattern.push_back(L'\\');
    pattern.push_back(L'*');
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        return (err == ERROR_FILE_NOT_FOUND || err == ERROR_NO_MORE_FILES) ? S_OK : HRESULT_FROM_WIN32(err);
    }
    do {
        if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0)
            names.emplace_back(fd.cFileName);
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return S_OK;
}

bool path_exists_any(const std::wstring& path)
{
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Restart explorer.exe in the current session so a freshly enabled/disabled hook DLL is
// loaded/unloaded cleanly (old subclass WndProcs pin the previous DLL). Only our session's
// explorer is touched; if the shell does not auto-restart we start it ourselves.
void restart_explorer_shell()
{
    DWORD my_session = 0;
    const bool have_session = ProcessIdToSessionId(GetCurrentProcessId(), &my_session) != 0;
    auto explorer_pids = [&]() {
        std::vector<DWORD> pids;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE)
            return pids;
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (_wcsicmp(pe.szExeFile, L"explorer.exe") != 0)
                    continue;
                DWORD sess = 0;
                if (have_session && ProcessIdToSessionId(pe.th32ProcessID, &sess) &&
                    sess != my_session)
                    continue;
                pids.push_back(pe.th32ProcessID);
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
        return pids;
    };
    for (DWORD pid : explorer_pids()) {
        HANDLE p = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
        if (!p)
            continue;
        TerminateProcess(p, 1);
        WaitForSingleObject(p, 1500);
        CloseHandle(p);
    }
    for (int i = 0; i < 15; ++i) {
        Sleep(100);
        if (!explorer_pids().empty())
            return;
    }
    std::wstring cmd = L"explorer.exe";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

// Hook binaries are copied under content-hashed names so updates never overwrite files that
// running apps/Explorer still map. Pick the newest matching file (fallback: fixed legacy name).
std::wstring newest_hook_file(const std::wstring& dir, const wchar_t* pattern, const wchar_t* fallback)
{
    if (dir.empty())
        return fallback;
    const std::wstring full_pattern = dir + L"\\" + pattern;
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(full_pattern.c_str(), &fd);
    std::wstring best;
    ULONGLONG best_time = 0;
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                continue;
            const ULONGLONG ft = (static_cast<ULONGLONG>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                                 fd.ftLastWriteTime.dwLowDateTime;
            if (best.empty() || ft > best_time) {
                best = fd.cFileName;
                best_time = ft;
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    return dir + L"\\" + (best.empty() ? std::wstring(fallback) : best);
}

// Copies/moves items with IFileOperation without ever overwriting: same-folder copies get the
// Explorer collision name ("name - Copy.ext", "name - Copy (2).ext", "Folder - Copy"), items
// pasted into a folder that already has the same name are renamed the same way, and a
// same-folder cut is a no-op. Planned destinations are verified after PerformOperations so a
// silent shell failure never reports success.
HRESULT transfer_with_ifileop(const std::vector<std::wstring>& paths, const std::wstring& dest_dir, bool move)
{
    std::vector<std::wstring> existing;
    HRESULT hr = list_child_names(dest_dir, existing);
    if (FAILED(hr))
        return hr;
    IFileOperation* op = nullptr;
    hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_IFileOperation,
                          reinterpret_cast<void**>(&op));
    if (FAILED(hr) || !op)
        return FAILED(hr) ? hr : E_FAIL;
    op->SetOperationFlags(FOF_NOCONFIRMATION | FOF_NOCONFIRMMKDIR | FOF_NOERRORUI);
    IShellItem* dest = nullptr;
    hr = SHCreateItemFromParsingName(dest_dir.c_str(), nullptr, IID_IShellItem, reinterpret_cast<void**>(&dest));
    std::vector<std::wstring> expected;
    if (SUCCEEDED(hr) && dest) {
        const std::wstring dest_norm = core::normalize_path_lexical(dest_dir);
        for (const auto& path : paths) {
            const std::wstring source_norm = core::normalize_path_lexical(path);
            const std::wstring parent_norm = core::normalize_path_lexical(core::parent_path(path));
            const bool same_folder = core::iequals(parent_norm, dest_norm);
            if (same_folder && move)
                continue;  // Cutting and pasting inside the same folder is a no-op.
            std::wstring source_name = core::file_name(path);
            if (source_name.empty())
                source_name = core::file_name(source_norm);
            const DWORD attrs = GetFileAttributesW(path.c_str());
            const bool is_dir = attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const std::wstring target_name = core::unique_copy_name(existing, source_name, is_dir);
            const std::wstring expected_path = core::join_path(dest_dir, target_name);
            IShellItem* item = nullptr;
            hr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_IShellItem, reinterpret_cast<void**>(&item));
            if (SUCCEEDED(hr) && item) {
                const wchar_t* new_name = core::iequals(target_name, source_name) ? nullptr : target_name.c_str();
                hr = move ? op->MoveItem(item, dest, new_name, nullptr)
                          : op->CopyItem(item, dest, new_name, nullptr);
            }
            release_com(item);
            if (FAILED(hr))
                break;
            existing.push_back(target_name);
            expected.push_back(expected_path);
        }
    }
    release_com(dest);
    if (SUCCEEDED(hr)) {
        hr = op->PerformOperations();
        if (SUCCEEDED(hr)) {
            BOOL aborted = FALSE;
            if (SUCCEEDED(op->GetAnyOperationsAborted(&aborted)) && aborted)
                hr = E_ABORT;
        }
    }
    release_com(op);
    if (SUCCEEDED(hr)) {
        for (const auto& path : expected) {
            if (!path_exists_any(path))
                return E_FAIL;
        }
    }
    return hr;
}

bool reg_key_exists(HKEY root, const wchar_t* subkey)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) == ERROR_SUCCESS) {
        RegCloseKey(key);
        return true;
    }
    return false;
}

bool reg_value_exists(HKEY root, const wchar_t* subkey, const wchar_t* name)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;
    DWORD type = 0;
    const LONG r = RegQueryValueExW(key, name, nullptr, &type, nullptr, nullptr);
    RegCloseKey(key);
    return r == ERROR_SUCCESS;
}

bool reg_get_dword(HKEY root, const wchar_t* subkey, const wchar_t* name, DWORD& out)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;
    DWORD type = 0;
    DWORD bytes = sizeof(DWORD);
    DWORD value = 0;
    const LONG r = RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &bytes);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS || type != REG_DWORD || bytes != sizeof(DWORD))
        return false;
    out = value;
    return true;
}

bool reg_set_string(HKEY root, const wchar_t* subkey, const wchar_t* name, const wchar_t* value)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const DWORD bytes = static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t));
    const LONG r = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value), bytes);
    RegCloseKey(key);
    return r == ERROR_SUCCESS;
}

bool reg_set_dword(HKEY root, const wchar_t* subkey, const wchar_t* name, DWORD value)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const LONG r = RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value),
                                  sizeof(value));
    RegCloseKey(key);
    return r == ERROR_SUCCESS;
}

std::wstring reg_get_string(HKEY root, const wchar_t* subkey, const wchar_t* name)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return std::wstring();
    DWORD type = 0;
    DWORD bytes = 0;
    std::wstring out;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) == ERROR_SUCCESS && type == REG_SZ &&
        bytes >= sizeof(wchar_t) && bytes <= 64 * 1024) {
        out.resize(bytes / sizeof(wchar_t));
        if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(out.data()), &bytes) == ERROR_SUCCESS) {
            while (!out.empty() && out.back() == L'\0')
                out.pop_back();
        } else {
            out.clear();
        }
    }
    RegCloseKey(key);
    return out;
}

// Runs %SystemRoot%\System32\tar.exe (bsdtar, present since Windows 10 1803) with quoted
// arguments for ZIP compress/extract. Arguments are passed as data only; filenames cannot
// contain double quotes on NTFS, so quoting is unambiguous.
bool run_tar(const std::vector<std::wstring>& args)
{
    wchar_t sys[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return false;
    const std::wstring tar = std::wstring(sys, n) + L"\\tar.exe";
    if (GetFileAttributesW(tar.c_str()) == INVALID_FILE_ATTRIBUTES)
        return false;
    std::wstring cmd = L"\"" + tar + L"\"";
    for (const auto& arg : args)
        cmd += L" \"" + arg + L"\"";
    std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(tar.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &si, &pi))
        return false;
    const DWORD waited = WaitForSingleObject(pi.hProcess, 120000);
    DWORD code = 1;
    if (waited == WAIT_OBJECT_0)
        GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return waited == WAIT_OBJECT_0 && code == 0;
}

const wchar_t* kFolderVerbKey = L"Software\\Classes\\Directory\\shell\\LightExplorer";
const wchar_t* kFolderVerbBgKey = L"Software\\Classes\\Directory\\Background\\shell\\LightExplorer";
const wchar_t* kDriveVerbKey = L"Software\\Classes\\Drive\\shell\\LightExplorer";
// Real per-user takeover (HKCU\Software\Classes; Windows Explorer defaults stay in HKLM).
// Directory + Drive folder opens go to LightExplorer through the standard `open` verb with an
// empty DelegateExecute (suppresses the inherited Explorer COM handler); Win+E uses the Home
// CLSID handler; an explicit "Open in File Explorer" verb keeps Explorer one click away.
const wchar_t* kClassesDirShellKey = L"Software\\Classes\\Directory\\shell";
const wchar_t* kClassesDriveShellKey = L"Software\\Classes\\Drive\\shell";
const wchar_t* kThisPcClsidKey =
    L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
const wchar_t* kUserFilesClsidKey =
    L"Software\\Classes\\CLSID\\{59031a47-3f72-44a7-89c5-5595fe6b30ee}";
const wchar_t* kIntegrationBackupKey = L"Software\\LightExplorer\\IntegrationBackup";
const wchar_t* kAppPathsExplorerKey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\explorer.exe";
const wchar_t* kWinEHomeClsidKey =
    L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}";
// Dedicated default-manager verb selected as Directory\shell / Drive\shell default. Keeping it
// separate from the optional context-menu verb ("LightExplorer") means toggling the folder menu
// entry never disables the default manager, and selecting a real verb avoids shadowing the
// inherited HKLM `open` delegate (empty DelegateExecute hacks are ignored on some Win11 builds).
const wchar_t* kDefaultManagerVerb = L"LightExplorer.Open";

}  // namespace

struct Win32Platform::EnumCache {
    struct Entry {
        std::wstring path;
        bool show_hidden = false;
        uint64_t stamp = 0;
        std::vector<core::FileEntry> entries;
    };
    static uint64_t folder_stamp(const std::wstring& path)
    {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad))
            return 0;
        uint64_t h = 1469598103934665603ULL;
        auto mix = [&](const void* data, size_t bytes) {
            const auto* p = static_cast<const unsigned char*>(data);
            for (size_t i = 0; i < bytes; ++i) {
                h ^= p[i];
                h *= 1099511628211ULL;
            }
        };
        const uint64_t mtime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                               fad.ftLastWriteTime.dwLowDateTime;
        mix(&mtime, sizeof(mtime));
        mix(&fad.dwFileAttributes, sizeof(fad.dwFileAttributes));
        return h;
    }
    bool lookup(const std::wstring& path, bool show_hidden, uint64_t stamp,
                std::vector<core::FileEntry>& out)
    {
        if (stamp == 0)
            return false;
        std::lock_guard<std::mutex> lk(mu);
        for (auto it = lru.begin(); it != lru.end(); ++it) {
            if (it->show_hidden == show_hidden && it->stamp == stamp &&
                core::iequals(it->path, path)) {
                out = it->entries;
                lru.splice(lru.begin(), lru, it);
                return true;
            }
        }
        return false;
    }
    void store(const std::wstring& path, bool show_hidden, uint64_t stamp,
               std::vector<core::FileEntry> entries)
    {
        if (stamp == 0 || path.empty())
            return;
        std::lock_guard<std::mutex> lk(mu);
        for (auto it = lru.begin(); it != lru.end();) {
            if (it->show_hidden == show_hidden && core::iequals(it->path, path)) {
                total_entries = total_entries > it->entries.size() ? total_entries - it->entries.size() : 0;
                it = lru.erase(it);
            } else {
                ++it;
            }
        }
        Entry e;
        e.path = path;
        e.show_hidden = show_hidden;
        e.stamp = stamp;
        e.entries = std::move(entries);
        total_entries += e.entries.size();
        lru.push_front(std::move(e));
        while (!lru.empty() && (lru.size() > 16 || total_entries > 12000)) {
            total_entries = total_entries > lru.back().entries.size()
                                ? total_entries - lru.back().entries.size()
                                : 0;
            lru.pop_back();
        }
    }
    void invalidate(const std::wstring& path)
    {
        std::lock_guard<std::mutex> lk(mu);
        if (path.empty()) {
            lru.clear();
            total_entries = 0;
            return;
        }
        for (auto it = lru.begin(); it != lru.end();) {
            if (core::iequals(it->path, path) || core::path_under_folder(it->path, path)) {
                total_entries = total_entries > it->entries.size() ? total_entries - it->entries.size() : 0;
                it = lru.erase(it);
            } else {
                ++it;
            }
        }
    }
    std::mutex mu;
    std::list<Entry> lru;
    size_t total_entries = 0;
};

struct Win32Platform::EnumWorker {
    struct Request {
        uint64_t generation = 0;
        std::wstring path;
        bool show_hidden = false;
        std::shared_ptr<core::CancelToken> token;
        std::function<void(core::EnumResult)> done;
    };
    std::mutex mu;
    std::condition_variable cv;
    std::thread thread;
    bool stop = false;
    bool has_pending = false;
    Request pending;
    std::shared_ptr<Shared> shared;
    EnumCache* cache = nullptr;

    void start(std::shared_ptr<Shared> s, EnumCache* c)
    {
        shared = std::move(s);
        cache = c;
        thread = std::thread([this]() { loop(); });
    }
    void submit(Request r)
    {
        {
            std::lock_guard<std::mutex> lk(mu);
            if (has_pending && pending.token)
                pending.token->cancelled.store(true);
            pending = std::move(r);
            has_pending = true;
        }
        cv.notify_all();
    }
    void stop_join()
    {
        {
            std::lock_guard<std::mutex> lk(mu);
            stop = true;
            if (has_pending && pending.token)
                pending.token->cancelled.store(true);
        }
        cv.notify_all();
        if (thread.joinable())
            thread.join();
    }
    void post(core::EnumResult result, const std::function<void(core::EnumResult)>& done)
    {
        auto done_fn = std::make_shared<std::function<void(core::EnumResult)>>(done);
        auto deliver = [done_fn, result = std::move(result)]() mutable {
            if (done_fn && *done_fn)
                (*done_fn)(std::move(result));
        };
        if (shared && shared->dispatch)
            shared->dispatch(std::move(deliver));
    }
    void loop()
    {
        std::unique_lock<std::mutex> lk(mu);
        while (!stop) {
            cv.wait(lk, [&] { return stop || has_pending; });
            if (stop)
                break;
            Request req = std::move(pending);
            has_pending = false;
            lk.unlock();
            const uint64_t stamp = EnumCache::folder_stamp(req.path);
            std::vector<core::FileEntry> cached;
            if (cache && cache->lookup(req.path, req.show_hidden, stamp, cached)) {
                core::EnumResult result;
                result.generation = req.generation;
                result.path = req.path;
                result.entries = std::move(cached);
                post(std::move(result), req.done);
                lk.lock();
                continue;
            }
            auto shared_copy = shared;
            // enumerate_impl streams early batches to the UI and returns only the final batch.
            // The cache must retain the full snapshot — otherwise a cache hit on revisit returns
            // only the last partial batch, making earlier entries disappear until a manual refresh.
            std::vector<core::FileEntry> cache_entries;
            auto progress = [&](std::vector<core::FileEntry> batch) {
                if (!req.token || req.token->cancelled.load())
                    return;
                // Accumulate all batches for the cache before delivering the partial to the UI.
                if (cache && stamp != 0)
                    cache_entries.insert(cache_entries.end(), batch.begin(), batch.end());
                core::EnumResult partial;
                partial.generation = req.generation;
                partial.path = req.path;
                partial.entries = std::move(batch);
                partial.partial = true;
                auto done_fn = std::make_shared<std::function<void(core::EnumResult)>>(req.done);
                auto deliver = [done_fn, partial = std::move(partial)]() mutable {
                    if (done_fn && *done_fn)
                        (*done_fn)(std::move(partial));
                };
                if (shared_copy && shared_copy->dispatch)
                    shared_copy->dispatch(std::move(deliver));
            };
            core::EnumResult result;
            result.generation = req.generation;
            result.path = req.path;
            result.entries = enumerate_impl(req.path, req.show_hidden, req.token.get(), result.error,
                                           result.cancelled, progress);
            if (req.token && req.token->cancelled.load())
                result.cancelled = true;
            if (!result.cancelled && !result.error.empty()) {
                DIAG_WARN("async", "enum_failed",
                          L"generation=%llu path=\"%ls\" error=\"%ls\" entries=%zu",
                          static_cast<unsigned long long>(req.generation), req.path.c_str(),
                          result.error.c_str(), result.entries.size());
            }
            if (!result.cancelled && result.error.empty() && cache && stamp != 0) {
                // Merge final batch into accumulated entries and store the complete snapshot.
                cache_entries.insert(cache_entries.end(), result.entries.begin(), result.entries.end());
                cache->store(req.path, req.show_hidden, stamp, std::move(cache_entries));
            }
            post(std::move(result), req.done);
            lk.lock();
        }
    }
};

Win32Platform::Win32Platform(bool dev, Dispatch dispatch)
    : dev_(dev), id_(core::app_identity(dev))
{
    shared_ = std::make_shared<Shared>();
    shared_->dispatch = std::move(dispatch);
    search_ = std::make_shared<SearchEngine>(shared_->dispatch);
    enum_cache_ = std::make_unique<EnumCache>();
    enum_worker_ = std::make_unique<EnumWorker>();
    enum_worker_->start(shared_, enum_cache_.get());
    local_app_ = startup_env(L"LOCALAPPDATA");
    if (local_app_.empty())
        local_app_ = startup_user_folder(L"Local AppData", core::join_path(startup_env(L"USERPROFILE"), L"AppData\\Local"));
    if (local_app_.empty())
        local_app_ = shell_known_folder(FOLDERID_LocalAppData);
    data_dir_ = core::join_path(local_app_, id_.data_leaf);
    home_ = startup_env(L"USERPROFILE");
    if (home_.empty())
        home_ = shell_known_folder(FOLDERID_Profile);
    // Map each KnownFolder to its User Shell Folders registry value name.
    // These are pre-expanded at logon and never block on shell providers.
    static const wchar_t* const kValues[] = {
        L"Desktop",
        L"{374DE290-123F-4565-9164-39C4925E467B}",  // Downloads (no classic name)
        L"Personal",
        L"My Pictures",
        L"My Music",
        L"My Video",
    };
    static const wchar_t* const kFallback[] = {
        L"Desktop", L"Downloads", L"Documents", L"Pictures", L"Music", L"Videos"};
    for (int i = 0; i < static_cast<int>(core::KnownFolder::Count); ++i)
        known_[i] = startup_user_folder(kValues[i], core::join_path(home_, kFallback[i]));
    paths_valid_ = !dev_ || core::dev_data_dir_is_isolated(data_dir_, local_app_);
    DIAG_INFO("startup", "platform_init",
              L"dev=%d paths_valid=%d data_dir=\"%ls\" settings_path=\"%ls\" home=\"%ls\"",
              dev_ ? 1 : 0, paths_valid_ ? 1 : 0, data_dir_.c_str(), settings_path().c_str(),
              home_.c_str());
}

std::wstring Win32Platform::known_folder(core::KnownFolder folder) const
{
    const int i = static_cast<int>(folder);
    if (i < 0 || i >= static_cast<int>(core::KnownFolder::Count))
        return home_;
    return known_[i];
}

std::wstring Win32Platform::onedrive_folder() const
{
    auto env = [](const wchar_t* name) -> std::wstring {
        wchar_t buf[MAX_PATH * 2]{};
        const DWORD len = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
        return (len > 0 && len < std::size(buf)) ? std::wstring(buf, len) : std::wstring();
    };
    std::vector<std::wstring> registry_folders;
    HKEY accounts = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\OneDrive\\Accounts", 0, KEY_READ,
                      &accounts) == ERROR_SUCCESS) {
        std::vector<std::wstring> names;
        for (DWORD index = 0;; ++index) {
            wchar_t name[256]{};
            DWORD len = static_cast<DWORD>(std::size(name) - 1);
            if (RegEnumKeyExW(accounts, index, name, &len, nullptr, nullptr, nullptr, nullptr) !=
                ERROR_SUCCESS)
                break;
            names.emplace_back(name);
        }
        std::sort(names.begin(), names.end());
        for (const auto& name : names) {
            HKEY account = nullptr;
            if (RegOpenKeyExW(accounts, name.c_str(), 0, KEY_READ, &account) != ERROR_SUCCESS)
                continue;
            DWORD type = 0;
            DWORD bytes = 0;
            if (RegQueryValueExW(account, L"UserFolder", nullptr, &type, nullptr, &bytes) ==
                    ERROR_SUCCESS &&
                (type == REG_SZ || type == REG_EXPAND_SZ) && bytes >= sizeof(wchar_t) &&
                bytes <= 64 * 1024) {
                std::wstring raw(bytes / sizeof(wchar_t), L'\0');
                if (RegQueryValueExW(account, L"UserFolder", nullptr, &type,
                                     reinterpret_cast<BYTE*>(raw.data()), &bytes) == ERROR_SUCCESS) {
                    while (!raw.empty() && raw.back() == L'\0')
                        raw.pop_back();
                    if (type == REG_EXPAND_SZ) {
                        wchar_t expanded[MAX_PATH * 2]{};
                        const DWORD n = ExpandEnvironmentStringsW(
                            raw.c_str(), expanded, static_cast<DWORD>(std::size(expanded)));
                        if (n > 0 && n < std::size(expanded))
                            raw = std::wstring(expanded, n > 0 ? n - 1 : 0);
                    }
                    registry_folders.push_back(std::move(raw));
                }
            }
            RegCloseKey(account);
        }
        RegCloseKey(accounts);
    }
    auto is_existing_dir = [](const std::wstring& path) {
        const DWORD attrs = GetFileAttributesW(path.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    };
    return core::resolve_onedrive_folder(env(L"OneDrive"), env(L"OneDriveConsumer"),
                                         env(L"OneDriveCommercial"), registry_folders, home_,
                                         is_existing_dir);
}

std::wstring Win32Platform::settings_path() const
{
    return core::join_path(data_dir_, L"settings.ini");
}

std::wstring Win32Platform::exe_path() const
{
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return std::wstring(buf, n);
}

std::vector<core::DriveInfo> Win32Platform::list_drives() const
{
    return list_drives_impl();
}

std::vector<core::FileEntry> Win32Platform::enumerate_dir(const std::wstring& path, bool show_hidden,
                                                           std::wstring& error) const
{
    bool cancelled = false;
    return enumerate_impl(path, show_hidden, nullptr, error, cancelled);
}

std::shared_ptr<core::CancelToken> Win32Platform::request_enum(uint64_t generation, const std::wstring& path,
                                                               bool show_hidden,
                                                               std::function<void(core::EnumResult)> done)
{
    auto token = std::make_shared<core::CancelToken>();
    if (enum_worker_) {
        EnumWorker::Request req;
        req.generation = generation;
        req.path = path;
        req.show_hidden = show_hidden;
        req.token = token;
        req.done = std::move(done);
        enum_worker_->submit(std::move(req));
    }
    return token;
}

void Win32Platform::cancel_enum(const std::shared_ptr<core::CancelToken>& token)
{
    if (token)
        token->cancelled.store(true);
}

std::shared_ptr<core::CancelToken> Win32Platform::request_search(const std::wstring& folder,
                                                                  const std::wstring& query,
                                                                  bool show_hidden, uint64_t generation,
                                                                  std::function<void(core::SearchResult)> done)
{
    return search_ ? search_->request_search(folder, query, show_hidden, generation, std::move(done))
                   : std::make_shared<core::CancelToken>();
}

void Win32Platform::cancel_search(const std::shared_ptr<core::CancelToken>& token)
{
    if (search_)
        search_->cancel_search(token);
    else if (token)
        token->cancelled.store(true);
}

void Win32Platform::invalidate_search_cache(const std::wstring& path)
{
    if (search_)
        search_->invalidate(path);
    if (enum_cache_)
        enum_cache_->invalidate(path);
}

void Win32Platform::request_drives(std::function<void(std::vector<core::DriveInfo>)> done)
{
    auto shared = shared_;
    shared_work_pool().post([shared, done = std::move(done)]() {
        std::vector<core::DriveInfo> drives = list_drives_impl();
        if (drives.empty())
            DIAG_WARN("async", "drives_empty", L"count=0");
        auto deliver = [done = std::move(done), drives = std::move(drives)]() mutable {
            if (done)
                done(std::move(drives));
        };
        if (shared && shared->dispatch)
            shared->dispatch(std::move(deliver));
    });
}

namespace {

constexpr uint32_t kThumbCacheMagic = 0x3148544CU;  // 'LTH1'

struct ThumbCacheHeader {
    uint32_t magic;
    int32_t w;
    int32_t h;
    int32_t px;
};

uint64_t thumb_cache_hash(const std::wstring& path, int px)
{
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    uint64_t mtime = 0;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad))
        mtime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                fad.ftLastWriteTime.dwLowDateTime;
    uint64_t h = 1469598103934665603ULL;
    auto mix = [&](const void* data, size_t bytes) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < bytes; ++i) {
            h ^= p[i];
            h *= 1099511628211ULL;
        }
    };
    for (wchar_t c : path) {
        const wchar_t lc = (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + 32) : c;
        mix(&lc, sizeof(lc));
    }
    mix(&mtime, sizeof(mtime));
    mix(&px, sizeof(px));
    return h;
}

std::wstring thumb_cache_file(const std::wstring& cache_dir, const std::wstring& path, int px)
{
    if (cache_dir.empty() || path.empty() || px <= 0)
        return std::wstring();
    wchar_t name[40] = {};
    swprintf(name, 40, L"%016llx.ltc", static_cast<unsigned long long>(thumb_cache_hash(path, px)));
    return core::join_path(cache_dir, name);
}

bool read_thumb_cache(const std::wstring& file, int px, core::ThumbResult& result)
{
    if (file.empty())
        return false;
    HANDLE f = CreateFileW(file.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    ThumbCacheHeader hdr{};
    DWORD got = 0;
    bool ok = false;
    if (ReadFile(f, &hdr, sizeof(hdr), &got, nullptr) && got == sizeof(hdr) &&
        hdr.magic == kThumbCacheMagic && hdr.px == px && hdr.w > 0 && hdr.h > 0 && hdr.w <= 4096 &&
        hdr.h <= 4096) {
        const size_t pixels = static_cast<size_t>(hdr.w) * static_cast<size_t>(hdr.h);
        if (pixels <= (16u * 1024u * 1024u) / sizeof(uint32_t)) {
            result.bgra.resize(pixels);
            const DWORD want = static_cast<DWORD>(pixels * sizeof(uint32_t));
            DWORD total = 0;
            bool read_ok = true;
            while (total < want) {
                DWORD chunk = 0;
                if (!ReadFile(f, reinterpret_cast<unsigned char*>(result.bgra.data()) + total,
                              want - total, &chunk, nullptr) ||
                    chunk == 0) {
                    read_ok = false;
                    break;
                }
                total += chunk;
            }
            if (read_ok && total == want) {
                result.w = hdr.w;
                result.h = hdr.h;
                result.size = px;
                result.ok = true;
                ok = true;
            } else {
                result.bgra.clear();
            }
        }
    }
    CloseHandle(f);
    return ok;
}

void write_thumb_cache(const std::wstring& file, int px, const core::ThumbResult& result)
{
    if (file.empty() || !result.ok || result.w <= 0 || result.h <= 0 || result.bgra.empty())
        return;
    const size_t pixels = static_cast<size_t>(result.w) * static_cast<size_t>(result.h);
    if (result.bgra.size() < pixels)
        return;
    const size_t slash = file.find_last_of(L'\\');
    if (slash != std::wstring::npos && slash > 2)
        CreateDirectoryW(file.substr(0, slash).c_str(), nullptr);
    wchar_t suffix[32] = {};
    swprintf(suffix, 32, L".%lu.tmp", GetCurrentProcessId());
    const std::wstring tmp = file + suffix;
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return;
    const ThumbCacheHeader hdr{ kThumbCacheMagic, result.w, result.h, px };
    DWORD written = 0;
    BOOL ok = WriteFile(f, &hdr, sizeof(hdr), &written, nullptr) && written == sizeof(hdr);
    if (ok) {
        const DWORD bytes = static_cast<DWORD>(pixels * sizeof(uint32_t));
        ok = WriteFile(f, result.bgra.data(), bytes, &written, nullptr) && written == bytes;
    }
    CloseHandle(f);
    if (ok) {
        if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING))
            DeleteFileW(tmp.c_str());
    } else {
        DeleteFileW(tmp.c_str());
    }
}

}  // namespace

std::shared_ptr<core::CancelToken> Win32Platform::request_thumb(const std::wstring& path, int px,
                                                                 std::function<void(core::ThumbResult)> done)
{
    auto token = std::make_shared<core::CancelToken>();
    auto shared = shared_;
    const std::wstring cache_dir =
        (paths_valid_ && !data_dir_.empty()) ? core::join_path(data_dir_, L"thumbcache") : std::wstring();
    shared_work_pool().post([token, shared, path, px, cache_dir, done = std::move(done)]() {
        core::ThumbResult result;
        const std::wstring cache_file = thumb_cache_file(cache_dir, path, px);
        bool cache_hit = false;
        if (!cache_file.empty() && !token->cancelled.load())
            cache_hit = read_thumb_cache(cache_file, px, result);
        if (!cache_hit && !token->cancelled.load()) {
            decode_thumbnail(path, px, token.get(), result);
            if (result.ok && !token->cancelled.load())
                write_thumb_cache(cache_file, px, result);
            else if (!result.ok && !result.cancelled && !token->cancelled.load())
                DIAG_DEBUG("async", "thumb_failed", L"path=\"%ls\" px=%d", path.c_str(), px);
        }
        if (token->cancelled.load())
            result.cancelled = true;
        auto deliver = [done = std::move(done), result = std::move(result)]() mutable {
            if (done)
                done(std::move(result));
        };
        if (shared && shared->dispatch)
            shared->dispatch(std::move(deliver));
    });
    return token;
}

void Win32Platform::cancel_thumb(const std::shared_ptr<core::CancelToken>& token)
{
    if (token)
        token->cancelled.store(true);
}

std::shared_ptr<core::CancelToken> Win32Platform::request_preview(const std::wstring& path, int max_w,
                                                                   int max_h,
                                                                   std::function<void(core::PreviewResult)> done)
{
    auto token = std::make_shared<core::CancelToken>();
    auto shared = shared_;
    shared_work_pool().post([token, shared, path, max_w, max_h, done = std::move(done)]() {
        core::PreviewResult result;
        result.path = path;
        if (!token->cancelled.load())
            decode_preview_file(path, max_w, max_h, token.get(), result);
        if (token->cancelled.load()) {
            result.cancelled = true;
            result.ok = false;
            result.bgra.clear();
        }
        auto deliver = [done = std::move(done), result = std::move(result)]() mutable {
            if (done)
                done(std::move(result));
        };
        if (shared && shared->dispatch)
            shared->dispatch(std::move(deliver));
    });
    return token;
}

void Win32Platform::cancel_preview(const std::shared_ptr<core::CancelToken>& token)
{
    if (token)
        token->cancelled.store(true);
}

namespace {

// Recursive directory size: iterative stack walk, skips reparse points (junctions/symlinks
// cannot cycle), ignores unreadable subdirectories, and caps total scanned entries so a huge
// or hostile tree cannot run unbounded. Cancellation is checked throughout.
core::FolderSizeResult compute_folder_size(const std::wstring& root,
                                           const core::CancelToken* token)
{
    core::FolderSizeResult result;
    result.path = root;
    constexpr uint64_t kMaxEntries = 2000000;
    constexpr size_t kMaxDepth = 128;
    if (root.empty()) {
        result.ok = false;
        return result;
    }
    struct Level {
        std::wstring dir;
        size_t depth = 0;
    };
    std::vector<Level> stack;
    stack.push_back({ root, 0 });
    uint64_t total = 0;
    uint64_t entries = 0;
    bool root_ok = false;
    while (!stack.empty()) {
        if (token && token->cancelled.load()) {
            result.cancelled = true;
            result.ok = false;
            return result;
        }
        Level cur = std::move(stack.back());
        stack.pop_back();
        const std::wstring pattern = cur.dir + L"\\*";
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW(pattern.c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE) {
            if (cur.depth == 0)
                return result;  // root unavailable/access denied
            continue;  // ignore unreadable subdirectories
        }
        root_ok = true;
        do {
            if (token && token->cancelled.load()) {
                FindClose(find);
                result.cancelled = true;
                result.ok = false;
                return result;
            }
            if (fd.cFileName[0] == L'.' &&
                (fd.cFileName[1] == L'\0' ||
                 (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0')))
                continue;
            if (++entries > kMaxEntries) {
                FindClose(find);
                result.ok = false;
                return result;
            }
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
                continue;  // never follow junctions/symlinks
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                if (cur.depth + 1 < kMaxDepth)
                    stack.push_back({ cur.dir + L"\\" + fd.cFileName, cur.depth + 1 });
            } else {
                const uint64_t size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) |
                                      static_cast<uint64_t>(fd.nFileSizeLow);
                if (UINT64_MAX - total < size)
                    total = UINT64_MAX;
                else
                    total += size;
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    result.ok = root_ok;
    result.bytes = total;
    return result;
}

}  // namespace

std::shared_ptr<core::CancelToken> Win32Platform::request_folder_size(
    const std::wstring& path, std::function<void(core::FolderSizeResult)> done)
{
    auto token = std::make_shared<core::CancelToken>();
    auto shared = shared_;
    shared_work_pool().post([token, shared, path, done = std::move(done)]() {
        core::FolderSizeResult result;
        if (!token->cancelled.load())
            result = compute_folder_size(path, token.get());
        if (token->cancelled.load()) {
            result.cancelled = true;
            result.ok = false;
        }
        auto deliver = [done = std::move(done), result = std::move(result)]() mutable {
            if (done)
                done(std::move(result));
        };
        if (shared && shared->dispatch)
            shared->dispatch(std::move(deliver));
    });
    return token;
}

void Win32Platform::cancel_folder_size(const std::shared_ptr<core::CancelToken>& token)
{
    if (token)
        token->cancelled.store(true);
}

void Win32Platform::start_disk_usage_scan(const std::wstring& root,
                                          uint64_t generation,
                                          std::function<void(uint64_t, uint64_t)> progress,
                                          std::function<void(core::DiskUsageTree)> done)
{
    if (dev_) {
        core::DiskUsageTree t;
        t.root = root;
        t.error = L"Disabled in DEV mode.";
        if (done)
            done(std::move(t));
        return;
    }
    auto token = std::make_shared<core::CancelToken>();
    std::shared_ptr<Shared> shared = shared_;
    {
        std::lock_guard<std::mutex> lk(shared->disk_usage_mu);
        if (shared->disk_usage_token)
            shared->disk_usage_token->cancelled.store(true);
        shared->disk_usage_token = token;
    }
    std::thread([shared, token, root, generation, progress = std::move(progress),
                 done = std::move(done)]() mutable {
        core::DiskUsageTree tree = scan_disk_usage_tree(
            root, token, shared ? shared->dispatch : nullptr, progress);
#if 0
        struct DirRec {
            std::wstring name;
            std::wstring path;
            int parent = -1;
            int depth = 0;
            uint64_t files_bytes = 0;
            uint64_t files_count = 0;
            uint64_t size = 0;
            core::FileCategory category = core::FileCategory::Other;
            uint64_t best_child_size = 0;
            core::FileCategory best_child_cat = core::FileCategory::Other;
        };
        core::DiskUsageTree tree;
        tree.root = root;
        core::DiskUsageNode root_node;
        root_node.name = root.size() >= 2 && root[1] == L':' ? root.substr(0, 2) : root;
        root_node.path = root;
        tree.root_node = std::move(root_node);
        if (root.empty() || root.size() < 3) {
            tree.error = L"No drive selected.";
        } else {
            constexpr uint64_t kMaxEntries = 2000000;
            constexpr size_t kMaxDirs = 120000;
            std::vector<DirRec> nodes;
            nodes.reserve(2048);
            {
                DirRec r;
                r.name = tree.root_node.name;
                r.path = root;
                nodes.push_back(std::move(r));
            }
            std::vector<int> queue;
            queue.push_back(0);
            size_t head = 0;
            int active = 0;
            std::mutex qmu;
            std::condition_variable qcv;
            std::atomic<bool> truncated{ false };
            std::atomic<uint64_t> entries{ 0 };
            std::atomic<uint64_t> total_bytes{ 0 };
            std::atomic<ULONGLONG> last_progress{ GetTickCount64() };

            unsigned hc = std::thread::hardware_concurrency();
            int worker_count = static_cast<int>(std::clamp(hc == 0 ? 4u : hc, 2u, 4u));
            struct CatTotals {
                std::array<uint64_t, core::kFileCategoryCount> bytes{};
                std::array<uint64_t, core::kFileCategoryCount> files{};
            };
            std::vector<CatTotals> thread_cats(static_cast<size_t>(worker_count));

            auto worker = [&](int wi) {
                CatTotals& totals = thread_cats[static_cast<size_t>(wi)];
                while (true) {
                    int id = -1;
                    std::wstring dir;
                    {
                        std::unique_lock<std::mutex> lk(qmu);
                        while (!token->cancelled.load() && head >= queue.size() && active > 0) {
                            qcv.wait_for(lk, std::chrono::milliseconds(50));
                        }
                        if (token->cancelled.load())
                            return;
                        if (head >= queue.size() && active == 0) {
                            qcv.notify_all();
                            return;
                        }
                        id = queue[head++];
                        dir = nodes[static_cast<size_t>(id)].path;
                        ++active;
                    }
                    std::vector<std::pair<std::wstring, std::wstring>> subdirs;
                    uint64_t bytes = 0;
                    uint64_t files = 0;
                    std::array<uint64_t, core::kFileCategoryCount> local_cat{};
                    if (!token->cancelled.load()) {
                        const std::wstring pattern = dir.back() == L'\\' ? dir + L"*" : dir + L"\\*";
                        WIN32_FIND_DATAW fd{};
                        HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd,
                                                       FindExSearchNameMatch, nullptr,
                                                       FIND_FIRST_EX_LARGE_FETCH);
                        if (find != INVALID_HANDLE_VALUE) {
                            do {
                                if (token->cancelled.load())
                                    break;
                                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
                                    continue;
                                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
                                    continue;
                                const uint64_t n = entries.fetch_add(1) + 1;
                                if (n > kMaxEntries) {
                                    truncated.store(true);
                                    break;
                                }
                                if ((n & 255u) == 0) {
                                    const ULONGLONG now = GetTickCount64();
                                    ULONGLONG last = last_progress.load();
                                    if (now - last >= 200 &&
                                        last_progress.compare_exchange_strong(last, now)) {
                                        if (progress && shared && shared->dispatch) {
                                            const uint64_t e = entries.load();
                                            const uint64_t b = total_bytes.load();
                                            shared->dispatch([progress, e, b]() {
                                                progress(e, b);
                                            });
                                        }
                                    }
                                }
                                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                                    const std::wstring child_path =
                                        dir.back() == L'\\' ? dir + fd.cFileName
                                                            : dir + L"\\" + fd.cFileName;
                                    subdirs.emplace_back(fd.cFileName, child_path);
                                } else {
                                    const uint64_t sz =
                                        (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) |
                                        fd.nFileSizeLow;
                                    bytes += sz;
                                    ++files;
                                    const core::FileCategory cat =
                                        core::classify_file_category(fd.cFileName);
                                    const int ci = static_cast<int>(cat);
                                    local_cat[static_cast<size_t>(ci)] += sz;
                                    totals.bytes[static_cast<size_t>(ci)] += sz;
                                    totals.files[static_cast<size_t>(ci)] += 1;
                                    total_bytes.fetch_add(sz);
                                }
                            } while (FindNextFileW(find, &fd));
                            FindClose(find);
                        }
                    }
                    core::FileCategory local_cat_best = core::FileCategory::Other;
                    uint64_t local_best_bytes = 0;
                    for (int c = 0; c < core::kFileCategoryCount; ++c) {
                        if (local_cat[static_cast<size_t>(c)] > local_best_bytes) {
                            local_best_bytes = local_cat[static_cast<size_t>(c)];
                            local_cat_best = static_cast<core::FileCategory>(c);
                        }
                    }
                    {
                        std::lock_guard<std::mutex> lk(qmu);
                        DirRec& rec = nodes[static_cast<size_t>(id)];
                        rec.files_bytes = bytes;
                        rec.files_count = files;
                        rec.category = local_cat_best;
                        // Copy depth before push_back: growing `nodes` invalidates `rec`.
                        const int child_depth = rec.depth + 1;
                        for (auto& sd : subdirs) {
                            if (nodes.size() >= kMaxDirs) {
                                truncated.store(true);
                                break;
                            }
                            DirRec child;
                            child.name = std::move(sd.first);
                            child.path = std::move(sd.second);
                            child.parent = id;
                            child.depth = child_depth;
                            const int ni = static_cast<int>(nodes.size());
                            nodes.push_back(std::move(child));
                            queue.push_back(ni);
                        }
                        --active;
                        qcv.notify_one();
                        if (active == 0 && head >= queue.size())
                            qcv.notify_all();
                    }
                }
            };
            std::vector<std::thread> workers;
            workers.reserve(static_cast<size_t>(worker_count));
            for (int i = 0; i < worker_count; ++i)
                workers.emplace_back(worker, i);
            for (auto& w : workers)
                w.join();

            tree.cancelled = token->cancelled.load();
            tree.truncated = truncated.load();
            tree.entries = entries.load();
            for (int c = 0; c < core::kFileCategoryCount; ++c) {
                uint64_t b = 0, f = 0;
                for (const CatTotals& t : thread_cats) {
                    b += t.bytes[static_cast<size_t>(c)];
                    f += t.files[static_cast<size_t>(c)];
                }
                tree.category_bytes[static_cast<size_t>(c)] = b;
                tree.category_files[static_cast<size_t>(c)] = f;
            }
            // Bottom-up sizes/categories (parent index always precedes its children).
            for (DirRec& r : nodes)
                r.size = r.files_bytes;
            for (size_t i = nodes.size(); i-- > 1;) {
                DirRec& child = nodes[i];
                if (child.parent < 0 ||
                    static_cast<size_t>(child.parent) >= nodes.size())
                    continue;
                DirRec& parent = nodes[static_cast<size_t>(child.parent)];
                parent.size += child.size;
                if (child.size > parent.best_child_size) {
                    parent.best_child_size = child.size;
                    parent.best_child_cat = child.category;
                }
            }
            for (DirRec& r : nodes) {
                if (r.files_count == 0 && r.best_child_size > 0)
                    r.category = r.best_child_cat;
            }
            if (!tree.cancelled) {
                std::vector<core::DiskUsageNode> built(nodes.size());
                for (size_t i = 0; i < nodes.size(); ++i) {
                    built[i].name = nodes[i].name;
                    built[i].path = nodes[i].path;
                    built[i].size = nodes[i].size;
                    built[i].is_dir = true;
                    built[i].category = nodes[i].category;
                    if (nodes[i].files_count > 0) {
                        core::DiskUsageNode files_node;
                        files_node.name = std::to_wstring(nodes[i].files_count) +
                                          (nodes[i].files_count == 1 ? L" file" : L" files");
                        files_node.path = nodes[i].path;
                        files_node.size = nodes[i].files_bytes;
                        files_node.is_dir = false;
                        files_node.category = nodes[i].category;
                        built[i].children.push_back(std::move(files_node));
                    }
                }
                for (size_t i = nodes.size(); i-- > 1;) {
                    const int p = nodes[i].parent;
                    if (p >= 0 && static_cast<size_t>(p) < built.size())
                        built[static_cast<size_t>(p)].children.push_back(std::move(built[i]));
                }
                tree.root_node = std::move(built[0]);
                tree.total_bytes = tree.root_node.size;
                tree.ok = true;
            }
        }
#endif
        {
            std::lock_guard<std::mutex> lk(shared->disk_usage_mu);
            if (shared->disk_usage_token == token)
                shared->disk_usage_token.reset();
        }
        if (done && shared && shared->dispatch) {
            shared->dispatch([done, tree = std::move(tree), generation]() mutable {
                (void)generation;
                done(std::move(tree));
            });
        }
    }).detach();
}

void Win32Platform::cancel_disk_usage_scan()
{
    std::shared_ptr<Shared> shared = shared_;
    if (!shared)
        return;
    std::lock_guard<std::mutex> lk(shared->disk_usage_mu);
    if (shared->disk_usage_token) {
        shared->disk_usage_token->cancelled.store(true);
        shared->disk_usage_token.reset();
    }
}

std::wstring Win32Platform::load_text_preview(const std::wstring& path, size_t max_bytes)
{
    std::vector<unsigned char> bytes;
    bool too_large = false;
    if (!read_file_bytes(path, bytes, max_bytes, too_large))
        return std::wstring();
    std::wstring text = decode_text_bytes(bytes);
    for (wchar_t& ch : text) {
        if (ch == L'\0' || ch == L'\t')
            ch = ch == L'\t' ? L' ' : L' ';
    }
    return text;
}

bool Win32Platform::dir_exists(const std::wstring& path) const
{
    if (core::is_this_pc(path))
        return true;
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool Win32Platform::file_exists(const std::wstring& path) const
{
    if (path.empty() || core::is_this_pc(path))
        return false;
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

core::OpResult Win32Platform::create_folder(const std::wstring& dir, const std::wstring& name)
{
    core::OpResult r;
    const std::wstring full = core::join_path(dir, name);
    if (!CreateDirectoryW(full.c_str(), nullptr)) {
        const DWORD err = GetLastError();
        r.error = err == ERROR_ALREADY_EXISTS ? L"An item named that already exists." : win_error(err);
        return r;
    }
    r.ok = true;
    r.path = full;
    return r;
}

core::OpResult Win32Platform::create_text_file(const std::wstring& dir, const std::wstring& name)
{
    core::OpResult r;
    const std::wstring full = core::join_path(dir, name);
    HANDLE file = CreateFileW(full.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        r.error = win_error(GetLastError());
        return r;
    }
    CloseHandle(file);
    r.ok = true;
    r.path = full;
    return r;
}

core::OpResult Win32Platform::create_bitmap_file(const std::wstring& dir, const std::wstring& name)
{
    core::OpResult r;
    const std::wstring full = core::join_path(dir, name);
    const int w = 64;
    const int h = 64;
    const int stride = (w * 3 + 3) & ~3;
    BITMAPFILEHEADER bf{};
    BITMAPINFOHEADER bi{};
    bi.biSize = sizeof(BITMAPINFOHEADER);
    bi.biWidth = w;
    bi.biHeight = h;
    bi.biPlanes = 1;
    bi.biBitCount = 24;
    bi.biCompression = BI_RGB;
    bi.biSizeImage = static_cast<DWORD>(stride * h);
    bf.bfType = 0x4D42;  // "BM"
    bf.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bf.bfSize = bf.bfOffBits + bi.biSizeImage;
    std::vector<unsigned char> pixels(static_cast<size_t>(stride * h), 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double t = static_cast<double>(y) / (h - 1);
            const int red = static_cast<int>(56 * (1 - t) + 10 * t);
            const int green = static_cast<int>(148 * (1 - t) + 92 * t);
            const int blue = static_cast<int>(235 * (1 - t) + 184 * t);
            unsigned char* p = pixels.data() + static_cast<size_t>(y * stride + x * 3);
            p[0] = static_cast<unsigned char>(blue);
            p[1] = static_cast<unsigned char>(green);
            p[2] = static_cast<unsigned char>(red);
        }
    }
    HANDLE file = CreateFileW(full.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        r.error = win_error(GetLastError());
        return r;
    }
    DWORD written = 0;
    bool ok = WriteFile(file, &bf, sizeof(bf), &written, nullptr) && written == sizeof(bf);
    ok = ok && WriteFile(file, &bi, sizeof(bi), &written, nullptr) && written == sizeof(bi);
    ok = ok && WriteFile(file, pixels.data(), static_cast<DWORD>(pixels.size()), &written, nullptr) &&
         written == pixels.size();
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(full.c_str());
        r.error = L"Could not write the bitmap image.";
        return r;
    }
    r.ok = true;
    r.path = full;
    return r;
}

namespace {

std::wstring app_shortcut_path(bool desktop)
{
    if (desktop) {
        const std::wstring dir = shell_known_folder(FOLDERID_Desktop);
        return dir.empty() ? std::wstring() : core::join_path(dir, core::explorer_desktop_shortcut_name());
    }
    size_t count = 0;
    const core::ExplorerShortcutSpec* specs = core::explorer_start_menu_shortcuts(count);
    const std::wstring dir = shell_known_folder(FOLDERID_Programs);
    if (dir.empty() || count == 0 || !specs)
        return std::wstring();
    return core::join_path(dir, specs[0].file_name);
}

bool write_shell_link_file(const std::wstring& lnk_path, const std::wstring& target,
                           const wchar_t* args, const wchar_t* description, const wchar_t* aumid)
{
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                reinterpret_cast<void**>(&link))) ||
        !link)
        return false;
    link->SetPath(target.c_str());
    if (args && *args)
        link->SetArguments(args);
    const std::wstring workdir = core::parent_path(target);
    if (!workdir.empty())
        link->SetWorkingDirectory(workdir.c_str());
    link->SetDescription(description ? description : L"LightExplorer");
    link->SetShowCmd(SW_SHOWNORMAL);
    if (aumid && *aumid) {
        static const IID kPropertyStoreIid = {
            0x886d8eeb, 0x8cf2, 0x4446, { 0x8d, 0x02, 0xcd, 0xba, 0x1d, 0xbd, 0xcf, 0x99 } };
        static const PROPERTYKEY kAppUserModelIdKey = {
            { 0x9F4C2855, 0x9F79, 0x4B23, { 0xA4, 0x8E, 0xE2, 0xE1, 0xD0, 0x4C, 0xA3, 0xB1 } }, 5 };
        IPropertyStore* store = nullptr;
        if (SUCCEEDED(link->QueryInterface(kPropertyStoreIid, reinterpret_cast<void**>(&store))) && store) {
            PROPVARIANT pv{};
            pv.vt = VT_LPWSTR;
            pv.pwszVal = const_cast<wchar_t*>(aumid);
            if (SUCCEEDED(store->SetValue(kAppUserModelIdKey, pv)))
                store->Commit();
            store->Release();
        }
    }
    IPersistFile* file = nullptr;
    HRESULT hr = link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file));
    if (SUCCEEDED(hr) && file)
        hr = file->Save(lnk_path.c_str(), TRUE);
    release_com(file);
    release_com(link);
    return SUCCEEDED(hr);
}

}  // namespace

core::OpResult Win32Platform::create_shortcut(const std::wstring& dir, const std::wstring& target,
                                              const std::wstring& name)
{
    core::OpResult r;
    const std::wstring full = core::join_path(dir, name);
    std::wstring resolved = target;
    if (resolved.empty() || resolved.rfind(L"::", 0) == 0)
        resolved = home_;
    IShellLinkW* link = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                  reinterpret_cast<void**>(&link));
    if (SUCCEEDED(hr) && link) {
        link->SetPath(resolved.c_str());
        const std::wstring parent = core::parent_path(resolved);
        if (!parent.empty() && parent != core::kThisPcPath)
            link->SetWorkingDirectory(parent.c_str());
        link->SetDescription(L"LightExplorer shortcut");
        IPersistFile* persist = nullptr;
        hr = link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&persist));
        if (SUCCEEDED(hr) && persist)
            hr = persist->Save(full.c_str(), TRUE);
        release_com(persist);
        release_com(link);
    }
    if (FAILED(hr)) {
        r.error = L"Could not create the shortcut.";
        return r;
    }
    r.ok = true;
    r.path = full;
    return r;
}

core::OpResult Win32Platform::create_zip_file(const std::wstring& dir, const std::wstring& name)
{
    core::OpResult r;
    const std::wstring full = core::join_path(dir, name);
    // Valid empty ZIP archive: End Of Central Directory record (22 bytes).
    static const unsigned char kEmptyZip[22] = { 0x50, 0x4B, 0x05, 0x06, 0, 0, 0, 0, 0, 0, 0, 0,
                                                 0,    0,    0,    0,    0, 0, 0, 0, 0, 0 };
    HANDLE file = CreateFileW(full.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        r.error = err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS ? L"An item named that already exists."
                                                                          : win_error(err);
        return r;
    }
    DWORD written = 0;
    const bool ok = WriteFile(file, kEmptyZip, sizeof(kEmptyZip), &written, nullptr) && written == sizeof(kEmptyZip);
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(full.c_str());
        r.error = L"Could not create the compressed folder.";
        return r;
    }
    r.ok = true;
    r.path = full;
    return r;
}

core::OpResult Win32Platform::compress_to_zip(const std::vector<std::wstring>& paths, const std::wstring& dir,
                                              const std::wstring& zip_name)
{
    core::OpResult r;
    if (paths.empty()) {
        r.error = L"Select the items to compress.";
        return r;
    }
    const std::wstring zip_path = core::join_path(dir, zip_name);
    std::vector<std::wstring> args = { L"-a", L"-c", L"-f", zip_path, L"-C", dir };
    for (const auto& p : paths)
        args.push_back(core::file_name(p));
    if (!run_tar(args)) {
        DeleteFileW(zip_path.c_str());
        r.error = L"Could not create the ZIP archive.";
        return r;
    }
    r.ok = true;
    r.path = zip_path;
    return r;
}

core::OpResult Win32Platform::extract_archive(const std::wstring& zip_path, const std::wstring& dest_dir)
{
    core::OpResult r;
    CreateDirectoryW(dest_dir.c_str(), nullptr);
    if (!run_tar({ L"-xf", zip_path, L"-C", dest_dir })) {
        RemoveDirectoryW(dest_dir.c_str());
        r.error = L"Could not extract the archive.";
        return r;
    }
    r.ok = true;
    r.path = dest_dir;
    return r;
}

core::OpResult Win32Platform::rename_item(const std::wstring& path, const std::wstring& new_name)
{
    core::OpResult r;
    if (new_name.empty() || new_name == L"." || new_name == L".." ||
        new_name.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) {
        r.error = L"The file name is not valid.";
        return r;
    }
    const std::wstring parent = core::parent_path(path);
    const std::wstring full = core::join_path(parent, new_name);
    if (core::iequals(full, path)) {
        r.ok = true;
        r.path = path;
        return r;
    }
    if (!MoveFileExW(path.c_str(), full.c_str(), 0)) {
        const DWORD err = GetLastError();
        r.error = err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS
                      ? L"An item with that name already exists."
                      : win_error(err);
        return r;
    }
    r.ok = true;
    r.path = full;
    return r;
}

core::OpResult Win32Platform::delete_items(const std::vector<std::wstring>& paths, bool permanent)
{
    core::OpResult r;
    if (paths.empty()) {
        r.ok = true;
        return r;
    }
    bool aborted = false;
    HRESULT hr = delete_with_ifileop(paths, permanent, owner_, aborted);
    if (FAILED(hr) && hr != E_ABORT && hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        // Fallback for shells where IFileOperation is unavailable (still shows the native
        // delete confirmation: no FOF_NOCONFIRMATION).
        std::wstring from;
        for (const auto& p : paths) {
            from += p;
            from.push_back(L'\0');
        }
        from.push_back(L'\0');
        SHFILEOPSTRUCTW op{};
        op.wFunc = FO_DELETE;
        op.hwnd = static_cast<HWND>(owner_);
        op.pFrom = from.c_str();
        op.fFlags = FOF_WANTNUKEWARNING | FOF_NOCONFIRMMKDIR | (permanent ? 0 : FOF_ALLOWUNDO);
        const int rc = SHFileOperationW(&op);
        aborted = op.fAnyOperationsAborted || rc == 0x71;  // DE_OPERATION_ABORTED
        if (rc != 0 && !aborted) {
            r.error = hr_error_text(HRESULT_FROM_WIN32(rc));
            return r;
        }
        if (aborted) {
            r.ok = false;
            r.cancelled = true;
            r.error = L"The operation was canceled.";
            return r;
        }
    }
    if (hr == E_ABORT || hr == HRESULT_FROM_WIN32(ERROR_CANCELLED) || aborted) {
        r.ok = false;
        r.cancelled = true;
        r.error = L"The operation was canceled.";
        return r;
    }
    if (FAILED(hr)) {
        r.error = hr_error_text(hr);
        return r;
    }
    r.ok = true;
    if (permanent) {
        last_delete_paths_.clear();
        last_delete_undoable_ = false;
    } else {
        last_delete_paths_ = paths;
        last_delete_undoable_ = true;
    }
    return r;
}

// Restores the items removed by the last recycle-bin delete: enumerates the Recycle Bin shell
// folder, matches each deleted item by display name + "System.Recycle.DeletedFrom" (original
// folder) and moves it back with IFileOperation.
core::OpResult Win32Platform::undo_delete()
{
    core::OpResult r;
    if (!last_delete_undoable_ || last_delete_paths_.empty()) {
        r.error = L"Nothing to undo.";
        return r;
    }
    const std::vector<std::wstring> targets = last_delete_paths_;
    last_delete_paths_.clear();
    last_delete_undoable_ = false;

    typedef HRESULT(WINAPI * PSGetPropertyKeyFromNameFn)(PCWSTR, PROPERTYKEY*);
    // BHID_SFObject (shlguid.h) as a local constant so initguid does not duplicate shlguid.
    static const GUID kBhIdSfObject = { 0x3981e224, 0xf559, 0x11d3,
                                        { 0x8e, 0x3a, 0x00, 0xc0, 0x4f, 0x68, 0x37, 0xd5 } };
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool ok = false;
    IShellItem* bin = nullptr;
    IShellFolder* folder = nullptr;
    IEnumIDList* ids = nullptr;
    HMODULE propsys = nullptr;
    do {
        if (FAILED(SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&bin))) || !bin)
            break;
        if (FAILED(bin->BindToHandler(nullptr, kBhIdSfObject, IID_PPV_ARGS(&folder))) || !folder)
            break;
        if (FAILED(folder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &ids)) || !ids)
            break;
        propsys = LoadLibraryW(L"propsys.dll");
        auto get_key = propsys ? reinterpret_cast<PSGetPropertyKeyFromNameFn>(
                                     reinterpret_cast<void*>(GetProcAddress(propsys, "PSGetPropertyKeyFromName")))
                               : nullptr;
        PROPERTYKEY deleted_from{};
        const bool have_key = get_key && SUCCEEDED(get_key(L"System.Recycle.DeletedFrom", &deleted_from));

        struct Restore {
            IShellItem* item = nullptr;
            std::wstring dest;
        };
        std::vector<Restore> restores;
        std::vector<bool> matched(targets.size(), false);
        LPITEMIDLIST pidl = nullptr;
        while (ids->Next(1, &pidl, nullptr) == S_OK && pidl) {
            IShellItem2* item = nullptr;
            if (SUCCEEDED(SHCreateItemWithParent(nullptr, folder, pidl, IID_PPV_ARGS(&item))) && item) {
                std::wstring name;
                PWSTR display = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &display)) && display) {
                    name = display;
                    CoTaskMemFree(display);
                }
                std::wstring from;
                if (have_key) {
                    PWSTR value = nullptr;
                    if (SUCCEEDED(item->GetString(deleted_from, &value)) && value) {
                        from = value;
                        CoTaskMemFree(value);
                    }
                }
                for (size_t ti = 0; ti < targets.size(); ++ti) {
                    if (matched[ti])
                        continue;
                    const std::wstring tname = core::file_name(targets[ti]);
                    const std::wstring tparent = core::normalize_path_lexical(core::parent_path(targets[ti]));
                    const bool name_ok = core::iequals(name, tname);
                    const bool from_ok = from.empty() || core::iequals(core::normalize_path_lexical(from), tparent);
                    if (name_ok && from_ok) {
                        Restore rs;
                        rs.item = item;
                        item->AddRef();
                        rs.dest = tparent;
                        restores.push_back(std::move(rs));
                        matched[ti] = true;
                        break;
                    }
                }
            }
            release_com(item);
            CoTaskMemFree(pidl);
            pidl = nullptr;
        }
        bool all = !restores.empty() && restores.size() == targets.size();
        for (bool m : matched)
            all = all && m;
        if (all) {
            IFileOperation* op = nullptr;
            HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_IFileOperation,
                                          reinterpret_cast<void**>(&op));
            if (SUCCEEDED(hr) && op) {
                op->SetOperationFlags(FOF_NOCONFIRMATION | FOF_NOCONFIRMMKDIR | FOF_NOERRORUI | FOF_SILENT);
                for (auto& rs : restores) {
                    IShellItem* dest = nullptr;
                    hr = SHCreateItemFromParsingName(rs.dest.c_str(), nullptr, IID_IShellItem,
                                                     reinterpret_cast<void**>(&dest));
                    if (SUCCEEDED(hr) && dest)
                        hr = op->MoveItem(rs.item, dest, nullptr, nullptr);
                    release_com(dest);
                    if (FAILED(hr))
                        break;
                }
                if (SUCCEEDED(hr)) {
                    hr = op->PerformOperations();
                    if (SUCCEEDED(hr)) {
                        BOOL aborted = FALSE;
                        if (SUCCEEDED(op->GetAnyOperationsAborted(&aborted)) && aborted)
                            hr = E_ABORT;
                    }
                }
                ok = SUCCEEDED(hr);
                release_com(op);
            }
        }
        for (auto& rs : restores)
            release_com(rs.item);
    } while (false);
    if (propsys)
        FreeLibrary(propsys);
    release_com(ids);
    release_com(folder);
    release_com(bin);
    if (SUCCEEDED(com))
        CoUninitialize();
    if (ok) {
        r.ok = true;
        return r;
    }
    r.error = L"Could not undo the last delete.";
    return r;
}

core::OpResult Win32Platform::restore_recycle_items(const std::vector<std::wstring>& item_paths)
{
    core::OpResult r = platform::restore_recycle_items(item_paths, owner_);
    if (r.ok)
        invalidate_search_cache(core::kRecycleBinPath);
    return r;
}

core::OpResult Win32Platform::delete_recycle_items(const std::vector<std::wstring>& item_paths)
{
    core::OpResult r = platform::delete_recycle_items(item_paths, owner_);
    if (r.ok)
        invalidate_search_cache(core::kRecycleBinPath);
    return r;
}

core::OpResult Win32Platform::empty_recycle_bin()
{
    core::OpResult r = platform::empty_recycle_bin(owner_);
    if (r.ok)
        invalidate_search_cache(core::kRecycleBinPath);
    return r;
}

core::OpResult Win32Platform::copy_items(const std::vector<std::wstring>& paths, const std::wstring& dest_dir,
                                         bool move)
{
    core::OpResult r;
    if (paths.empty()) {
        r.ok = true;
        return r;
    }
    const HRESULT hr = transfer_with_ifileop(paths, dest_dir, move);
    if (FAILED(hr)) {
        r.error = hr_error_text(hr);
        return r;
    }
    r.ok = true;
    r.path = dest_dir;
    return r;
}

void Win32Platform::show_error_dialog(const std::wstring& title, const std::wstring& message)
{
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = static_cast<HWND>(owner_);
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    cfg.pszWindowTitle = LIGHTEXPLORER_APP_NAME;
    cfg.pszMainIcon = TD_ERROR_ICON;
    cfg.pszMainInstruction = title.c_str();
    cfg.pszContent = message.c_str();
    TASKDIALOG_BUTTON ok{ IDOK, L"OK" };
    cfg.pButtons = &ok;
    cfg.cButtons = 1;
    cfg.nDefaultButton = IDOK;
    TaskDialogIndirect(&cfg, nullptr, nullptr, nullptr);
}

bool Win32Platform::set_clipboard_files(const std::vector<std::wstring>& paths, bool cut)
{
    bool opened = false;
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (OpenClipboard(nullptr)) {
            opened = true;
            break;
        }
        Sleep(8);
    }
    if (!opened)
        return false;
    EmptyClipboard();
    bool ok = true;
    if (!paths.empty()) {
        SIZE_T chars = 0;
        for (const auto& p : paths)
            chars += p.size() + 1;
        const SIZE_T bytes = sizeof(DROPFILES) + (chars + 1) * sizeof(wchar_t);
        HGLOBAL hdrop = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
        if (hdrop) {
            void* mem = GlobalLock(hdrop);
            if (mem) {
                DROPFILES* df = static_cast<DROPFILES*>(mem);
                df->pFiles = sizeof(DROPFILES);
                df->fWide = TRUE;
                wchar_t* dst = reinterpret_cast<wchar_t*>(static_cast<unsigned char*>(mem) + sizeof(DROPFILES));
                for (const auto& p : paths) {
                    memcpy(dst, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
                    dst += p.size() + 1;
                }
                *dst = L'\0';
                GlobalUnlock(hdrop);
                if (!SetClipboardData(CF_HDROP, hdrop))
                    GlobalFree(hdrop);
            } else {
                GlobalFree(hdrop);
            }
        }
        static const UINT effect_format = RegisterClipboardFormatW(L"Preferred DropEffect");
        HGLOBAL heffect = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
        if (heffect) {
            void* mem = GlobalLock(heffect);
            if (mem) {
                *static_cast<DWORD*>(mem) = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
                GlobalUnlock(heffect);
                if (!SetClipboardData(effect_format, heffect))
                    GlobalFree(heffect);
            } else {
                GlobalFree(heffect);
            }
        }
    }
    CloseClipboard();
    return ok;
}

bool Win32Platform::set_clipboard_text(const std::wstring& text)
{
    bool opened = false;
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (OpenClipboard(nullptr)) {
            opened = true;
            break;
        }
        Sleep(8);
    }
    if (!opened)
        return false;
    EmptyClipboard();
    bool ok = false;
    const SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem) {
        void* dst = GlobalLock(mem);
        if (dst) {
            memcpy(dst, text.c_str(), bytes);
            GlobalUnlock(mem);
            ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
            if (!ok)
                GlobalFree(mem);
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
    return ok;
}

bool Win32Platform::get_clipboard_files(std::vector<std::wstring>& paths, bool& cut)
{
    paths.clear();
    cut = false;
    bool opened = false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (OpenClipboard(nullptr)) {
            opened = true;
            break;
        }
        Sleep(2);
    }
    if (!opened)
        return false;
    HANDLE hdrop = GetClipboardData(CF_HDROP);
    if (hdrop) {
        HDROP drop = static_cast<HDROP>(hdrop);
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count && i < 1024; ++i) {
            const UINT len = DragQueryFileW(drop, i, nullptr, 0);
            if (len == 0)
                continue;
            std::wstring path(len + 1, L'\0');
            const UINT got = DragQueryFileW(drop, i, path.data(), len + 1);
            path.resize(got);
            if (!path.empty())
                paths.push_back(std::move(path));
        }
        static const UINT effect_format = RegisterClipboardFormatW(L"Preferred DropEffect");
        if (HANDLE heffect = GetClipboardData(effect_format)) {
            const DWORD* effect = static_cast<const DWORD*>(GlobalLock(heffect));
            if (effect) {
                cut = (*effect & DROPEFFECT_MOVE) != 0;
                GlobalUnlock(heffect);
            }
        }
    }
    CloseClipboard();
    return !paths.empty();
}

core::OpResult Win32Platform::open_path(const std::wstring& path)
{
    core::OpResult r;
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    sei.lpVerb = L"open";
    sei.lpFile = path.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        const DWORD err = GetLastError();
        // No registered handler: let Windows show its own "How do you want to open this
        // file?" chooser instead of failing silently (same as Explorer's double-click UX).
        if (err == ERROR_NO_ASSOCIATION || err == SE_ERR_NOASSOC) {
            SHELLEXECUTEINFOW retry{};
            retry.cbSize = sizeof(retry);
            retry.fMask = SEE_MASK_NOASYNC;
            retry.lpVerb = L"openas";
            retry.lpFile = path.c_str();
            retry.nShow = SW_SHOWNORMAL;
            if (!ShellExecuteExW(&retry)) {
                retry.lpVerb = L"open";
                ShellExecuteExW(&retry);
            }
            if (retry.hProcess) CloseHandle(retry.hProcess);
            r.ok = true;
            r.path = path;
            return r;
        }
        r.error = win_error(err);
        return r;
    }
    r.ok = true;
    r.path = path;
    return r;
}

bool Win32Platform::get_clipboard_text(std::wstring& text)
{
    text.clear();
    bool opened = false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (OpenClipboard(nullptr)) {
            opened = true;
            break;
        }
        Sleep(2);
    }
    if (!opened)
        return false;
    if (HANDLE handle = GetClipboardData(CF_UNICODETEXT)) {
        const wchar_t* raw = static_cast<const wchar_t*>(GlobalLock(handle));
        if (raw) {
            size_t len = 0;
            while (len < 1024u * 1024u && raw[len] != L'\0')
                ++len;
            text.assign(raw, len);
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    return !text.empty();
}

uint32_t Win32Platform::clipboard_sequence() const
{
    return static_cast<uint32_t>(GetClipboardSequenceNumber());
}

std::vector<std::wstring> Win32Platform::read_explorer_pinned_folders()
{
    // Structural read of the shell Quick Access namespace ({679f85cb-...}). Pinned items carry
    // System.Home.IsPinned = true; frequent/recent-only items do not. OneDrive/cloud pins may
    // not expose that property (or may be placeholders not hydrated on disk), so:
    //  - a missing/empty property result is treated as "unknown" and kept as a pin candidate
    //    instead of dropping the item when some other items were queried;
    //  - candidates under any OneDrive root (env/registry, even if offline/missing) or with
    //    cloud/offline attributes are kept even when GetFileAttributes fails;
    //  - only truly missing non-cloud paths and non-folder files are skipped.
    // Dedupes case-insensitively. Read-only.
    std::vector<std::wstring> pinned;
    std::vector<std::wstring> fallback;
    std::vector<std::wstring> cloud_roots;
    auto add_cloud_root = [&](const std::wstring& root) {
        const std::wstring norm = core::normalize_path_lexical(core::trim(root));
        if (norm.empty())
            return;
        if (std::any_of(cloud_roots.begin(), cloud_roots.end(),
                        [&](const std::wstring& r) { return core::iequals(r, norm); }))
            return;
        cloud_roots.push_back(norm);
    };
    add_cloud_root(onedrive_folder());
    for (const wchar_t* name : { L"OneDrive", L"OneDriveConsumer", L"OneDriveCommercial" }) {
        wchar_t buf[MAX_PATH * 2]{};
        const DWORD len = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
        if (len > 0 && len < std::size(buf))
            add_cloud_root(std::wstring(buf, len));
    }
    HKEY accounts = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\OneDrive\\Accounts", 0, KEY_READ,
                      &accounts) == ERROR_SUCCESS) {
        for (DWORD index = 0;; ++index) {
            wchar_t name[256]{};
            DWORD len = static_cast<DWORD>(std::size(name) - 1);
            if (RegEnumKeyExW(accounts, index, name, &len, nullptr, nullptr, nullptr, nullptr) !=
                ERROR_SUCCESS)
                break;
            HKEY account = nullptr;
            if (RegOpenKeyExW(accounts, name, 0, KEY_READ, &account) != ERROR_SUCCESS)
                continue;
            DWORD type = 0;
            DWORD bytes = 0;
            if (RegQueryValueExW(account, L"UserFolder", nullptr, &type, nullptr, &bytes) ==
                    ERROR_SUCCESS &&
                (type == REG_SZ || type == REG_EXPAND_SZ) && bytes >= sizeof(wchar_t) &&
                bytes <= 64 * 1024) {
                std::wstring raw(bytes / sizeof(wchar_t), L'\0');
                if (RegQueryValueExW(account, L"UserFolder", nullptr, &type,
                                     reinterpret_cast<BYTE*>(raw.data()), &bytes) == ERROR_SUCCESS) {
                    while (!raw.empty() && raw.back() == L'\0')
                        raw.pop_back();
                    if (type == REG_EXPAND_SZ) {
                        wchar_t expanded[MAX_PATH * 2]{};
                        const DWORD n = ExpandEnvironmentStringsW(
                            raw.c_str(), expanded, static_cast<DWORD>(std::size(expanded)));
                        if (n > 0 && n < std::size(expanded))
                            raw = std::wstring(expanded, n > 0 ? n - 1 : 0);
                    }
                    add_cloud_root(raw);
                }
            }
            RegCloseKey(account);
        }
        RegCloseKey(accounts);
    }
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    auto finish_com = [&]() {
        if (SUCCEEDED(com))
            CoUninitialize();
    };
    PIDLIST_ABSOLUTE qa = nullptr;
    if (FAILED(SHParseDisplayName(L"shell:::{679F85CB-0220-4080-B29B-5540CC05AAB6}", nullptr, &qa, 0,
                                  nullptr)) ||
        !qa) {
        finish_com();
        return pinned;
    }
    IShellFolder* folder = nullptr;
    if (FAILED(SHBindToObject(nullptr, qa, nullptr, IID_IShellFolder, reinterpret_cast<void**>(&folder))) ||
        !folder) {
        CoTaskMemFree(qa);
        finish_com();
        return pinned;
    }
    PROPERTYKEY pkey{};
    const bool have_pkey = SUCCEEDED(PSGetPropertyKeyFromName(L"System.Home.IsPinned", &pkey));
    auto push_unique = [](std::vector<std::wstring>& list, const std::wstring& p) {
        if (std::any_of(list.begin(), list.end(),
                        [&](const std::wstring& q) { return core::iequals(q, p); }))
            return;
        list.push_back(p);
    };
    // Returns true only when the property has an authoritative boolean/integer value; an empty
    // or failed value (common for OneDrive/cloud items) returns false so the item stays a pin
    // candidate instead of being discarded.
    auto query_pinned = [&](PIDLIST_ABSOLUTE abs, const std::wstring& path, bool& is_pinned) {
        is_pinned = false;
        if (!have_pkey)
            return false;
        auto read_store = [&](IPropertyStore* store) {
            if (!store)
                return false;
            bool ok = false;
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(store->GetValue(pkey, &pv))) {
                if (pv.vt == VT_BOOL) {
                    is_pinned = pv.boolVal != VARIANT_FALSE;
                    ok = true;
                } else if (pv.vt == VT_UI4) {
                    is_pinned = pv.ulVal != 0;
                    ok = true;
                } else if (pv.vt == VT_I4) {
                    is_pinned = pv.lVal != 0;
                    ok = true;
                }
            }
            PropVariantClear(&pv);
            return ok;
        };
        IPropertyStore* store = nullptr;
        if (SUCCEEDED(SHGetPropertyStoreFromIDList(abs, GPS_DEFAULT, IID_IPropertyStore,
                                                   reinterpret_cast<void**>(&store))) &&
            store) {
            const bool ok = read_store(store);
            store->Release();
            if (ok)
                return true;
        }
        if (!path.empty() &&
            SUCCEEDED(SHGetPropertyStoreFromParsingName(path.c_str(), nullptr, GPS_DEFAULT,
                                                        IID_IPropertyStore,
                                                        reinterpret_cast<void**>(&store))) &&
            store) {
            const bool ok = read_store(store);
            store->Release();
            if (ok)
                return true;
        }
        return false;
    };
    IEnumIDList* en = nullptr;
    if (SUCCEEDED(folder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_INCLUDEHIDDEN | SHCONTF_STORAGE,
                                      &en)) &&
        en) {
        LPITEMIDLIST child = nullptr;
        while (en->Next(1, &child, nullptr) == S_OK && child) {
            PIDLIST_ABSOLUTE abs = ILCombine(qa, child);
            if (abs) {
                PWSTR raw = nullptr;
                std::wstring path;
                if (SUCCEEDED(SHGetNameFromIDList(abs, SIGDN_FILESYSPATH, &raw)) && raw) {
                    path.assign(raw);
                    CoTaskMemFree(raw);
                }
                path = core::normalize_path_lexical(core::trim(path));
                const DWORD attrs =
                    path.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(path.c_str());
                if (!path.empty() && core::keep_pinned_folder_path(path, attrs, cloud_roots)) {
                    bool is_pinned = false;
                    if (query_pinned(abs, path, is_pinned)) {
                        if (is_pinned)
                            push_unique(pinned, path);
                    } else {
                        push_unique(fallback, path);
                    }
                }
                ILFree(abs);
            }
            CoTaskMemFree(child);
            child = nullptr;
        }
        en->Release();
    }
    folder->Release();
    CoTaskMemFree(qa);
    finish_com();
    // Keep every unqueried cloud fallback even when other items were authoritatively queried.
    for (const auto& p : fallback)
        push_unique(pinned, p);
    return pinned;
}

void Win32Platform::open_with(const std::wstring& path)
{
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"openas";
    sei.lpFile = path.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        sei.lpVerb = L"openwith";
        ShellExecuteExW(&sei);
    }
}

void Win32Platform::show_properties(const std::wstring& path)
{
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"properties";
    sei.lpFile = path.c_str();
    sei.nShow = SW_SHOW;
    ShellExecuteExW(&sei);
}

namespace {

// Select file_name in the newest live Explorer shell window whose location matches folder_url.
// Uses IShellFolderViewDual::SelectItem so the window lives in the real shell instance and keeps
// the user's live Explorer state (pinned Quick access items, tabs, saved views).
HWND select_file_in_matching_explorer(IShellWindows* windows, const std::wstring& folder_url,
                                      const std::wstring& file_name)
{
    if (!windows || folder_url.empty() || file_name.empty())
        return nullptr;
    long count = 0;
    if (FAILED(windows->get_Count(&count)))
        return nullptr;
    for (long i = count; i-- > 0;) {
        VARIANT idx;
        VariantInit(&idx);
        idx.vt = VT_I4;
        idx.lVal = i;
        IDispatch* disp = nullptr;
        HWND selected = nullptr;
        if (SUCCEEDED(windows->Item(idx, &disp)) && disp) {
            IWebBrowser2* browser = nullptr;
            if (SUCCEEDED(disp->QueryInterface(IID_IWebBrowser2, reinterpret_cast<void**>(&browser))) &&
                browser) {
                BSTR location = nullptr;
                if (SUCCEEDED(browser->get_LocationURL(&location)) && location &&
                    _wcsicmp(location, folder_url.c_str()) == 0) {
                    SHANDLE_PTR wh = 0;
                    IDispatch* doc_disp = nullptr;
                    if (SUCCEEDED(browser->get_HWND(&wh)) && wh &&
                        SUCCEEDED(browser->get_Document(&doc_disp)) && doc_disp) {
                        IShellFolderViewDual* view = nullptr;
                        if (SUCCEEDED(doc_disp->QueryInterface(
                                IID_IShellFolderViewDual, reinterpret_cast<void**>(&view))) &&
                            view) {
                            Folder* folder = nullptr;
                            if (SUCCEEDED(view->get_Folder(&folder)) && folder) {
                                BSTR bname = SysAllocString(file_name.c_str());
                                FolderItem* item = nullptr;
                                if (bname && SUCCEEDED(folder->ParseName(bname, &item)) && item) {
                                    VARIANT vfi;
                                    VariantInit(&vfi);
                                    vfi.vt = VT_DISPATCH;
                                    vfi.pdispVal = item;
                                    // SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_ENSUREVISIBLE |
                                    // SVSI_FOCUSED: same selection/focus state as Explorer /select.
                                    if (SUCCEEDED(view->SelectItem(&vfi, 0x1D)))
                                        selected = reinterpret_cast<HWND>(wh);
                                    VariantClear(&vfi);
                                }
                                if (bname)
                                    SysFreeString(bname);
                                release_com(folder);
                            }
                            release_com(view);
                        }
                        release_com(doc_disp);
                    }
                }
                if (location)
                    SysFreeString(location);
                release_com(browser);
            }
            release_com(disp);
        }
        VariantClear(&idx);
        if (selected)
            return selected;
    }
    return nullptr;
}

// Ask the already-running genuine Windows Explorer shell to open a new Explorer window via
// Shell.Application.Explore. This reuses the live shell instance/user profile state (pinned
// Quick access items, tabs, saved views) instead of spawning an isolated explorer.exe process,
// and bypasses our HKCU default-manager/App Paths overrides. Returns false on COM failure so the
// caller can fall back to a direct absolute explorer.exe launch.
bool shell_explore_existing(const std::wstring& folder, const std::wstring& select_file)
{
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool uninit_com = SUCCEEDED(co);
    auto finish = [&]() {
        if (uninit_com)
            CoUninitialize();
    };
    IShellDispatch* shell = nullptr;
    if (FAILED(CoCreateInstance(CLSID_Shell, nullptr, CLSCTX_INPROC_SERVER, IID_IShellDispatch,
                                reinterpret_cast<void**>(&shell))) ||
        !shell) {
        finish();
        return false;
    }
    IShellWindows* windows = nullptr;
    CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER | CLSCTX_INPROC_SERVER,
                     IID_IShellWindows, reinterpret_cast<void**>(&windows));
    std::wstring folder_url;
    if (!select_file.empty()) {
        wchar_t url[2048]{};
        DWORD len = static_cast<DWORD>(std::size(url));
        if (SUCCEEDED(UrlCreateFromPathW(folder.c_str(), url, &len, 0)) && len > 0 && url[0])
            folder_url = url;
    }

    VARIANT vdir;
    VariantInit(&vdir);
    vdir.vt = VT_BSTR;
    vdir.bstrVal = SysAllocString(folder.c_str());
    const HRESULT hr = vdir.bstrVal ? shell->Explore(vdir) : E_OUTOFMEMORY;
    VariantClear(&vdir);
    release_com(shell);
    bool ok = SUCCEEDED(hr);
    if (ok && !select_file.empty() && windows && !folder_url.empty()) {
        // Explore may create a new window asynchronously or focus an existing one at the same
        // folder; poll briefly for the matching live window, then select the target file.
        for (int attempt = 0; attempt < 100; ++attempt) {
            if (HWND hwnd = select_file_in_matching_explorer(windows, folder_url, select_file)) {
                SetForegroundWindow(hwnd);
                break;
            }
            Sleep(10);
        }
    }
    release_com(windows);
    finish();
    return ok;
}

}  // namespace

void Win32Platform::show_in_explorer(const std::wstring& path)
{
    // Prefer asking the live Windows Explorer shell to open the folder (Shell.Application.Explore)
    // so the window lives in the real shell instance and sees the user's current Explorer state
    // (pinned Quick access entries, tabs, saved views). Direct explorer.exe launching can create
    // an isolated process that looks stale relative to Explorer's live state and would also be
    // vulnerable to our HKCU default-manager/App Paths overrides. Fallback: absolute explorer.exe.
    const bool this_pc = core::is_this_pc(path) || path.empty();
    const std::wstring normalized = this_pc ? std::wstring() : core::normalize_path_lexical(path);
    const bool is_folder = this_pc || core::is_drive_root(normalized) || dir_exists(normalized);
    const std::wstring target_folder =
        this_pc ? std::wstring(L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}")
                : (is_folder ? normalized : core::parent_path(normalized));
    const std::wstring select_file = is_folder ? std::wstring() : core::file_name(normalized);
    if (shell_explore_existing(target_folder, select_file))
        return;

    // Fallback when the shell COM object is unavailable: launch the real explorer.exe by
    // absolute path with CreateProcessW so neither App Paths nor HKCU defaults loop back.
    std::wstring params;
    if (this_pc)
        params = L"shell:MyComputerFolder";
    else if (is_folder)
        params = L"\"" + normalized + L"\"";
    else
        params = L"/select,\"" + normalized + L"\"";
    wchar_t windir[MAX_PATH]{};
    const UINT n = GetWindowsDirectoryW(windir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return;
    const std::wstring exe = std::wstring(windir, n) + L"\\explorer.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES)
        return;
    std::wstring cmd = L"\"" + exe + L"\" " + params;
    std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exe.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                       &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

void Win32Platform::open_shell_folder(const std::wstring& shell_uri)
{
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = shell_uri.c_str();
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
}

void Win32Platform::open_new_window(const std::wstring& path)
{
    const std::wstring exe = exe_path();
    const std::wstring args = core::new_window_command_args(path);
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // Create suspended so AllowSetForegroundWindow(pid) is in place before the child can create
    // and focus its window (avoids the child-beats-the-caller foreground race).
    if (CreateProcessW(exe.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED,
                       nullptr, nullptr, &si, &pi)) {
        AllowSetForegroundWindow(pi.dwProcessId);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

void Win32Platform::open_folder_options()
{
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = L"rundll32.exe";
    sei.lpParameters = L"shell32.dll,Options_RunDLL 0";
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
}

void Win32Platform::add_network_location()
{
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = L"rundll32.exe";
    sei.lpParameters = L"netplwiz.dll,AddNetPlaceRunDll";
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
}

void Win32Platform::open_in_notepad(const std::wstring& path)
{
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = L"notepad.exe";
    const std::wstring params = L"\"" + path + L"\"";
    sei.lpParameters = params.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        sei.lpFile = path.c_str();
        sei.lpParameters = nullptr;
        ShellExecuteExW(&sei);
    }
}

void Win32Platform::release_shell_menu()
{
    // Mark the helpers idle: both stay warm for a few minutes so rapid context menus reuse the
    // already-loaded shell extensions; their reapers then kill the processes (all third-party
    // extensions/threads/handles die with them). This process never loaded them.
    active_shell_client_ = nullptr;
    if (shell_prefetch_host_)
        shell_prefetch_host_->release();
    if (shell_menu_host_)
        shell_menu_host_->release();
}

void Win32Platform::release_shell_context_menu()
{
    release_shell_menu();
}

void Win32Platform::suspend_shell_context_menu()
{
    // Minimized/hidden: terminate warm helpers instead of keeping third-party shell extensions
    // loaded for the idle keep-alive window.
    active_shell_client_ = nullptr;
    if (shell_prefetch_host_) {
        shell_prefetch_host_->cancel_prefetch();
        shell_prefetch_host_.reset();
    }
    if (shell_menu_host_) {
        shell_menu_host_->cancel_prefetch();
        shell_menu_host_.reset();
    }
}

Win32Platform::~Win32Platform()
{
    if (enum_worker_)
        enum_worker_->stop_join();
    enum_worker_.reset();
    enum_cache_.reset();
    if (search_)
        search_->shutdown();
    search_.reset();
    active_shell_client_ = nullptr;
    // Stop prefetch workers and kill both helper processes cleanly (no leftover shell hosts).
    if (shell_prefetch_host_) {
        shell_prefetch_host_->cancel_prefetch();
        shell_prefetch_host_.reset();
    }
    if (shell_menu_host_) {
        shell_menu_host_->cancel_prefetch();
        shell_menu_host_.reset();
    }
}

void Win32Platform::prefetch_shell_context_menu(const std::vector<std::wstring>& paths,
                                                const std::wstring& folder_path, int delay_ms,
                                                bool include_icons)
{
    if (dev_ || !owner_)
        return;
    HWND hwnd = static_cast<HWND>(owner_);
    // Allow prewarm during creation before the first ShowWindow; minimized is still a no-op.
    if (!IsWindow(hwnd) || IsIconic(hwnd))
        return;
    if (!shell_prefetch_host_)
        shell_prefetch_host_ = std::make_unique<ShellMenuHostClient>();
    shell_prefetch_host_->prefetch(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd)), paths,
                                   folder_path, static_cast<uint32_t>(std::max(0, delay_ms)),
                                   include_icons, last_delete_undoable_ ? 1ULL : 0ULL);
}

void Win32Platform::cancel_pending_shell_context_prefetch()
{
    if (shell_prefetch_host_)
        shell_prefetch_host_->cancel_pending_prefetch();
}

void Win32Platform::cancel_shell_context_prefetch()
{
    if (shell_prefetch_host_)
        shell_prefetch_host_->cancel_prefetch();
}

bool Win32Platform::enumerate_shell_context_menu(const std::vector<std::wstring>& paths,
                                                  const std::wstring& folder_path,
                                                  std::vector<core::ShellMenuEntry>& out,
                                                  bool include_icons)
{
    out.clear();
    // DEV never loads third-party shell extensions; the harness uses FakePlatform instead.
    if (dev_ || !owner_)
        return false;
    const uint64_t hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(owner_));
    const uint64_t extra_state = last_delete_undoable_ ? 1ULL : 0ULL;
    if (!shell_prefetch_host_)
        shell_prefetch_host_ = std::make_unique<ShellMenuHostClient>();
    if (shell_prefetch_host_->try_cached(hwnd, paths, folder_path, include_icons, extra_state,
                                         out)) {
        active_shell_client_ = shell_prefetch_host_.get();
        return true;
    }
    shell_prefetch_host_->cancel_pending_prefetch();
    ShellMenuHostClient* client = nullptr;
    // A background prefetch must never block a real right-click: only reuse the prefetch
    // helper when its worker is idle; otherwise use the dedicated interactive helper.
    if (shell_prefetch_host_->has_live_helper() && !shell_prefetch_host_->is_prefetch_busy())
        client = shell_prefetch_host_.get();
    else if (shell_menu_host_ && shell_menu_host_->has_live_helper())
        client = shell_menu_host_.get();
    else if (!shell_prefetch_host_->is_prefetch_busy())
        client = shell_prefetch_host_.get();
    else {
        if (!shell_menu_host_)
            shell_menu_host_ = std::make_unique<ShellMenuHostClient>();
        client = shell_menu_host_.get();
    }
    if (!client->enumerate(hwnd, paths, folder_path, out, include_icons, extra_state)) {
        out.clear();
        if (client != shell_prefetch_host_.get() && shell_prefetch_host_ &&
            !shell_prefetch_host_->is_prefetch_busy()) {
            if (!shell_prefetch_host_->enumerate(hwnd, paths, folder_path, out, include_icons,
                                                 extra_state)) {
                out.clear();
                return false;
            }
            client = shell_prefetch_host_.get();
        } else {
            return false;
        }
    }
    active_shell_client_ = client;
    return true;
}

bool Win32Platform::enumerate_shell_context_submenu(const std::vector<uint32_t>& path,
                                                     std::vector<core::ShellMenuEntry>& out)
{
    out.clear();
    if (dev_ || !active_shell_client_)
        return false;
    return active_shell_client_->enumerate_submenu(path, out);
}

bool Win32Platform::invoke_shell_context_menu_command(uint32_t command_id)
{
    if (dev_ || !active_shell_client_)
        return false;
    return active_shell_client_->invoke(command_id);
}

core::OpResult Win32Platform::run_as_admin(const std::wstring& path)
{
    core::OpResult r;
    if (dev_) {
        r.error = L"Blocked in DEV sandbox.";
        return r;
    }
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"runas";
    sei.lpFile = path.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        r.error = L"Elevation was cancelled or could not be started.";
        return r;
    }
    r.ok = true;
    r.path = path;
    return r;
}

core::OpResult Win32Platform::set_as_background(const std::wstring& image_path)
{
    core::OpResult r;
    if (dev_) {
        r.error = L"Blocked in DEV sandbox.";
        return r;
    }
    if (!SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, const_cast<wchar_t*>(image_path.c_str()),
                               SPIF_UPDATEINIFILE | SPIF_SENDCHANGE)) {
        r.error = L"Windows could not set the desktop background.";
        return r;
    }
    r.ok = true;
    r.path = image_path;
    return r;
}

core::OpResult Win32Platform::rotate_image(const std::wstring& image_path, bool left)
{
    core::OpResult r;
    const std::wstring ext = core::extension_lower(image_path);
    const wchar_t* mime = nullptr;
    if (ext == L".jpg" || ext == L".jpeg") mime = L"image/jpeg";
    else if (ext == L".png") mime = L"image/png";
    else if (ext == L".bmp") mime = L"image/bmp";
    else if (ext == L".gif") mime = L"image/gif";
    else if (ext == L".tif" || ext == L".tiff") mime = L"image/tiff";
    if (!mime) {
        r.error = L"Rotating this image type is not supported.";
        return r;
    }

    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token = 0;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) {
        r.error = L"Could not start the image pipeline.";
        return r;
    }
    bool ok = false;
    std::wstring error;
    const std::wstring temp = image_path + L".lrot.tmp";
    {
        UINT num = 0, size = 0;
        CLSID encoder{};
        bool have_encoder = false;
        if (Gdiplus::GetImageEncodersSize(&num, &size) == Gdiplus::Ok && size > 0) {
            std::vector<BYTE> buffer(size);
            auto* info = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buffer.data());
            if (Gdiplus::GetImageEncoders(num, size, info) == Gdiplus::Ok) {
                for (UINT i = 0; i < num; ++i) {
                    if (wcscmp(info[i].MimeType, mime) == 0) {
                        encoder = info[i].Clsid;
                        have_encoder = true;
                        break;
                    }
                }
            }
        }
        Gdiplus::Bitmap bitmap(image_path.c_str());
        if (!have_encoder) {
            error = L"No image encoder is available for this file type.";
        } else if (bitmap.GetLastStatus() != Gdiplus::Ok) {
            error = L"The image could not be opened.";
        } else if (bitmap.RotateFlip(left ? Gdiplus::Rotate270FlipNone : Gdiplus::Rotate90FlipNone) != Gdiplus::Ok) {
            error = L"The image could not be rotated.";
        } else if (bitmap.Save(temp.c_str(), &encoder, nullptr) != Gdiplus::Ok) {
            error = L"The rotated image could not be saved.";
        } else if (!ReplaceFileW(image_path.c_str(), temp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS,
                                 nullptr, nullptr) &&
                   !MoveFileExW(temp.c_str(), image_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            error = L"The rotated image could not replace the original.";
        } else {
            ok = true;
        }
        if (!ok)
            DeleteFileW(temp.c_str());
    }
    Gdiplus::GdiplusShutdown(token);
    if (!ok) {
        r.error = error.empty() ? L"Could not rotate the image." : error;
        return r;
    }
    r.ok = true;
    r.path = image_path;
    return r;
}

bool Win32Platform::shell_folder_verb_registered() const
{
    // Fully active only when every folder/background/drive verb exists and points to this exe;
    // a partial/stale set reads as unchecked and the next click completes it.
    const std::wstring exe = exe_path();
    if (exe.empty())
        return false;
    const std::wstring quoted = L"\"" + exe + L"\"";
    const std::wstring icon = quoted + L",0";
    struct Target {
        const wchar_t* key;
        const wchar_t* arg;
    };
    const Target targets[] = {
        { kFolderVerbKey, L" \"%1\"" },
        { kFolderVerbBgKey, L" \"%V\"" },
        { kDriveVerbKey, L" \"%1\"" },
        { L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\shell\\LightExplorer",
          L" \"shell:MyComputerFolder\"" },
    };
    for (const auto& target : targets) {
        const std::wstring key(target.key);
        if (!reg_key_exists(HKEY_CURRENT_USER, target.key))
            return false;
        const std::wstring label = reg_get_string(HKEY_CURRENT_USER, target.key, nullptr);
        // Accept the legacy label during migration; setup/set_shell_integration rewrite it.
        if (label != core::kShowInLightExplorerLabel && label != L"Open in LightExplorer")
            return false;
        if (reg_get_string(HKEY_CURRENT_USER, key.c_str(), L"Icon") != icon)
            return false;
        const std::wstring cmd = key + L"\\command";
        if (reg_get_string(HKEY_CURRENT_USER, cmd.c_str(), nullptr) != quoted + target.arg)
            return false;
    }
    return true;
}

bool Win32Platform::shell_integration_active() const
{
    return reg_value_exists(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"HooksEnabled");
}

bool Win32Platform::shell_default_manager() const
{
    const std::wstring exe = exe_path();
    const std::wstring quoted = L"\"" + exe + L"\"";
    const std::wstring open_cmd = quoted + L" \"%1\"";
    const std::wstring thispc_cmd = quoted + L" \"shell:MyComputerFolder\"";
    const std::wstring user_cmd = quoted + L" \"shell:UsersFilesFolder\"";
    auto verb_ok = [](const std::wstring& verb_key, const std::wstring& expect) {
        const std::wstring cmd = verb_key + L"\\command";
        return reg_get_string(HKEY_CURRENT_USER, cmd.c_str(), nullptr) == expect &&
               reg_value_exists(HKEY_CURRENT_USER, cmd.c_str(), L"DelegateExecute") &&
               reg_get_string(HKEY_CURRENT_USER, cmd.c_str(), L"DelegateExecute").empty();
    };
    const std::wstring dir_verb = std::wstring(kClassesDirShellKey) + L"\\" + kDefaultManagerVerb;
    const std::wstring drive_verb = std::wstring(kClassesDriveShellKey) + L"\\" + kDefaultManagerVerb;
    const std::wstring wine_open =
        std::wstring(kWinEHomeClsidKey) + L"\\shell\\opennewwindow";
    const std::wstring thispc = kThisPcClsidKey;
    const std::wstring user = kUserFilesClsidKey;
    const std::wstring thispc_open = thispc + L"\\shell\\open";
    const std::wstring user_open = user + L"\\shell\\open";
    return reg_get_string(HKEY_CURRENT_USER, kClassesDirShellKey, nullptr) == kDefaultManagerVerb &&
           reg_get_string(HKEY_CURRENT_USER, (dir_verb + L"\\command").c_str(), nullptr) == open_cmd &&
           reg_get_string(HKEY_CURRENT_USER, kClassesDriveShellKey, nullptr) == kDefaultManagerVerb &&
           reg_get_string(HKEY_CURRENT_USER, (drive_verb + L"\\command").c_str(), nullptr) == open_cmd &&
           verb_ok(wine_open, quoted) &&
           reg_get_string(HKEY_CURRENT_USER, (thispc + L"\\shell").c_str(), nullptr) == L"open" &&
           verb_ok(thispc_open, thispc_cmd) &&
           reg_get_string(HKEY_CURRENT_USER, (user + L"\\shell").c_str(), nullptr) == L"open" &&
           verb_ok(user_open, user_cmd) &&
           reg_get_string(HKEY_CURRENT_USER, kAppPathsExplorerKey, nullptr) == quoted;
}

core::OpResult Win32Platform::set_shell_integration(bool folder_verb, bool default_manager)
{
    core::OpResult r;
    if (dev_) {
        r.error = L"Blocked in DEV sandbox.";
        return r;
    }
    const bool hooks_were_on =
        reg_value_exists(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"HooksEnabled");
    std::wstring pending_host_exe;
    std::wstring pending_host_cmd;
    const std::wstring exe = exe_path();
    const std::wstring quoted = L"\"" + exe + L"\"";
    const std::wstring open_cmd = quoted + L" \"%1\"";
    const std::wstring thispc_cmd = quoted + L" \"shell:MyComputerFolder\"";
    const std::wstring user_cmd = quoted + L" \"shell:UsersFilesFolder\"";
    const size_t slash = exe.find_last_of(L"\\/");
    const std::wstring exe_dir = slash == std::wstring::npos ? std::wstring() : exe.substr(0, slash);

    const std::wstring dir_open = std::wstring(kClassesDirShellKey) + L"\\open";
    const std::wstring dir_cmd = dir_open + L"\\command";
    const std::wstring drive_open = std::wstring(kClassesDriveShellKey) + L"\\open";
    const std::wstring drive_cmd = drive_open + L"\\command";
    const std::wstring dir_def_verb = std::wstring(kClassesDirShellKey) + L"\\" + kDefaultManagerVerb;
    const std::wstring dir_def_cmd = dir_def_verb + L"\\command";
    const std::wstring drive_def_verb = std::wstring(kClassesDriveShellKey) + L"\\" + kDefaultManagerVerb;
    const std::wstring drive_def_cmd = drive_def_verb + L"\\command";
    const std::wstring wine_open =
        std::wstring(kWinEHomeClsidKey) + L"\\shell\\opennewwindow";
    const std::wstring wine_cmd = wine_open + L"\\command";
    const std::wstring thispc = kThisPcClsidKey;
    const std::wstring user = kUserFilesClsidKey;
    const std::wstring thispc_shell = thispc + L"\\shell";
    const std::wstring thispc_open = thispc_shell + L"\\open";
    const std::wstring thispc_cmd_key = thispc_open + L"\\command";
    const std::wstring user_shell = user + L"\\shell";
    const std::wstring user_open = user_shell + L"\\open";
    const std::wstring user_cmd_key = user_open + L"\\command";

    struct BackupValue {
        const wchar_t* name;
        std::wstring key;
        const wchar_t* value;
    };
    const std::vector<BackupValue> targets = {
        { L"dir_shell", kClassesDirShellKey, nullptr },
        { L"dir_open_cmd", dir_cmd, nullptr },
        { L"dir_open_de", dir_cmd, L"DelegateExecute" },
        { L"drive_shell", kClassesDriveShellKey, nullptr },
        { L"drive_open_cmd", drive_cmd, nullptr },
        { L"drive_open_de", drive_cmd, L"DelegateExecute" },
        { L"wine_cmd", wine_cmd, nullptr },
        { L"wine_de", wine_cmd, L"DelegateExecute" },
        { L"thispc_shell", thispc_shell, nullptr },
        { L"thispc_open_cmd", thispc_cmd_key, nullptr },
        { L"thispc_open_de", thispc_cmd_key, L"DelegateExecute" },
        { L"user_shell", user_shell, nullptr },
        { L"user_open_cmd", user_cmd_key, nullptr },
        { L"user_open_de", user_cmd_key, L"DelegateExecute" },
        { L"app_paths_exe", kAppPathsExplorerKey, nullptr },
        { L"app_paths_dir", kAppPathsExplorerKey, L"Path" },
    };

    auto backup_save = [&]() {
        if (reg_key_exists(HKEY_CURRENT_USER, kIntegrationBackupKey) &&
            reg_get_string(HKEY_CURRENT_USER, kIntegrationBackupKey, L"__saved") == L"1")
            return true;
        bool good = true;
        for (const auto& t : targets) {
            std::wstring enc = L"A:";
            if (reg_value_exists(HKEY_CURRENT_USER, t.key.c_str(), t.value)) {
                const std::wstring value = reg_get_string(HKEY_CURRENT_USER, t.key.c_str(), t.value);
                // Never treat our own stale values (e.g. upgrade without a backup key) as the
                // user's original Windows values; record them as absent so uninstall/disable
                // cannot restore LightExplorer pointing at itself.
                const bool ours = value.find(L"LightExplorer") != std::wstring::npos ||
                                  value == L"LightExplorer.Open";
                if (!ours)
                    enc = L"P:" + value;
            }
            good = good && reg_set_string(HKEY_CURRENT_USER, kIntegrationBackupKey, t.name, enc.c_str());
        }
        good = good && reg_set_string(HKEY_CURRENT_USER, kIntegrationBackupKey, L"__saved", L"1");
        return good;
    };
    auto backup_absent = [&](const wchar_t* name) {
        if (!reg_value_exists(HKEY_CURRENT_USER, kIntegrationBackupKey, name))
            return false;
        return reg_get_string(HKEY_CURRENT_USER, kIntegrationBackupKey, name).rfind(L"A:", 0) == 0;
    };
    auto delete_value = [](const std::wstring& key_name, const wchar_t* value_name) {
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, key_name.c_str(), 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS)
            return true;
        const LONG dr = RegDeleteValueW(k, value_name);
        RegCloseKey(k);
        return dr == ERROR_SUCCESS || dr == ERROR_FILE_NOT_FOUND;
    };
    auto backup_restore = [&]() {
        if (!reg_key_exists(HKEY_CURRENT_USER, kIntegrationBackupKey))
            return true;
        bool good = true;
        for (const auto& t : targets) {
            if (!reg_value_exists(HKEY_CURRENT_USER, kIntegrationBackupKey, t.name))
                continue;
            const std::wstring enc = reg_get_string(HKEY_CURRENT_USER, kIntegrationBackupKey, t.name);
            if (enc.rfind(L"P:", 0) == 0)
                good = good && reg_set_string(HKEY_CURRENT_USER, t.key.c_str(), t.value, enc.substr(2).c_str());
            else if (enc.rfind(L"A:", 0) == 0)
                good = good && delete_value(t.key, t.value);
        }
        auto drop_verb_if_empty = [&](const std::wstring& verb_key, const wchar_t* cmd_name,
                                      const wchar_t* de_name) {
            if (backup_absent(cmd_name) && backup_absent(de_name) &&
                reg_key_exists(HKEY_CURRENT_USER, verb_key.c_str()))
                RegDeleteTreeW(HKEY_CURRENT_USER, verb_key.c_str());
        };
        drop_verb_if_empty(dir_open, L"dir_open_cmd", L"dir_open_de");
        drop_verb_if_empty(drive_open, L"drive_open_cmd", L"drive_open_de");
        drop_verb_if_empty(wine_open, L"wine_cmd", L"wine_de");
        drop_verb_if_empty(thispc_open, L"thispc_open_cmd", L"thispc_open_de");
        drop_verb_if_empty(user_open, L"user_open_cmd", L"user_open_de");
        if (backup_absent(L"app_paths_exe") && backup_absent(L"app_paths_dir") &&
            reg_key_exists(HKEY_CURRENT_USER, kAppPathsExplorerKey))
            RegDeleteTreeW(HKEY_CURRENT_USER, kAppPathsExplorerKey);
        RegDeleteTreeW(HKEY_CURRENT_USER, kIntegrationBackupKey);
        return good;
    };
    auto hook_host_pids = [&]() {
        std::vector<DWORD> pids;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE)
            return pids;
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (_wcsnicmp(pe.szExeFile, L"LightExplorerHookHost", 21) == 0 &&
                    _wcsicmp(pe.szExeFile + (wcslen(pe.szExeFile) >= 4 ? wcslen(pe.szExeFile) - 4 : 0),
                             L".exe") == 0)
                    pids.push_back(pe.th32ProcessID);
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
        return pids;
    };
    auto stop_hook_host = [&]() {
        for (DWORD pid : hook_host_pids()) {
            HANDLE p = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
            if (!p)
                continue;
            TerminateProcess(p, 0);
            WaitForSingleObject(p, 2000);
            CloseHandle(p);
        }
    };
    auto start_hook_host = [&](const std::wstring& host_path, const std::wstring& cmd) {
        if (!hook_host_pids().empty())
            return true;
        if (GetFileAttributesW(host_path.c_str()) == INVALID_FILE_ATTRIBUTES)
            return false;
        std::wstring mutable_cmd = cmd;
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(host_path.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
            return false;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
    };
    auto remove_ours_verb = [&](const wchar_t* verb_key) {
        const std::wstring path(verb_key);
        const std::wstring cmd = path + L"\\command";
        const std::wstring value = reg_get_string(HKEY_CURRENT_USER, cmd.c_str(), nullptr);
        if (!value.empty() && value.find(L"LightExplorer") != std::wstring::npos &&
            reg_key_exists(HKEY_CURRENT_USER, path.c_str()))
            RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
    };
    auto cleanup_old_layout = [&]() {
        // Never keep Folder-class overrides from older builds (Claude/OneCommander: Folder is
        // too broad); also drop old explore/opennewwindow, OpenInExplorer and legacy ProgID keys.
        remove_ours_verb(L"Software\\Classes\\Folder\\shell\\open");
        remove_ours_verb(L"Software\\Classes\\Folder\\shell\\explore");
        remove_ours_verb(L"Software\\Classes\\Folder\\shell\\opennewwindow");
        remove_ours_verb(L"Software\\Classes\\Directory\\shell\\explore");
        remove_ours_verb(L"Software\\Classes\\Directory\\shell\\opennewwindow");
        remove_ours_verb(L"Software\\Classes\\Drive\\shell\\explore");
        remove_ours_verb(L"Software\\Classes\\Drive\\shell\\opennewwindow");
        const wchar_t* const open_in[] = {
            L"Software\\Classes\\Directory\\shell\\OpenInExplorer",
            L"Software\\Classes\\Drive\\shell\\OpenInExplorer",
            L"Software\\Classes\\Folder\\shell\\OpenInExplorer",
        };
        for (const wchar_t* key : open_in)
            if (reg_key_exists(HKEY_CURRENT_USER, key))
                RegDeleteTreeW(HKEY_CURRENT_USER, key);
        if (reg_key_exists(HKEY_CURRENT_USER, L"Software\\Classes\\LightExplorer.Open"))
            RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\LightExplorer.Open");
    };

    bool ok = true;
    if (default_manager)
        ok = ok && backup_save();

    const wchar_t* const verb_keys[] = { kFolderVerbKey, kFolderVerbBgKey, kDriveVerbKey };
    const std::wstring thispc_menu_verb = thispc + L"\\shell\\LightExplorer";
    if (folder_verb) {
        for (int i = 0; i < 3; ++i) {
            const std::wstring key = verb_keys[i];
            ok = ok && reg_set_string(HKEY_CURRENT_USER, key.c_str(), nullptr, core::kShowInLightExplorerLabel);
            ok = ok && reg_set_string(HKEY_CURRENT_USER, key.c_str(), L"Icon", (quoted + L",0").c_str());
            const std::wstring cmd_key = key + L"\\command";
            const wchar_t* arg = (i == 1) ? L" \"%V\"" : L" \"%1\"";
            ok = ok && reg_set_string(HKEY_CURRENT_USER, cmd_key.c_str(), nullptr, (quoted + arg).c_str());
        }
        ok = ok && reg_set_string(HKEY_CURRENT_USER, thispc_menu_verb.c_str(), nullptr,
                                  core::kShowInLightExplorerLabel);
        ok = ok && reg_set_string(HKEY_CURRENT_USER, thispc_menu_verb.c_str(), L"Icon",
                                  (quoted + L",0").c_str());
        ok = ok && reg_set_string(HKEY_CURRENT_USER, (thispc_menu_verb + L"\\command").c_str(), nullptr,
                                  (quoted + L" \"shell:MyComputerFolder\"").c_str());
    } else {
        for (int i = 0; i < 3; ++i) {
            if (RegDeleteTreeW(HKEY_CURRENT_USER, verb_keys[i]) != ERROR_SUCCESS &&
                reg_key_exists(HKEY_CURRENT_USER, verb_keys[i]))
                ok = false;
        }
        if (RegDeleteTreeW(HKEY_CURRENT_USER, thispc_menu_verb.c_str()) != ERROR_SUCCESS &&
            reg_key_exists(HKEY_CURRENT_USER, thispc_menu_verb.c_str()))
            ok = false;
    }

    if (default_manager) {
        ok = ok && reg_set_string(HKEY_CURRENT_USER, kClassesDirShellKey, nullptr, kDefaultManagerVerb);
        ok = ok && reg_set_string(HKEY_CURRENT_USER, dir_def_verb.c_str(), nullptr, L"Open");
        ok = ok && reg_set_string(HKEY_CURRENT_USER, dir_def_verb.c_str(), L"Icon",
                                  (quoted + L",0").c_str());
        ok = ok && reg_set_string(HKEY_CURRENT_USER, dir_def_cmd.c_str(), nullptr, open_cmd.c_str());
        ok = ok && reg_set_string(HKEY_CURRENT_USER, kClassesDriveShellKey, nullptr, kDefaultManagerVerb);
        ok = ok && reg_set_string(HKEY_CURRENT_USER, drive_def_verb.c_str(), nullptr, L"Open");
        ok = ok && reg_set_string(HKEY_CURRENT_USER, drive_def_verb.c_str(), L"Icon",
                                  (quoted + L",0").c_str());
        ok = ok && reg_set_string(HKEY_CURRENT_USER, drive_def_cmd.c_str(), nullptr, open_cmd.c_str());
        // Remove the v0.1.x `open` command shadowing hack once our default verb is selected, but
        // only when the saved original values were absent (never disturb a user override).
        if (ok && backup_absent(L"dir_open_cmd") && backup_absent(L"dir_open_de")) {
            const std::wstring v = reg_get_string(HKEY_CURRENT_USER, dir_cmd.c_str(), nullptr);
            if (v.find(L"LightExplorer") != std::wstring::npos)
                RegDeleteTreeW(HKEY_CURRENT_USER, dir_open.c_str());
        }
        if (ok && backup_absent(L"drive_open_cmd") && backup_absent(L"drive_open_de")) {
            const std::wstring v = reg_get_string(HKEY_CURRENT_USER, drive_cmd.c_str(), nullptr);
            if (v.find(L"LightExplorer") != std::wstring::npos)
                RegDeleteTreeW(HKEY_CURRENT_USER, drive_open.c_str());
        }
        ok = ok && reg_set_string(HKEY_CURRENT_USER, wine_cmd.c_str(), nullptr, quoted.c_str());
        ok = ok && reg_set_string(HKEY_CURRENT_USER, wine_cmd.c_str(), L"DelegateExecute", L"");
        ok = ok && reg_set_string(HKEY_CURRENT_USER, thispc_shell.c_str(), nullptr, L"open");
        ok = ok && reg_set_string(HKEY_CURRENT_USER, thispc_cmd_key.c_str(), nullptr, thispc_cmd.c_str());
        ok = ok && reg_set_string(HKEY_CURRENT_USER, thispc_cmd_key.c_str(), L"DelegateExecute", L"");
        ok = ok && reg_set_string(HKEY_CURRENT_USER, user_shell.c_str(), nullptr, L"open");
        ok = ok && reg_set_string(HKEY_CURRENT_USER, user_cmd_key.c_str(), nullptr, user_cmd.c_str());
        ok = ok && reg_set_string(HKEY_CURRENT_USER, user_cmd_key.c_str(), L"DelegateExecute", L"");
        ok = ok && reg_set_string(HKEY_CURRENT_USER, kAppPathsExplorerKey, nullptr, quoted.c_str());
        if (!exe_dir.empty())
            ok = ok && reg_set_string(HKEY_CURRENT_USER, kAppPathsExplorerKey, L"Path", exe_dir.c_str());
        // IFileDialog hook: intercepts CoCreateInstance for Open/Save dialogs in every app,
        // replacing the compact Windows picker with LightExplorer in picker mode.
        // Registered per-user (HKCU) — overrides the system HKLM registration.
        if (!exe_dir.empty()) {
            const std::wstring fdlg_dll =
                newest_hook_file(exe_dir, L"LightExplorerFileHook*.dll", L"LightExplorerFileHook.dll");
            // CLSID_FileOpenDialog = {DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7}
            const std::wstring open_clsid =
                L"Software\\Classes\\CLSID\\{DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7}";
            // CLSID_FileSaveDialog = {C0B4E2F3-BA21-4773-8DBA-335EC946EB8B}
            const std::wstring save_clsid =
                L"Software\\Classes\\CLSID\\{C0B4E2F3-BA21-4773-8DBA-335EC946EB8B}";
            for (const auto& ck : { open_clsid, save_clsid }) {
                const std::wstring ip = ck + L"\\InprocServer32";
                reg_set_string(HKEY_CURRENT_USER, ip.c_str(), nullptr, fdlg_dll.c_str());
                reg_set_string(HKEY_CURRENT_USER, ip.c_str(), L"ThreadingModel", L"Apartment");
            }
        }
    } else {
        ok = ok && backup_restore();
        remove_ours_verb(dir_def_verb.c_str());
        remove_ours_verb(drive_def_verb.c_str());
        // Remove IFileDialog hooks
        RegDeleteTreeW(HKEY_CURRENT_USER,
            L"Software\\Classes\\CLSID\\{DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7}");
        RegDeleteTreeW(HKEY_CURRENT_USER,
            L"Software\\Classes\\CLSID\\{C0B4E2F3-BA21-4773-8DBA-335EC946EB8B}");
        // Default manager OFF: disable file-dialog/comdlg hooks; the desktop/Explorer menu
        // hook may still be needed when the unified context entry toggle is ON.
        delete_value(L"Software\\LightExplorer", L"HooksEnabled");
    }

    // Unified Explorer-context entry toggle (folder verbs + registry mirror for the hook DLL).
    ok = ok && reg_set_dword(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"ShowInExplorerEntry",
                             folder_verb ? 1 : 0);
    // The hidden hook host is needed for the desktop/Explorer modern menu when the context
    // entry toggle is ON, or for the default file manager hooks when default_manager is ON.
    const bool hook_needed = default_manager || folder_verb;
    if (hook_needed)
        ok = ok && reg_set_dword(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"DesktopMenuEnabled", 1);
    else
        delete_value(L"Software\\LightExplorer", L"DesktopMenuEnabled");
    if (hook_needed && !exe_dir.empty()) {
        const std::wstring host_exe =
            newest_hook_file(exe_dir, L"LightExplorerHookHost*.exe", L"LightExplorerHookHost.exe");
        const std::wstring host_cmd = L"\"" + host_exe + L"\"";
        if (GetFileAttributesW(host_exe.c_str()) != INVALID_FILE_ATTRIBUTES) {
            ok = ok && reg_set_string(HKEY_CURRENT_USER,
                                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                                      L"LightExplorerHookHost", host_cmd.c_str());
            stop_hook_host();
            // Started after explorer restarts below so the warmed shell cache points at
            // the fresh explorer instance and the first right-click is immediately fast.
            pending_host_exe = host_exe;
            pending_host_cmd = host_cmd;
        }
    } else {
        delete_value(L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"LightExplorerHookHost");
        if (!default_manager)
            stop_hook_host();
    }
    if (default_manager)
        ok = ok && reg_set_dword(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"HooksEnabled", 1);
    cleanup_old_layout();
    if (ok && default_manager && !shell_default_manager())
        ok = false;
    if (!ok) {
        if (default_manager)
            backup_restore();
        r.error = L"Could not update the Explorer integration.";
        return r;
    }
    if (default_manager) {
        // Win11 26H2 caches the taskbar Explorer icon target per session; clear it so the next
        // click goes through the registry folder handler like Win+E already does.
        DWORD session = 0;
        if (ProcessIdToSessionId(GetCurrentProcessId(), &session)) {
            const std::wstring direct =
                L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SessionInfo\\" +
                std::to_wstring(session) + L"\\DirectLaunchHandlers";
            HKEY key = nullptr;
            if (RegOpenKeyExW(HKEY_CURRENT_USER, direct.c_str(), 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
                RegDeleteValueW(key, L"microsoft.windows.explorer");
                RegCloseKey(key);
            }
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    if (default_manager || hooks_were_on)
        restart_explorer_shell();
    if (!pending_host_exe.empty()) {
        Sleep(250);
        start_hook_host(pending_host_exe, pending_host_cmd);
    }
    r.ok = true;
    return r;
}

core::OpResult Win32Platform::set_taskbar_integration(bool enable)
{
    core::OpResult r;
    if (dev_) {
        r.error = L"Blocked in DEV sandbox.";
        return r;
    }
    if (enable) {
        const platform::TaskbarPinResult pin = platform::apply_explorer_taskbar_pin(exe_path());
        if (!pin.ok) {
            r.ok = false;
            r.error = pin.message.empty() ? L"Could not update the taskbar shortcut." : pin.message;
            return r;
        }
        r.ok = true;
        r.info = pin.message;
        return r;
    }
    platform::restore_explorer_taskbar_pin(exe_path(), false);
    r.ok = true;
    r.info = L"Restored the Windows Explorer taskbar shortcut.";
    return r;
}

core::Settings Win32Platform::read_settings_disk() const
{
    if (dev_ && !paths_valid_)
        return core::Settings{};
    // Respect Explorer's HideFileExt: 0 shows known extensions ("files.zip"), 1 hides them.
    DWORD hide_ext = 1;
    if (!reg_get_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                       L"HideFileExt", hide_ext))
        hide_ext = 1;
    core::Settings s;
    s.show_extensions = hide_ext == 0;
    auto migrate_context_toggle = [&](bool has_ini_key, bool ini_value) {
        core::ShowInExplorerMigration m;
        m.has_ini_key = has_ini_key;
        m.ini_value = ini_value;
        DWORD mirror = 0;
        if (reg_get_dword(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"ShowInExplorerEntry", mirror)) {
            m.has_registry_value = true;
            m.registry_value = mirror != 0;
        }
        m.legacy_folder_verbs_registered = reg_key_exists(HKEY_CURRENT_USER, kFolderVerbKey) ||
                                           reg_key_exists(HKEY_CURRENT_USER, kFolderVerbBgKey) ||
                                           reg_key_exists(HKEY_CURRENT_USER, kDriveVerbKey);
        return core::resolve_show_in_explorer_entry(m);
    };
    const std::wstring text = read_utf8_file(settings_path(), 256 * 1024);
    if (text.empty()) {
        s.show_in_explorer_entry = migrate_context_toggle(false, s.show_in_explorer_entry);
        return s;
    }
    const bool has_ext_key = text.find(L"show_extensions=") != std::wstring::npos;
    const bool has_ctx_key = text.find(L"show_in_explorer_entry=") != std::wstring::npos;
    s = core::settings_parse(text);
    if (!has_ext_key)
        s.show_extensions = hide_ext == 0;
    if (!has_ctx_key)
        s.show_in_explorer_entry = migrate_context_toggle(false, s.show_in_explorer_entry);
    return s;
}

core::Settings Win32Platform::load_settings()
{
    core::Settings s = read_settings_disk();
    settings_baseline_ = s;
    settings_baseline_valid_ = true;
    DIAG_INFO("settings", "load", L"path=\"%ls\" dev=%d theme=%d tabs=%zu view=%d",
              settings_path().c_str(), dev_ ? 1 : 0, s.theme_mode, s.tabs.size(), s.view_mode);
    return s;
}

void Win32Platform::save_settings(const core::Settings& settings)
{
    if (dev_ && !paths_valid_)
        return;
    // Serialize every writer across windows (primary and secondary) with a named mutex, then
    // read-modify-write: shared preferences changed by this window win, untouched shared keys
    // come from disk (preserving changes made by other windows), and session fields stay with
    // the primary window (secondary windows keep the primary placement/tabs from disk).
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\LightExplorerSettingsWrite");
    if (mutex)
        WaitForSingleObject(mutex, INFINITE);
    const core::Settings disk = read_settings_disk();
    const core::Settings out = core::merge_settings_on_save(
        settings, disk, settings_baseline_, secondary_instance_, settings_baseline_valid_);
    const bool ok = write_text_atomic(settings_path(), core::settings_serialize(out));
    if (ok) {
        settings_baseline_ = out;
        settings_baseline_valid_ = true;
        // Mirror the context-menu entry toggle for the Explorer hook DLL (not in DEV).
        if (!dev_)
            reg_set_dword(HKEY_CURRENT_USER, L"Software\\LightExplorer", L"ShowInExplorerEntry",
                          out.show_in_explorer_entry ? 1 : 0);
    }
    if (ok)
        DIAG_INFO("settings", "save", L"path=\"%ls\" dev=%d theme=%d tabs=%zu view=%d",
                  settings_path().c_str(), dev_ ? 1 : 0, out.theme_mode, out.tabs.size(), out.view_mode);
    else
        DIAG_WARN("settings", "save_failed", L"path=\"%ls\" dev=%d dev_blocked=%d",
                  settings_path().c_str(), dev_ ? 1 : 0, (dev_ && !paths_valid_) ? 1 : 0);
    if (mutex) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
    }
}

void Win32Platform::open_url(const std::wstring& url)
{
    if (dev_)
        return;  // DEV sandbox: never launch external links/shell state
    if (url.rfind(L"https://", 0) != 0 && url.rfind(L"http://", 0) != 0)
        return;
    ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

bool Win32Platform::app_shortcut_present(bool desktop) const
{
    const std::wstring path = app_shortcut_path(desktop);
    return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

core::OpResult Win32Platform::set_app_shortcut(bool desktop, bool enable)
{
    core::OpResult r;
    if (dev_) {
        r.error = L"Shortcut changes are blocked in the DEV sandbox.";
        return r;
    }
    const std::wstring target = exe_path();
    const bool explicit_aumid = use_explicit_taskbar_aumid();
    const wchar_t* aumid = explicit_aumid ? core::app_identity(false).aumid : nullptr;
    if (desktop) {
        const std::wstring path = app_shortcut_path(true);
        if (path.empty()) {
            r.error = L"Could not locate the Desktop folder.";
            return r;
        }
        if (enable) {
            if (!write_shell_link_file(path, target, L"", L"LightExplorer", aumid)) {
                r.error = L"Could not create the Desktop shortcut.";
                return r;
            }
        } else if (!DeleteFileW(path.c_str())) {
            const DWORD err = GetLastError();
            if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
                r.error = L"Could not remove the Desktop shortcut.";
                return r;
            }
        }
        r.ok = true;
        r.path = path;
        return r;
    }
    const std::wstring dir = shell_known_folder(FOLDERID_Programs);
    size_t count = 0;
    const core::ExplorerShortcutSpec* specs = core::explorer_start_menu_shortcuts(count);
    if (dir.empty() || count == 0 || !specs) {
        r.error = L"Could not locate the Start Menu folder.";
        return r;
    }
    if (enable && !CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        r.error = L"Could not locate the Start Menu folder.";
        return r;
    }
    for (size_t i = 0; i < count; ++i) {
        const std::wstring path = core::join_path(dir, specs[i].file_name);
        if (enable) {
            if (!write_shell_link_file(path, target, specs[i].args, specs[i].description, aumid)) {
                r.error = L"Could not create all Start Menu shortcuts.";
                return r;
            }
        } else if (!DeleteFileW(path.c_str())) {
            const DWORD err = GetLastError();
            if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
                r.error = L"Could not remove all Start Menu shortcuts.";
                return r;
            }
        }
    }
    r.ok = true;
    r.path = core::join_path(dir, specs[0].file_name);
    return r;
}

// ---- Explicit in-app updates (GitHub Releases; blocked in DEV) ----

void Win32Platform::check_for_updates(std::function<void(core::UpdateCheckResult)> done)
{
    if (dev_) {
        core::UpdateCheckResult r;
        r.current_version = LIGHTEXPLORER_VERSION_WIDE;
        r.error = L"Updates are disabled in DEV mode.";
        if (done)
            done(r);
        return;
    }
    auto shared = shared_;
    auto info = std::make_shared<UpdateDownloadInfo>();
    update_info_ = info;
    const std::wstring current = LIGHTEXPLORER_VERSION_WIDE;
    std::thread([shared, info, current, done]() {
        core::UpdateCheckResult r;
        UpdateDownloadInfo detail;
        const bool ok = update_check_latest(current, r, &detail);
        if (ok)
            *info = detail;
        if (shared && shared->dispatch) {
            shared->dispatch([done, r]() {
                if (done)
                    done(r);
            });
        }
    }).detach();
}

void Win32Platform::download_update(std::function<void(int)> progress,
                                    std::function<void(core::UpdateDownloadResult)> done)
{
    if (dev_) {
        core::UpdateDownloadResult r;
        r.error = L"Updates are disabled in DEV mode.";
        if (done)
            done(r);
        return;
    }
    auto info = update_info_;
    if (!info || info->asset_url.empty()) {
        core::UpdateDownloadResult r;
        r.error = L"No update is available to download.";
        if (done)
            done(r);
        return;
    }
    auto shared = shared_;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    download_cancel_ = cancel;
    auto path = std::make_shared<std::wstring>();
    downloaded_update_ = path;
    const UpdateDownloadInfo copy = *info;
    std::thread([shared, copy, cancel, path, progress, done]() {
        core::UpdateDownloadResult r;
        std::wstring out_path;
        std::wstring error;
        bool cancelled = false;
        auto report_progress = [shared, progress](int pct) {
            if (shared && shared->dispatch) {
                shared->dispatch([progress, pct]() {
                    if (progress)
                        progress(pct);
                });
            }
        };
        const bool ok = update_download_verified(copy, report_progress, cancel, out_path, cancelled, error);
        if (ok)
            *path = out_path;
        r.ok = ok;
        r.cancelled = cancelled;
        r.error = error;
        if (shared && shared->dispatch) {
            shared->dispatch([done, r]() {
                if (done)
                    done(r);
            });
        }
    }).detach();
}

void Win32Platform::cancel_update_download()
{
    auto cancel = download_cancel_;
    if (cancel)
        cancel->store(true);
}

void Win32Platform::install_update(std::function<void(core::UpdateInstallResult)> done)
{
    if (dev_) {
        core::UpdateInstallResult r;
        r.error = L"Updates are disabled in DEV mode.";
        if (done)
            done(r);
        return;
    }
    auto path = downloaded_update_;
    auto info = update_info_;
    if (!path || path->empty() || !info) {
        core::UpdateInstallResult r;
        r.error = L"The update has not been downloaded.";
        if (done)
            done(r);
        return;
    }
    auto shared = shared_;
    const std::wstring file = *path;
    const bool is_setup = info->is_setup;
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
    std::thread([shared, file, is_setup, pid, done]() {
        core::UpdateInstallResult r;
        std::wstring error;
        r.ok = update_launch_installer(file, is_setup, pid, error);
        r.error = error;
        if (shared && shared->dispatch) {
            shared->dispatch([done, r]() {
                if (done)
                    done(r);
            });
        }
    }).detach();
}

// ---- LightLink ("explorer") state publishing; never touches disk in DEV ----

bool Win32Platform::lightlink_publish_state(
    const std::vector<std::pair<std::string, std::string>>& fields)
{
    if (dev_)
        return false;
    if (!lightlink_init(kLinkKeyExplorer))
        return false;
    LightLinkState st;
    lightlink_state_clear(&st);
    for (const auto& kv : fields)
        lightlink_state_set(&st, kv.first.c_str(), kv.second.c_str());
    return lightlink_publish(kLinkKeyExplorer, &st) != 0;
}

std::vector<std::string> Win32Platform::lightlink_poll_commands()
{
    std::vector<std::string> out;
    if (dev_)
        return out;
    struct Collector {
        std::vector<std::string>* out;
    } collector{ &out };
    ::lightlink_poll_commands(kLinkKeyExplorer,
                              [](const char* cmd, const char*, void* user) {
                                  if (cmd && user)
                                      static_cast<Collector*>(user)->out->push_back(cmd);
                              },
                              &collector);
    return out;
}

void Win32Platform::lightlink_clear_state()
{
    if (dev_)
        return;
    char local[MAX_PATH] = "";
    const DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", local, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return;
    const std::string path = std::string(local) + "\\LightSuite\\link\\state\\explorer.state";
    DeleteFileA(path.c_str());
}

}  // namespace platform
