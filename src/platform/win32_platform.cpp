#include "win32_platform.h"

#include <algorithm>
#include <cstring>
#include <cwchar>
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
#include <wincodec.h>
#include <gdiplus.h>

#include "app_version.h"
#include "lightlink.h"
#include "search_index.h"
#include "shell_image.h"
#include "update.h"

namespace platform {

namespace {
constexpr const char* kLinkKeyExplorer = "explorer";
}

struct Win32Platform::Shared {
    Dispatch dispatch;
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
    const std::wstring temp = path + L".tmp";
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
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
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
        if (FAILED(factory->CreateBitmapScaler(&scaler)) || !scaler)
            break;
        if (FAILED(scaler->Initialize(frame, tw, th, WICBitmapInterpolationModeFant)))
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
        result.bgra.resize(static_cast<size_t>(tw) * static_cast<size_t>(th));
        memcpy(result.bgra.data(), bytes.data(), size);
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
        core::IconImage shell_thumb;
        if (platform::shell_image::shell_thumbnail_from_path(path, px, shell_thumb,
                                                             cancel ? &cancel->cancelled : nullptr) &&
            shell_thumb.w > 0 && shell_thumb.h > 0 && !shell_thumb.bgra.empty()) {
            result.w = shell_thumb.w;
            result.h = shell_thumb.h;
            result.bgra = std::move(shell_thumb.bgra);
            result.ok = true;
            ok = true;
        } else if (core::is_image_file(core::file_name(path))) {
            ok = decode_thumbnail_wic(path, px, cancel, result);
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

bool reg_delete_default(HKEY root, const wchar_t* subkey)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return true;
    const LONG r = RegDeleteValueW(key, nullptr);
    RegCloseKey(key);
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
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
const wchar_t* kClassesFolderShellKey = L"Software\\Classes\\Folder\\shell";
const wchar_t* kThisPcClsidKey =
    L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
const wchar_t* kUserFilesClsidKey =
    L"Software\\Classes\\CLSID\\{59031a47-3f72-44a7-89c5-5595fe6b30ee}";
const wchar_t* kIntegrationBackupKey = L"Software\\LightExplorer\\IntegrationBackup";
const wchar_t* kAppPathsExplorerKey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\explorer.exe";
const wchar_t* kWinEHomeClsidKey =
    L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}";
const wchar_t* kExplorerOpenDelegate = L"{11dbb47c-a525-400b-9e80-a54615a090c0}";

}  // namespace

Win32Platform::Win32Platform(bool dev, Dispatch dispatch)
    : dev_(dev), id_(core::app_identity(dev))
{
    shared_ = std::make_shared<Shared>();
    shared_->dispatch = std::move(dispatch);
    search_ = std::make_shared<SearchEngine>(shared_->dispatch);
    local_app_ = shell_known_folder(FOLDERID_LocalAppData);
    if (local_app_.empty()) {
        wchar_t buf[MAX_PATH * 2]{};
        const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
        if (n > 0 && n < std::size(buf))
            local_app_ = std::wstring(buf, n);
    }
    data_dir_ = core::join_path(local_app_, id_.data_leaf);
    home_ = shell_known_folder(FOLDERID_Profile);
    if (home_.empty()) {
        wchar_t buf[MAX_PATH * 2]{};
        const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", buf, static_cast<DWORD>(std::size(buf)));
        if (n > 0 && n < std::size(buf))
            home_ = std::wstring(buf, n);
    }
    static const KNOWNFOLDERID* const kIds[] = { &FOLDERID_Desktop, &FOLDERID_Downloads,
                                                  &FOLDERID_Documents, &FOLDERID_Pictures,
                                                  &FOLDERID_Music, &FOLDERID_Videos };
    static const wchar_t* const kFallback[] = { L"Desktop", L"Downloads", L"Documents",
                                                 L"Pictures", L"Music", L"Videos" };
    for (int i = 0; i < static_cast<int>(core::KnownFolder::Count); ++i) {
        known_[i] = shell_known_folder(*kIds[i]);
        if (known_[i].empty())
            known_[i] = core::join_path(home_, kFallback[i]);
    }
    paths_valid_ = !dev_ || core::dev_data_dir_is_isolated(data_dir_, local_app_);
}

std::wstring Win32Platform::known_folder(core::KnownFolder folder) const
{
    const int i = static_cast<int>(folder);
    if (i < 0 || i >= static_cast<int>(core::KnownFolder::Count))
        return home_;
    return known_[i];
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
    auto shared = shared_;
    std::thread([token, shared, generation, path, show_hidden, done = std::move(done)]() {
        auto done_fn = std::make_shared<std::function<void(core::EnumResult)>>(std::move(done));
        auto post = [shared, done_fn](core::EnumResult result) {
            auto deliver = [done_fn, result = std::move(result)]() mutable {
                if (done_fn && *done_fn)
                    (*done_fn)(std::move(result));
            };
            if (shared && shared->dispatch)
                shared->dispatch(std::move(deliver));
        };
        auto progress = [&](std::vector<core::FileEntry> batch) {
            if (token->cancelled.load())
                return;
            core::EnumResult partial;
            partial.generation = generation;
            partial.path = path;
            partial.entries = std::move(batch);
            partial.partial = true;
            post(std::move(partial));
        };
        core::EnumResult result;
        result.generation = generation;
        result.path = path;
        result.entries = enumerate_impl(path, show_hidden, token.get(), result.error, result.cancelled, progress);
        if (token->cancelled.load())
            result.cancelled = true;
        post(std::move(result));
    }).detach();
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
}

void Win32Platform::request_drives(std::function<void(std::vector<core::DriveInfo>)> done)
{
    auto shared = shared_;
    std::thread([shared, done = std::move(done)]() {
        std::vector<core::DriveInfo> drives = list_drives_impl();
        auto deliver = [done = std::move(done), drives = std::move(drives)]() mutable {
            if (done)
                done(std::move(drives));
        };
        if (shared && shared->dispatch)
            shared->dispatch(std::move(deliver));
    }).detach();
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
    std::thread([token, shared, path, px, cache_dir, done = std::move(done)]() {
        core::ThumbResult result;
        const std::wstring cache_file = thumb_cache_file(cache_dir, path, px);
        bool cache_hit = false;
        if (!cache_file.empty() && !token->cancelled.load())
            cache_hit = read_thumb_cache(cache_file, px, result);
        if (!cache_hit) {
            decode_thumbnail(path, px, token.get(), result);
            if (result.ok && !token->cancelled.load())
                write_thumb_cache(cache_file, px, result);
        }
        if (token->cancelled.load())
            result.cancelled = true;
        auto deliver = [done = std::move(done), result = std::move(result)]() mutable {
            if (done)
                done(std::move(result));
        };
        if (shared && shared->dispatch)
            shared->dispatch(std::move(deliver));
    }).detach();
    return token;
}

void Win32Platform::cancel_thumb(const std::shared_ptr<core::CancelToken>& token)
{
    if (token)
        token->cancelled.store(true);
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
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (OpenClipboard(nullptr)) {
            opened = true;
            break;
        }
        Sleep(8);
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

void Win32Platform::open_path(const std::wstring& path)
{
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = path.c_str();
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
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

void Win32Platform::show_in_explorer(const std::wstring& path)
{
    // Launch the real Windows Explorer by absolute path with CreateProcessW so neither App Paths
    // nor our HKCU folder/drive defaults can loop back into LightExplorer.
    std::wstring params;
    if (core::is_this_pc(path) || path.empty())
        params = L"shell:MyComputerFolder";
    else if (core::is_drive_root(path) || dir_exists(path))
        params = L"\"" + core::normalize_path_lexical(path) + L"\"";
    else
        params = L"/select,\"" + core::normalize_path_lexical(path) + L"\"";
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
    const std::wstring params = L"--new-window --path \"" + core::normalize_path_lexical(path) + L"\"";
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = exe.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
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
    if (shell_menu3_) {
        static_cast<IContextMenu3*>(shell_menu3_)->Release();
        shell_menu3_ = nullptr;
    }
    if (shell_menu2_) {
        static_cast<IContextMenu2*>(shell_menu2_)->Release();
        shell_menu2_ = nullptr;
    }
    if (shell_menu_) {
        static_cast<IContextMenu*>(shell_menu_)->Release();
        shell_menu_ = nullptr;
    }
}

Win32Platform::~Win32Platform()
{
    if (search_)
        search_->shutdown();
    search_.reset();
    release_shell_menu();
}

bool Win32Platform::enumerate_shell_context_menu(const std::vector<std::wstring>& paths,
                                                  const std::wstring& folder_path,
                                                  std::vector<core::ShellMenuEntry>& out)
{
    out.clear();
    release_shell_menu();
    // DEV never loads third-party shell extensions; the harness uses FakePlatform instead.
    if (dev_ || !owner_)
        return false;
    const HWND hwnd = static_cast<HWND>(owner_);

    struct Pidl {
        PIDLIST_ABSOLUTE p = nullptr;
        ~Pidl()
        {
            if (p)
                CoTaskMemFree(p);
        }
        Pidl() = default;
        Pidl(const Pidl&) = delete;
        Pidl& operator=(const Pidl&) = delete;
    };
    auto parse = [](const std::wstring& path, PIDLIST_ABSOLUTE* pidl) {
        *pidl = nullptr;
        if (path.empty())
            return false;
        SFGAOF attrs = 0;
        return SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, pidl, 0, &attrs)) && *pidl;
    };

    // COM STA on the UI thread; every interface is released on all paths, and enumeration is
    // bounded (item/depth caps) so a misbehaving shell extension cannot hang the popup build.
    IContextMenu* menu = nullptr;
    if (paths.empty()) {
        if (folder_path.empty())
            return false;
        // The folder background menu is the folder view's IContextMenu: GetUIObjectOf with zero
        // items fails for filesystem folders, CreateViewObject is the documented shell path.
        // This PC is a virtual namespace root ("::thispc" in the app) parsed via its CLSID.
        std::wstring parse_path = folder_path;
        if (core::is_this_pc(parse_path))
            parse_path = L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
        Pidl folder;
        if (!parse(parse_path, &folder.p))
            return false;
        IShellFolder* sf = nullptr;
        if (FAILED(SHBindToObject(nullptr, folder.p, nullptr, IID_IShellFolder,
                                  reinterpret_cast<void**>(&sf))) ||
            !sf)
            return false;
        HRESULT hr = sf->CreateViewObject(hwnd, IID_IContextMenu, reinterpret_cast<void**>(&menu));
        if (FAILED(hr) || !menu) {
            menu = nullptr;
            hr = sf->GetUIObjectOf(hwnd, 0, nullptr, IID_IContextMenu, nullptr,
                                   reinterpret_cast<void**>(&menu));
        }
        sf->Release();
        if (FAILED(hr) || !menu)
            return false;
    } else {
        std::vector<std::unique_ptr<Pidl>> abs;
        for (const auto& path : paths) {
            auto pidl = std::make_unique<Pidl>();
            if (!parse(path, &pidl->p))
                break;
            abs.push_back(std::move(pidl));
        }
        if (abs.empty())
            return false;
        bool same_parent = true;
        for (size_t i = 1; i < abs.size(); ++i) {
            if (!core::iequals(core::parent_path(paths[i]), core::parent_path(paths[0]))) {
                same_parent = false;
                break;
            }
        }
        if (!same_parent)
            abs.resize(1);
        IShellFolder* parent = nullptr;
        PCUITEMID_CHILD first = nullptr;
        if (FAILED(SHBindToParent(abs[0]->p, IID_IShellFolder, reinterpret_cast<void**>(&parent),
                                  &first)) ||
            !parent)
            return false;
        std::vector<PCUITEMID_CHILD> children;
        children.reserve(abs.size());
        for (const auto& a : abs) {
            if (PCUITEMID_CHILD child = ILFindLastID(reinterpret_cast<PCUIDLIST_RELATIVE>(a->p)))
                children.push_back(child);
        }
        HRESULT hr = E_FAIL;
        if (!children.empty())
            hr = parent->GetUIObjectOf(hwnd, static_cast<UINT>(children.size()), children.data(),
                                       IID_IContextMenu, nullptr, reinterpret_cast<void**>(&menu));
        parent->Release();
        if (FAILED(hr) || !menu)
            return false;
    }

    HMENU popup = CreatePopupMenu();
    if (!popup) {
        menu->Release();
        return false;
    }
    const UINT id_first = 1;
    const UINT id_last = 0x7FFF;
    bool ok = false;
    IContextMenu2* menu2 = nullptr;
    IContextMenu3* menu3 = nullptr;
    if (SUCCEEDED(menu->QueryInterface(IID_IContextMenu3, reinterpret_cast<void**>(&menu3))) && menu3) {
        menu2 = nullptr;
    } else {
        menu3 = nullptr;
        if (SUCCEEDED(menu->QueryInterface(IID_IContextMenu2, reinterpret_cast<void**>(&menu2))) && menu2)
            menu3 = nullptr;
    }
    // Shell extensions (notably the "New" and "Give access to" submenus) populate their items
    // and owner-drawn entries in response to IContextMenu2/3 HandleMenuMsg(WM_INITMENUPOPUP).
    auto init_popup = [&](HMENU hm, int pos) {
        const WPARAM wp = reinterpret_cast<WPARAM>(hm);
        const LPARAM lp = MAKELPARAM(pos, FALSE);
        if (menu3)
            menu3->HandleMenuMsg2(WM_INITMENUPOPUP, wp, lp, nullptr);
        else if (menu2)
            menu2->HandleMenuMsg(WM_INITMENUPOPUP, wp, lp);
    };
    if (SUCCEEDED(menu->QueryContextMenu(popup, 0, id_first, id_last, CMF_NORMAL | CMF_EXPLORE))) {
        init_popup(popup, 0);
        auto convert_icon = [](HBITMAP hbmp, core::ShellMenuEntry& entry) {
            if (!hbmp || reinterpret_cast<ULONG_PTR>(hbmp) <= 0xFFFF)
                return;
            BITMAP bm{};
            if (!GetObjectW(hbmp, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
                bm.bmWidth > 256 || bm.bmHeight > 256)
                return;
            const int w = bm.bmWidth;
            const int h = bm.bmHeight;
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = w;
            bi.bmiHeader.biHeight = -h;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            std::vector<uint32_t> pixels(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
            HDC dc = CreateCompatibleDC(nullptr);
            if (!dc)
                return;
            const int lines = GetDIBits(dc, hbmp, 0, static_cast<UINT>(h), pixels.data(), &bi, DIB_RGB_COLORS);
            DeleteDC(dc);
            if (lines <= 0)
                return;
            bool any_alpha = false;
            for (uint32_t px : pixels)
                if ((px >> 24) != 0) {
                    any_alpha = true;
                    break;
                }
            for (uint32_t& px : pixels) {
                const uint32_t a = any_alpha ? (px >> 24) : 255u;
                const uint32_t r = (px >> 16) & 0xFF;
                const uint32_t g = (px >> 8) & 0xFF;
                const uint32_t b = px & 0xFF;
                if (a == 255u) {
                    px = 0xFF000000u | (r << 16) | (g << 8) | b;
                } else {
                    const uint32_t pr = (r * a + 127) / 255;
                    const uint32_t pg = (g * a + 127) / 255;
                    const uint32_t pb = (b * a + 127) / 255;
                    px = (a << 24) | (pr << 16) | (pg << 8) | pb;
                }
            }
            entry.icon_w = w;
            entry.icon_h = h;
            entry.icon_bgra = std::move(pixels);
        };
        int budget = 200;
        auto walk = [&](auto&& self, HMENU hm, int depth, std::vector<core::ShellMenuEntry>& dst) -> void {
            if (!hm || budget <= 0)
                return;
            int count = GetMenuItemCount(hm);
            if (count < 0)
                return;
            if (count > 200)
                count = 200;
            for (int i = 0; i < count && budget > 0; ++i) {
                MENUITEMINFOW mii{};
                mii.cbSize = sizeof(mii);
                mii.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU | MIIM_BITMAP;
                if (!GetMenuItemInfoW(hm, static_cast<UINT>(i), TRUE, &mii))
                    continue;
                core::ShellMenuEntry entry;
                if (mii.fType & MFT_SEPARATOR) {
                    entry.separator = true;
                    dst.push_back(std::move(entry));
                    --budget;
                    continue;
                }
                std::wstring text;
                const int len = GetMenuStringW(hm, static_cast<UINT>(i), nullptr, 0, MF_BYPOSITION);
                if (len > 0) {
                    text.assign(static_cast<size_t>(len) + 1, L'\0');
                    const int got = GetMenuStringW(hm, static_cast<UINT>(i), text.data(), len + 1, MF_BYPOSITION);
                    text.resize(got > 0 ? static_cast<size_t>(got) : 0);
                }
                const size_t tab = text.find(L'\t');
                if (tab != std::wstring::npos) {
                    entry.shortcut = core::trim(text.substr(tab + 1));
                    text.resize(tab);
                }
                std::wstring clean;
                for (size_t c = 0; c < text.size(); ++c) {
                    if (text[c] == L'&') {
                        if (c + 1 < text.size() && text[c + 1] == L'&') {
                            clean.push_back(L'&');
                            ++c;
                        }
                        continue;
                    }
                    clean.push_back(text[c]);
                }
                entry.label = core::trim(clean);
                if (entry.label.empty() && !mii.hSubMenu)
                    continue;
                entry.enabled = (mii.fState & (MF_GRAYED | MF_DISABLED)) == 0;
                entry.checked = (mii.fState & MF_CHECKED) != 0;
                entry.radio = (mii.fType & MFT_RADIOCHECK) != 0;
                if (mii.wID >= id_first && mii.wID <= id_last)
                    entry.command_id = static_cast<uint32_t>(mii.wID - id_first);
                convert_icon(mii.hbmpItem, entry);
                if (mii.hSubMenu) {
                    // Let shell extensions populate the submenu before reading its children.
                    init_popup(mii.hSubMenu, i);
                    if (depth < 2)
                        self(self, mii.hSubMenu, depth + 1, entry.submenu);
                }
                dst.push_back(std::move(entry));
                --budget;
            }
        };
        walk(walk, popup, 0, out);
        bool has_item = false;
        for (const auto& e : out) {
            if (!e.separator) {
                has_item = true;
                break;
            }
        }
        ok = has_item;
    }
    DestroyMenu(popup);
    if (ok) {
        shell_menu_ = menu;
        shell_menu2_ = menu2;
        shell_menu3_ = menu3;
    } else {
        out.clear();
        menu->Release();
        if (menu2)
            menu2->Release();
        if (menu3)
            menu3->Release();
    }
    return ok;
}

bool Win32Platform::invoke_shell_context_menu_command(uint32_t command_id)
{
    if (dev_ || !shell_menu_)
        return false;
    if (shell_menu2_) {
        static_cast<IContextMenu2*>(shell_menu2_)->Release();
        shell_menu2_ = nullptr;
    }
    if (shell_menu3_) {
        static_cast<IContextMenu3*>(shell_menu3_)->Release();
        shell_menu3_ = nullptr;
    }
    auto* menu = static_cast<IContextMenu*>(shell_menu_);
    shell_menu_ = nullptr;
    CMINVOKECOMMANDINFOEX info{};
    info.cbSize = sizeof(info);
    info.fMask = CMIC_MASK_UNICODE;
    info.hwnd = owner_ ? static_cast<HWND>(owner_) : nullptr;
    info.lpVerb = MAKEINTRESOURCEA(command_id);
    info.lpVerbW = MAKEINTRESOURCEW(command_id);
    info.nShow = SW_SHOWNORMAL;
    const HRESULT hr = menu->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&info));
    menu->Release();
    return SUCCEEDED(hr);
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
    };
    for (const auto& target : targets) {
        const std::wstring key(target.key);
        if (!reg_key_exists(HKEY_CURRENT_USER, target.key))
            return false;
        if (reg_get_string(HKEY_CURRENT_USER, target.key, nullptr) != L"Open in LightExplorer")
            return false;
        if (reg_get_string(HKEY_CURRENT_USER, key.c_str(), L"Icon") != icon)
            return false;
        const std::wstring cmd = key + L"\\command";
        if (reg_get_string(HKEY_CURRENT_USER, cmd.c_str(), nullptr) != quoted + target.arg)
            return false;
    }
    return true;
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
    const std::wstring dir_open = std::wstring(kClassesDirShellKey) + L"\\open";
    const std::wstring drive_open = std::wstring(kClassesDriveShellKey) + L"\\open";
    const std::wstring wine_open =
        std::wstring(kWinEHomeClsidKey) + L"\\shell\\opennewwindow";
    const std::wstring thispc = kThisPcClsidKey;
    const std::wstring user = kUserFilesClsidKey;
    const std::wstring thispc_open = thispc + L"\\shell\\open";
    const std::wstring user_open = user + L"\\shell\\open";
    return reg_get_string(HKEY_CURRENT_USER, kClassesDirShellKey, nullptr) == L"open" &&
           verb_ok(dir_open, open_cmd) &&
           reg_get_string(HKEY_CURRENT_USER, kClassesDriveShellKey, nullptr) == L"open" &&
           verb_ok(drive_open, open_cmd) &&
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
            if (reg_value_exists(HKEY_CURRENT_USER, t.key.c_str(), t.value))
                enc = L"P:" + reg_get_string(HKEY_CURRENT_USER, t.key.c_str(), t.value);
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
        const wchar_t* const legacy[] = {
            L"Software\\Classes\\Directory\\shell\\LightExplorer.Open",
            L"Software\\Classes\\Drive\\shell\\LightExplorer.Open",
            L"Software\\Classes\\LightExplorer.Open",
        };
        for (const wchar_t* key : legacy)
            if (reg_key_exists(HKEY_CURRENT_USER, key))
                RegDeleteTreeW(HKEY_CURRENT_USER, key);
    };

    bool ok = true;
    if (default_manager)
        ok = ok && backup_save();

    const wchar_t* const verb_keys[] = { kFolderVerbKey, kFolderVerbBgKey, kDriveVerbKey };
    if (folder_verb) {
        for (int i = 0; i < 3; ++i) {
            const std::wstring key = verb_keys[i];
            ok = ok && reg_set_string(HKEY_CURRENT_USER, key.c_str(), nullptr, L"Open in LightExplorer");
            ok = ok && reg_set_string(HKEY_CURRENT_USER, key.c_str(), L"Icon", (quoted + L",0").c_str());
            const std::wstring cmd_key = key + L"\\command";
            const wchar_t* arg = (i == 1) ? L" \"%V\"" : L" \"%1\"";
            ok = ok && reg_set_string(HKEY_CURRENT_USER, cmd_key.c_str(), nullptr, (quoted + arg).c_str());
        }
    } else {
        for (int i = 0; i < 3; ++i) {
            if (RegDeleteTreeW(HKEY_CURRENT_USER, verb_keys[i]) != ERROR_SUCCESS &&
                reg_key_exists(HKEY_CURRENT_USER, verb_keys[i]))
                ok = false;
        }
    }

    if (default_manager) {
        ok = ok && reg_set_string(HKEY_CURRENT_USER, kClassesDirShellKey, nullptr, L"open");
        ok = ok && reg_set_string(HKEY_CURRENT_USER, dir_cmd.c_str(), nullptr, open_cmd.c_str());
        ok = ok && reg_set_string(HKEY_CURRENT_USER, dir_cmd.c_str(), L"DelegateExecute", L"");
        ok = ok && reg_set_string(HKEY_CURRENT_USER, kClassesDriveShellKey, nullptr, L"open");
        ok = ok && reg_set_string(HKEY_CURRENT_USER, drive_cmd.c_str(), nullptr, open_cmd.c_str());
        ok = ok && reg_set_string(HKEY_CURRENT_USER, drive_cmd.c_str(), L"DelegateExecute", L"");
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
    } else {
        ok = ok && backup_restore();
    }
    cleanup_old_layout();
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
    r.ok = true;
    return r;
}

core::Settings Win32Platform::load_settings()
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
    const std::wstring text = read_utf8_file(settings_path(), 256 * 1024);
    if (text.empty())
        return s;
    const bool has_ext_key = text.find(L"show_extensions=") != std::wstring::npos;
    s = core::settings_parse(text);
    if (!has_ext_key)
        s.show_extensions = hide_ext == 0;
    return s;
}

void Win32Platform::save_settings(const core::Settings& settings)
{
    if (dev_ && !paths_valid_)
        return;
    write_text_atomic(settings_path(), core::settings_serialize(settings));
}

void Win32Platform::open_url(const std::wstring& url)
{
    if (url.rfind(L"https://", 0) != 0 && url.rfind(L"http://", 0) != 0)
        return;
    ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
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
