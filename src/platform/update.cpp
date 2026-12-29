#include "platform/update.h"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <cstdlib>
#include <cwchar>
#include <string>
#include <vector>

#include "app_version.h"
#include "core/model.h"
#include "core/update.h"

namespace platform {

namespace {

constexpr DWORD kApiTimeoutMs = 15000;
constexpr size_t kMaxJsonBytes = 512 * 1024;
constexpr wchar_t kUserAgent[] = L"LightExplorer-Updater";

std::wstring win_error_text(DWORD err)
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

bool is_safe_asset_name(const std::wstring& name)
{
    if (name.empty() || name.size() > 200)
        return false;
    if (name == L"." || name == L"..")
        return false;
    for (wchar_t c : name) {
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' || c == L'"' ||
            c == L'<' || c == L'>' || c == L'|' || c < 32)
            return false;
    }
    return true;
}

bool ensure_dir_tree(const std::wstring& path)
{
    if (path.empty())
        return false;
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
        return true;
    const size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 2 && !ensure_dir_tree(path.substr(0, slash)))
        return false;
    return CreateDirectoryW(path.c_str(), nullptr) != FALSE || GetLastError() == ERROR_ALREADY_EXISTS;
}

void delete_file_any(const std::wstring& path)
{
    if (!path.empty())
        DeleteFileW(path.c_str());
}

std::wstring temp_update_dir()
{
    wchar_t tmp[MAX_PATH * 2]{};
    const DWORD n = GetTempPathW(static_cast<DWORD>(std::size(tmp)), tmp);
    std::wstring base = (n > 0 && n < std::size(tmp)) ? std::wstring(tmp, n) : std::wstring();
    while (!base.empty() && (base.back() == L'\\' || base.back() == L'/'))
        base.pop_back();
    return base.empty() ? std::wstring() : base + L"\\LightExplorer-update";
}

std::wstring exe_dir()
{
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring path(buf, n);
    const size_t slash = path.find_last_of(L'\\');
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

bool read_response(HINTERNET request, HANDLE out_file, size_t max_bytes, std::string& text,
                   unsigned long long total_bytes, const std::function<void(int)>& progress,
                   const std::shared_ptr<std::atomic<bool>>& cancel, bool& cancelled,
                   std::wstring& error)
{
    text.clear();
    unsigned long long got_total = 0;
    int last_pct = -1;
    for (;;) {
        if (cancel && cancel->load()) {
            cancelled = true;
            error = L"The update download was cancelled.";
            return false;
        }
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
            error = L"Could not read the update response: " + win_error_text(GetLastError());
            return false;
        }
        if (available == 0)
            break;
        char buf[16384];
        const DWORD to_read = std::min<DWORD>(available, static_cast<DWORD>(sizeof(buf)));
        DWORD read = 0;
        if (!WinHttpReadData(request, buf, to_read, &read)) {
            error = L"Could not read the update response: " + win_error_text(GetLastError());
            return false;
        }
        if (read == 0)
            break;
        if (out_file) {
            DWORD wrote = 0;
            if (!WriteFile(out_file, buf, read, &wrote, nullptr) || wrote != read) {
                error = L"Could not write the update file.";
                return false;
            }
            got_total += read;
            if (progress) {
                const int pct = total_bytes > 0
                                    ? static_cast<int>(std::min<unsigned long long>(100, got_total * 100 / total_bytes))
                                    : -1;
                if (pct != last_pct) {
                    last_pct = pct;
                    progress(pct);
                }
            }
        } else {
            if (text.size() + read > max_bytes) {
                error = L"The update response is too large.";
                return false;
            }
            text.append(buf, read);
        }
    }
    if (out_file && progress)
        progress(100);
    return true;
}

// GET over HTTPS with TLS 1.2/1.3 and no HTTPS->HTTP redirects. DEV blocking is done by the
// caller (Win32Platform), so this layer only performs the explicit update request.
bool http_get_impl(const std::wstring& url, bool to_file, const std::wstring& dest_path,
                   size_t max_bytes, std::string& text, unsigned long long* total_out,
                   const std::function<void(int)>& progress,
                   const std::shared_ptr<std::atomic<bool>>& cancel, bool& cancelled,
                   std::wstring& error)
{
    error.clear();
    cancelled = false;
    text.clear();
    if (total_out)
        *total_out = 0;
    if (url.rfind(L"https://", 0) != 0) {
        error = L"Refusing a non-HTTPS update URL.";
        return false;
    }
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = L"";
    wchar_t path[2048] = L"";
    wchar_t extra[1024] = L"";
    uc.lpszHostName = host;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(host));
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(path));
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = static_cast<DWORD>(std::size(extra));
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc) ||
        uc.nScheme != INTERNET_SCHEME_HTTPS) {
        error = L"Could not parse the update URL.";
        return false;
    }
    std::wstring target = path;
    if (uc.dwExtraInfoLength > 0)
        target += extra;

    HINTERNET session = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) {
        error = L"Could not initialize HTTPS: " + win_error_text(GetLastError());
        return false;
    }
    WinHttpSetTimeouts(session, kApiTimeoutMs, kApiTimeoutMs, kApiTimeoutMs, kApiTimeoutMs);
    HINTERNET connect = WinHttpConnect(session, host, uc.nPort, 0);
    if (!connect) {
        error = L"Could not connect for update: " + win_error_text(GetLastError());
        WinHttpCloseHandle(session);
        return false;
    }
    HINTERNET request = WinHttpOpenRequest(connect, L"GET", target.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           WINHTTP_FLAG_SECURE);
    if (!request) {
        error = L"Could not create the update request: " + win_error_text(GetLastError());
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return false;
    }
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
    protocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
    WinHttpSetOption(request, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));

    const std::wstring headers =
        L"User-Agent: " L"LightExplorer/" LIGHTEXPLORER_VERSION_WIDE L"\r\n"
        L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n";
    bool ok = WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(headers.size()),
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0) != FALSE &&
              WinHttpReceiveResponse(request, nullptr) != FALSE;
    if (!ok) {
        error = L"Could not reach GitHub: " + win_error_text(GetLastError());
    } else {
        DWORD status = 0;
        DWORD status_size = sizeof(status);
        if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                                 WINHTTP_NO_HEADER_INDEX) ||
            status != 200) {
            if (status == 404)
                error = L"The latest release was not found on GitHub (HTTP 404).";
            else if (status == 403)
                error = L"GitHub refused the request (HTTP 403). The API rate limit may be reached; try again later.";
            else
                error = L"The update server returned HTTP " + std::to_wstring(status) + L".";
            ok = false;
        } else if (to_file) {
            unsigned long long total = 0;
            wchar_t len_buf[32] = L"";
            DWORD len_size = sizeof(len_buf);
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                                    len_buf, &len_size, WINHTTP_NO_HEADER_INDEX))
                total = _wcstoui64(len_buf, nullptr, 10);
            if (total_out)
                *total_out = total;
            delete_file_any(dest_path);
            HANDLE file = CreateFileW(dest_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                error = L"Could not create the update file.";
                ok = false;
            } else {
                ok = read_response(request, file, 0, text, total, progress, cancel, cancelled, error);
                CloseHandle(file);
                if (!ok)
                    delete_file_any(dest_path);
            }
        } else {
            ok = read_response(request, nullptr, max_bytes, text, 0, nullptr, cancel, cancelled, error);
        }
    }
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return ok;
}

bool http_get_text(const std::wstring& url, size_t max_bytes, std::wstring& out, std::wstring& error)
{
    std::string bytes;
    bool cancelled = false;
    if (!http_get_impl(url, false, std::wstring(), max_bytes, bytes, nullptr, nullptr, nullptr, cancelled, error))
        return false;
    if (bytes.empty()) {
        out.clear();
        return true;
    }
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
                                      static_cast<int>(bytes.size()), nullptr, 0);
    if (n <= 0) {
        error = L"The update response is not valid UTF-8.";
        return false;
    }
    out.assign(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()),
                        out.data(), n);
    return true;
}

bool file_sha256_hex(const std::wstring& path, std::wstring& out, std::wstring& error)
{
    out.clear();
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    HANDLE file = INVALID_HANDLE_VALUE;
    auto cleanup = [&]() {
        if (hash)
            BCryptDestroyHash(hash);
        if (alg)
            BCryptCloseAlgorithmProvider(alg, 0);
        if (file != INVALID_HANDLE_VALUE)
            CloseHandle(file);
    };
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0 || !alg) {
        error = L"Could not initialize SHA-256.";
        cleanup();
        return false;
    }
    DWORD obj_len = 0, got = 0;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len),
                          &got, 0) != 0) {
        error = L"Could not initialize SHA-256.";
        cleanup();
        return false;
    }
    std::vector<UCHAR> obj(obj_len);
    if (BCryptCreateHash(alg, &hash, obj.data(), obj_len, nullptr, 0, 0) != 0 || !hash) {
        error = L"Could not initialize SHA-256.";
        cleanup();
        return false;
    }
    file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = L"Could not open the downloaded update.";
        cleanup();
        return false;
    }
    UCHAR buf[65536];
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file, buf, sizeof(buf), &read, nullptr)) {
            error = L"Could not read the downloaded update.";
            cleanup();
            return false;
        }
        if (read == 0)
            break;
        if (BCryptHashData(hash, buf, read, 0) != 0) {
            error = L"Could not hash the downloaded update.";
            cleanup();
            return false;
        }
    }
    UCHAR digest[32];
    if (BCryptFinishHash(hash, digest, sizeof(digest), 0) != 0) {
        error = L"Could not finish hashing the update.";
        cleanup();
        return false;
    }
    static const wchar_t kHex[] = L"0123456789abcdef";
    for (UCHAR b : digest) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    cleanup();
    return true;
}

}  // namespace

bool update_check_latest(const std::wstring& current_version, core::UpdateCheckResult& out,
                         UpdateDownloadInfo* detail)
{
    out = core::UpdateCheckResult{};
    out.current_version = current_version;
    if (detail)
        *detail = UpdateDownloadInfo{};
    std::wstring json;
    if (!http_get_text(core::kUpdateApiUrl, kMaxJsonBytes, json, out.error))
        return false;
    const core::UpdateReleaseInfo rel = core::parse_latest_release_json(json);
    if (!rel.valid) {
        out.error = L"Could not read the latest release information from GitHub.";
        return false;
    }
    bool is_setup = false;
    const core::UpdateAsset* asset = core::pick_install_asset(rel, is_setup);
    if (!asset) {
        out.error = L"The latest release has no installer or portable archive asset.";
        return false;
    }
    const core::UpdateAsset* checksum = core::find_checksum_asset(rel, *asset);
    out.latest_version = rel.tag;
    out.release_url = rel.html_url;
    out.asset_name = asset->name;
    out.available = core::compare_versions(rel.tag, current_version) > 0;
    out.ok = true;
    if (detail) {
        detail->asset_url = asset->url;
        detail->checksum_url = checksum ? checksum->url : asset->url + L".sha256";
        detail->asset_name = asset->name;
        detail->is_setup = is_setup;
        detail->release_url = rel.html_url;
    }
    return true;
}

bool update_download_verified(const UpdateDownloadInfo& info, const std::function<void(int)>& progress,
                              const std::shared_ptr<std::atomic<bool>>& cancel, std::wstring& out_path,
                              bool& cancelled, std::wstring& error)
{
    error.clear();
    cancelled = false;
    out_path.clear();
    if (info.asset_url.empty() || info.checksum_url.empty() ||
        !core::is_allowed_update_url(info.asset_url) || !core::is_allowed_update_url(info.checksum_url)) {
        error = L"The update download URLs are not trusted.";
        return false;
    }
    if (!is_safe_asset_name(info.asset_name)) {
        error = L"The release asset name is invalid.";
        return false;
    }
    const std::wstring dir = temp_update_dir();
    if (dir.empty() || !ensure_dir_tree(dir)) {
        error = L"Could not create the update download folder.";
        return false;
    }
    const std::wstring final_path = dir + L"\\" + info.asset_name;
    const std::wstring part_path = final_path + L".part";
    std::string ignored;
    if (!http_get_impl(info.asset_url, true, part_path, 0, ignored, nullptr, progress, cancel,
                       cancelled, error)) {
        delete_file_any(part_path);
        if (cancelled)
            progress(0);
        return false;
    }
    if (cancel && cancel->load()) {
        delete_file_any(part_path);
        cancelled = true;
        error = L"The update download was cancelled.";
        return false;
    }
    if (!MoveFileExW(part_path.c_str(), final_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        error = L"Could not finalize the downloaded update.";
        delete_file_any(part_path);
        return false;
    }
    std::wstring checksum_text;
    if (!http_get_text(info.checksum_url, 4096, checksum_text, error)) {
        delete_file_any(final_path);
        return false;
    }
    std::wstring actual_hash;
    if (!file_sha256_hex(final_path, actual_hash, error)) {
        delete_file_any(final_path);
        return false;
    }
    const std::wstring expected = core::extract_sha256_hex(checksum_text);
    if (expected.size() != 64) {
        delete_file_any(final_path);
        error = L"The update checksum file is missing or invalid.";
        return false;
    }
    if (!core::sha256_equal_hex(actual_hash, expected)) {
        delete_file_any(final_path);
        error = L"The downloaded update failed SHA-256 verification.";
        return false;
    }
    out_path = final_path;
    return true;
}

bool update_launch_installer(const std::wstring& path, bool is_setup, unsigned long wait_pid,
                             std::wstring& error)
{
    error.clear();
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        error = L"The downloaded update is missing.";
        return false;
    }
    const std::wstring install_dir = exe_dir();
    if (install_dir.empty()) {
        error = L"Could not determine the installation folder.";
        return false;
    }
    std::wstring cmd;
    const wchar_t* app = nullptr;
    if (is_setup) {
        // The per-user setup waits for this process to exit, replaces the embedded exe in
        // the same folder, then relaunches LightExplorer (UAC-free, no admin required).
        cmd = L"\"" + path + L"\" --silent --no-launch --dir \"" + install_dir + L"\" --wait-pid " +
              std::to_wstring(wait_pid) + L" --relaunch";
        app = path.c_str();
    } else {
        // Portable zip fallback: wait briefly for the running exe to exit, extract with the
        // Windows tar.exe, then start the new exe.
        wchar_t sys[MAX_PATH * 2]{};
        const UINT n = GetSystemDirectoryW(sys, static_cast<UINT>(std::size(sys)));
        const std::wstring tar = (n > 0 && n < std::size(sys)) ? std::wstring(sys, n) + L"\\tar.exe" : L"tar.exe";
        cmd = L"ping -n 4 127.0.0.1 >nul & \"" + tar + L"\" -xf \"" + path + L"\" -C \"" + install_dir +
              L"\" & start \"\" \"" + install_dir + L"\\LightExplorer.exe\"";
        app = L"cmd.exe";
    }
    std::wstring mutable_cmd = cmd;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const DWORD flags = is_setup ? 0 : CREATE_NO_WINDOW;
    if (!CreateProcessW(app, mutable_cmd.data(), nullptr, nullptr, FALSE, flags, nullptr, install_dir.c_str(),
                        &si, &pi)) {
        error = L"Could not start the update installer: " + win_error_text(GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

}  // namespace platform
