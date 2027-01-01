// Global user-level hook DLL: closes legacy comdlg32 GetOpenFileName/GetSaveFileName
// (A/W) in every desktop process and replaces the Windows desktop background context menu
// with LightExplorer's own menu when loaded into explorer.exe. All actions fail open: if
// LightExplorer is unavailable or anything unexpected happens, the original API is used.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <cwctype>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <exdisp.h>
#include <shldisp.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <objbase.h>
#include <gdiplus.h>
#include <cstdarg>
#include <cstdio>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>
#include <unordered_map>

#include "../core/explorer_context.h"
#include "../core/menu_timing.h"
#include "../core/setup_trace.h"

namespace {

// ---- diagnostics (only when LIGHTEXPLORER_DIAG_LOG is set) ----
void hlog(const wchar_t* fmt, ...)
{
    wchar_t override_path[32768]{};
    const DWORD n = GetEnvironmentVariableW(L"LIGHTEXPLORER_DIAG_LOG", override_path,
                                            static_cast<DWORD>(std::size(override_path)));
    if (n == 0 || n >= std::size(override_path))
        return;
    wchar_t msg[4096]{};
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(msg, std::size(msg) - 1, fmt, ap);
    va_end(ap);
    msg[std::size(msg) - 1] = 0;
    wchar_t exe[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    const wchar_t* base = wcsrchr(exe, L'\\');
    base = base ? base + 1 : exe;
    wchar_t line[8192]{};
    _snwprintf(line, std::size(line) - 1, L"%llu pid=%lu %ls: [GlobalHook] %ls\r\n",
               static_cast<unsigned long long>(GetTickCount64()), GetCurrentProcessId(), base, msg);
    line[std::size(line) - 1] = 0;
    char utf8[16384]{};
    const int len = WideCharToMultiByte(CP_UTF8, 0, line, static_cast<int>(wcslen(line)), utf8,
                                        static_cast<int>(std::size(utf8)) - 1, nullptr, nullptr);
    if (len <= 0) return;
    HANDLE h = CreateFileW(override_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(h, utf8, static_cast<DWORD>(len), &w, nullptr);
        CloseHandle(h);
    }
}

bool hooks_enabled()
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\LightExplorer", 0, KEY_READ, &k) != ERROR_SUCCESS)
        return false;
    DWORD v = 0, type = 0, size = sizeof(v);
    const LONG r = RegQueryValueExW(k, L"HooksEnabled", nullptr, &type,
                                    reinterpret_cast<BYTE*>(&v), &size);
    RegCloseKey(k);
    return r == ERROR_SUCCESS && type == REG_DWORD && v == 1;
}

// Desktop/Explorer window modern menu hook. Explicit DesktopMenuEnabled wins when present;
// older installs with only HooksEnabled keep the previous behavior.
bool desktop_menu_enabled()
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\LightExplorer", 0, KEY_READ, &k) != ERROR_SUCCESS)
        return false;
    DWORD v = 0, type = 0, size = sizeof(v);
    const LONG r = RegQueryValueExW(k, L"DesktopMenuEnabled", nullptr, &type,
                                    reinterpret_cast<BYTE*>(&v), &size);
    if (r == ERROR_SUCCESS && type == REG_DWORD) {
        RegCloseKey(k);
        return v == 1;
    }
    DWORD hv = 0, htype = 0, hsize = sizeof(hv);
    const LONG hr = RegQueryValueExW(k, L"HooksEnabled", nullptr, &htype,
                                     reinterpret_cast<BYTE*>(&hv), &hsize);
    RegCloseKey(k);
    return hr == ERROR_SUCCESS && htype == REG_DWORD && hv == 1;
}

// Unified Explorer-context toggle mirrored from LightExplorer settings (default ON).
bool show_in_explorer_entry_enabled()
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\LightExplorer", 0, KEY_READ, &k) != ERROR_SUCCESS)
        return true;
    DWORD v = 1, type = 0, size = sizeof(v);
    const LONG r = RegQueryValueExW(k, L"ShowInExplorerEntry", nullptr, &type,
                                    reinterpret_cast<BYTE*>(&v), &size);
    RegCloseKey(k);
    return r != ERROR_SUCCESS || type != REG_DWORD || v != 0;
}

std::wstring module_dir()
{
    wchar_t buf[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring s(buf);
    const size_t slash = s.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : s.substr(0, slash);
}

std::wstring exe_path()
{
    wchar_t buf[32768]{};
    DWORD bytes = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\explorer.exe",
                     nullptr, RRF_RT_REG_SZ, nullptr, buf, &bytes) == ERROR_SUCCESS && buf[0]) {
        std::wstring v(buf);
        if (v.size() >= 2 && v.front() == L'"' && v.back() == L'"')
            v = v.substr(1, v.size() - 2);
        return v;
    }
    wchar_t local[32768]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 32768);
    if (n > 0 && n < 32768)
        return std::wstring(local, n) + L"\\Programs\\LightExplorer\\LightExplorer.exe";
    return L"LightExplorer.exe";
}

const std::wstring& exe_base_name()
{
    static const std::wstring name = []() {
        wchar_t buf[MAX_PATH * 2]{};
        GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
        const wchar_t* b = wcsrchr(buf, L'\\');
        return std::wstring(b ? b + 1 : buf);
    }();
    return name;
}

std::wstring desktop_path()
{
    wchar_t raw[32768]{};
    DWORD bytes = sizeof(raw);
    DWORD type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders",
                     L"Desktop", RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, &type, raw,
                     &bytes) == ERROR_SUCCESS && raw[0]) {
        wchar_t exp[32768]{};
        if (ExpandEnvironmentStringsW(raw, exp, static_cast<DWORD>(std::size(exp))) > 0)
            return exp;
        return raw;
    }
    wchar_t profile[32768]{};
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", profile, 32768);
    if (n > 0 && n < 32768)
        return std::wstring(profile, n) + L"\\Desktop";
    return L"";
}

// ---- LightExplorer picker bridge (file based, UTF-16LE) ----
bool write_utf16le(const std::wstring& path, const std::wstring& text)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    static const unsigned char bom[] = { 0xFF, 0xFE };
    DWORD w = 0;
    WriteFile(h, bom, 2, &w, nullptr);
    WriteFile(h, text.data(), static_cast<DWORD>(text.size() * sizeof(wchar_t)), &w, nullptr);
    CloseHandle(h);
    return true;
}

std::wstring read_utf16le(const std::wstring& path)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    DWORD size = GetFileSize(h, nullptr);
    if (size < 2) { CloseHandle(h); return {}; }
    std::vector<unsigned char> buf(size);
    DWORD r = 0;
    ReadFile(h, buf.data(), size, &r, nullptr);
    CloseHandle(h);
    size_t off = 0;
    if (r >= 2 && buf[0] == 0xFF && buf[1] == 0xFE) off = 2;
    const size_t chars = (r - off) / 2;
    return chars ? std::wstring(reinterpret_cast<const wchar_t*>(buf.data() + off), chars)
                 : std::wstring();
}

std::wstring sanitize(std::wstring v)
{
    for (wchar_t& c : v)
        if (c == L'\r' || c == L'\n' || c == L'|') c = L' ';
    return v;
}

std::wstring make_temp_prefix()
{
    wchar_t tmp[MAX_PATH * 2]{};
    GetTempPathW(static_cast<DWORD>(std::size(tmp)), tmp);
    GUID g{};
    if (SUCCEEDED(CoCreateGuid(&g))) {
        wchar_t gs[64]{};
        StringFromGUID2(g, gs, static_cast<int>(std::size(gs)));
        std::wstring compact;
        for (const wchar_t* p = gs; *p; ++p)
            if ((*p >= L'0' && *p <= L'9') || (*p >= L'a' && *p <= L'f') || (*p >= L'A' && *p <= L'F'))
                compact.push_back(*p);
        if (!compact.empty())
            return std::wstring(tmp) + L"LEG_" + compact;
    }
    static LONG counter = 0;
    wchar_t pid[64]{};
    wsprintfW(pid, L"LEG_%lu_%ld", GetCurrentProcessId(), InterlockedIncrement(&counter));
    return std::wstring(tmp) + pid;
}

std::wstring line_value(const std::wstring& text, const wchar_t* key)
{
    const std::wstring kk = std::wstring(key) + L"=";
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find(L'\n', pos);
        const size_t end = nl == std::wstring::npos ? text.size() : nl;
        std::wstring line = text.substr(pos, end - pos);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.size() > kk.size() && line.compare(0, kk.size(), kk) == 0)
            return line.substr(kk.size());
        pos = nl == std::wstring::npos ? text.size() : nl + 1;
    }
    return {};
}

std::vector<std::wstring> all_line_values(const std::wstring& text, const wchar_t* key)
{
    std::vector<std::wstring> out;
    const std::wstring kk = std::wstring(key) + L"=";
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find(L'\n', pos);
        const size_t end = nl == std::wstring::npos ? text.size() : nl;
        std::wstring line = text.substr(pos, end - pos);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.size() > kk.size() && line.compare(0, kk.size(), kk) == 0)
            out.push_back(line.substr(kk.size()));
        pos = nl == std::wstring::npos ? text.size() : nl + 1;
    }
    return out;
}

struct BridgeResult { bool picked = false; bool failed = false; std::vector<std::wstring> paths; };

BridgeResult run_picker_bridge(int mode, bool multi, bool overwrite, const std::wstring& title,
                               const std::wstring& initial_dir, const std::wstring& filename,
                               const std::wstring& default_ext,
                               const std::vector<std::pair<std::wstring, std::wstring>>& filters,
                               HWND owner)
{
    BridgeResult result;
    const std::wstring prefix = make_temp_prefix();
    const std::wstring req_path = prefix + L"_req.txt";
    const std::wstring res_path = prefix + L"_res.txt";
    const std::wstring rdy_path = prefix + L"_rdy.txt";
    std::wstring req;
    req += L"mode=" + std::to_wstring(mode) + L"\r\n";
    if (!title.empty()) req += L"title=" + sanitize(title) + L"\r\n";
    if (!initial_dir.empty()) req += L"initial_dir=" + sanitize(initial_dir) + L"\r\n";
    if (!filename.empty()) req += L"filename=" + sanitize(filename) + L"\r\n";
    if (!default_ext.empty()) req += L"default_extension=" + sanitize(default_ext) + L"\r\n";
    req += std::wstring(L"multi_select=") + (multi ? L"1" : L"0") + L"\r\n";
    req += std::wstring(L"overwrite_prompt=") + (overwrite ? L"1" : L"0") + L"\r\n";
    if (owner) {
        wchar_t hw[32]{};
        wsprintfW(hw, L"%I64u", static_cast<unsigned long long>(reinterpret_cast<ULONG_PTR>(owner)));
        req += std::wstring(L"owner=") + hw + L"\r\n";
    }
    for (const auto& f : filters)
        req += L"filter=" + sanitize(f.first) + L"|" + sanitize(f.second) + L"\r\n";
    req += L"result_path=" + res_path + L"\r\n";
    req += L"ready_path=" + rdy_path + L"\r\n";
    if (!write_utf16le(req_path, req)) { result.failed = true; return result; }

    const std::wstring exe = exe_path();
    const std::wstring params = L"--picker \"" + req_path + L"\"";
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.lpVerb = L"open";
    sei.lpFile = exe.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) {
        DeleteFileW(req_path.c_str());
        result.failed = true;
        return result;
    }
    const bool disable_owner = owner && IsWindow(owner) && IsWindowEnabled(owner);
    if (disable_owner) EnableWindow(owner, FALSE);
    bool got = false, quit = false;
    UINT quit_code = 0;
    const DWORD start = GetTickCount();
    for (;;) {
        if (GetFileAttributesW(rdy_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            got = true;
            break;
        }
        const DWORD elapsed = GetTickCount() - start;
        if (elapsed >= 300000) break;
        const DWORD wait_ms = std::min<DWORD>(40, 300000 - elapsed);
        const DWORD wait = MsgWaitForMultipleObjects(1, &sei.hProcess, FALSE, wait_ms, QS_ALLINPUT);
        if (wait == WAIT_OBJECT_0) {
            for (int i = 0; i < 50; ++i) {
                if (GetFileAttributesW(rdy_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    got = true;
                    break;
                }
                Sleep(10);
            }
            break;
        }
        if (wait == WAIT_OBJECT_0 + 1) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) {
                    quit = true;
                    quit_code = static_cast<UINT>(msg.wParam);
                    continue;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (quit) break;
        }
    }
    if (disable_owner && IsWindow(owner)) EnableWindow(owner, TRUE);
    CloseHandle(sei.hProcess);
    if (quit) PostQuitMessage(static_cast<int>(quit_code));
    if (got) {
        const std::wstring text = read_utf16le(res_path);
        if (line_value(text, L"status") == L"ok") {
            result.paths = all_line_values(text, L"path");
            result.picked = !result.paths.empty();
        }
    } else {
        result.failed = true;
    }
    DeleteFileW(req_path.c_str());
    DeleteFileW(res_path.c_str());
    DeleteFileW(rdy_path.c_str());
    return result;
}

// ---- comdlg32 legacy hooks (IAT patched per process) ----
using GetOpenFileNameWFn = BOOL(WINAPI*)(LPOPENFILENAMEW);
using GetOpenFileNameAFn = BOOL(WINAPI*)(LPOPENFILENAMEA);
using GetSaveFileNameWFn = BOOL(WINAPI*)(LPOPENFILENAMEW);
using GetSaveFileNameAFn = BOOL(WINAPI*)(LPOPENFILENAMEA);
GetOpenFileNameWFn g_openW = nullptr;
GetOpenFileNameAFn g_openA = nullptr;
GetSaveFileNameWFn g_saveW = nullptr;
GetSaveFileNameAFn g_saveA = nullptr;

std::wstring from_ansi(LPCSTR s)
{
    if (!s || !*s) return {};
    int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_ACP, 0, s, -1, out.data(), n);
    return out;
}

std::string to_ansi(const std::wstring& s)
{
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_ACP, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_ACP, 0, s.c_str(), -1, out.data(), n, nullptr, nullptr);
    return out;
}

struct OfnFields {
    HWND owner = nullptr;
    LPCWSTR filter = nullptr;       // raw wide double-null list
    LPCWSTR initial_dir = nullptr;
    LPCWSTR title = nullptr;
    LPCWSTR def_ext = nullptr;
    LPCWSTR file = nullptr;
    DWORD max_file = 0;
    DWORD flags = 0;
    DWORD filter_index = 0;
};

std::vector<std::pair<std::wstring, std::wstring>> parse_filter(LPCWSTR filter)
{
    std::vector<std::pair<std::wstring, std::wstring>> out;
    if (!filter) return out;
    const wchar_t* p = filter;
    while (*p) {
        const std::wstring desc = p;
        p += desc.size() + 1;
        if (!*p) break;
        const std::wstring spec = p;
        p += spec.size() + 1;
        if (!desc.empty() || !spec.empty())
            out.emplace_back(desc, spec.empty() ? L"*.*" : spec);
    }
    return out;
}

bool write_result_buffer(bool ansi, void* buffer, DWORD max_chars, const std::vector<std::wstring>& paths,
                         WORD* out_offset, WORD* out_ext_offset)
{
    auto append_w = [&](const std::wstring& s, std::wstring& dst, bool& ok) {
        const DWORD need = static_cast<DWORD>(s.size()) + 2;
        if (dst.size() + need > max_chars) { ok = false; return; }
        dst += s;
        dst.push_back(L'\0');
    };
    auto append_a = [&](const std::wstring& s, std::string& dst, bool& ok) {
        const std::string a = to_ansi(s);
        if (dst.size() + a.size() + 2 > max_chars) { ok = false; return; }
        dst += a;
        dst.push_back('\0');
    };
    if (ansi) {
        std::string out;
        bool ok = true;
        if (paths.size() == 1) {
            append_a(paths[0], out, ok);
        } else {
            // Common folder then leaf names (OFN_EXPLORER multi-select layout).
            const size_t slash = paths[0].find_last_of(L"\\/");
            const std::wstring dir = slash == std::wstring::npos ? L"" : paths[0].substr(0, slash);
            append_a(dir, out, ok);
            for (const auto& p : paths) {
                const size_t s = p.find_last_of(L"\\/");
                append_a(s == std::wstring::npos ? p : p.substr(s + 1), out, ok);
            }
        }
        if (!ok) return false;
        out.push_back('\0');
        if (out.size() > max_chars) return false;
        memcpy(buffer, out.c_str(), out.size());
    } else {
        std::wstring out;
        bool ok = true;
        if (paths.size() == 1) {
            append_w(paths[0], out, ok);
        } else {
            const size_t slash = paths[0].find_last_of(L"\\/");
            const std::wstring dir = slash == std::wstring::npos ? L"" : paths[0].substr(0, slash);
            append_w(dir, out, ok);
            for (const auto& p : paths) {
                const size_t s = p.find_last_of(L"\\/");
                append_w(s == std::wstring::npos ? p : p.substr(s + 1), out, ok);
            }
        }
        if (!ok) return false;
        out.push_back(L'\0');
        if (out.size() > max_chars) return false;
        memcpy(buffer, out.c_str(), out.size() * sizeof(wchar_t));
    }
    const std::wstring& first = paths.front();
    const size_t slash = first.find_last_of(L"\\/");
    if (out_offset) *out_offset = slash == std::wstring::npos ? 0 : static_cast<WORD>(slash + 1);
    if (out_ext_offset) {
        const size_t dot = first.find_last_of(L'.');
        *out_ext_offset = (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash))
                              ? 0 : static_cast<WORD>(dot);
    }
    return true;
}

// Returns: 1 = handled with result, 0 = user cancelled, -1 = fallback to native.
int run_legacy_common(bool save, bool ansi, const OfnFields& f, std::vector<std::wstring>& paths)
{
    if (!hooks_enabled() || exe_base_name().find(L"LightExplorer") == 0)
        return -1;
    std::wstring initial_dir = f.initial_dir ? f.initial_dir : L"";
    std::wstring filename;
    if (f.file && *f.file) {
        const std::wstring raw = f.file;
        const size_t slash = raw.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            if (initial_dir.empty()) initial_dir = raw.substr(0, slash);
            filename = raw.substr(slash + 1);
        } else {
            filename = raw;
        }
    }
    std::vector<std::pair<std::wstring, std::wstring>> filters = parse_filter(f.filter);
    if (filters.empty())
        filters.emplace_back(L"All files (*.*)", L"*.*");
    const bool multi = !save && (f.flags & OFN_ALLOWMULTISELECT) != 0;
    // Apps using custom hook/template dialogs cannot be represented by our picker: keep native.
    if ((f.flags & (OFN_ENABLEHOOK | OFN_ENABLETEMPLATE | OFN_ENABLETEMPLATEHANDLE)) != 0)
        return -1;
    BridgeResult r = run_picker_bridge(save ? 3 : 2, multi, (f.flags & OFN_OVERWRITEPROMPT) != 0,
                                       f.title ? f.title : L"", initial_dir, filename,
                                       f.def_ext ? f.def_ext : L"", filters, f.owner);
    if (r.failed)
        return -1;
    if (!r.picked)
        return 0;
    paths = std::move(r.paths);
    return 1;
}

BOOL WINAPI HookGetOpenFileNameW(LPOPENFILENAMEW ofn)
{
    if (!ofn || !g_openW) return FALSE;
    OfnFields f;
    f.owner = ofn->hwndOwner;
    f.filter = ofn->lpstrFilter;
    f.initial_dir = ofn->lpstrInitialDir;
    f.title = ofn->lpstrTitle;
    f.def_ext = ofn->lpstrDefExt;
    f.file = ofn->lpstrFile;
    f.max_file = ofn->nMaxFile;
    f.flags = ofn->Flags;
    f.filter_index = ofn->nFilterIndex;
    std::vector<std::wstring> paths;
    const int r = run_legacy_common(false, false, f, paths);
    if (r < 0) return g_openW(ofn);
    if (r == 0) return FALSE;
    if (!write_result_buffer(false, ofn->lpstrFile, ofn->nMaxFile, paths, &ofn->nFileOffset,
                             &ofn->nFileExtension))
        return FALSE;
    return TRUE;
}

BOOL WINAPI HookGetSaveFileNameW(LPOPENFILENAMEW ofn)
{
    if (!ofn || !g_saveW) return FALSE;
    OfnFields f;
    f.owner = ofn->hwndOwner;
    f.filter = ofn->lpstrFilter;
    f.initial_dir = ofn->lpstrInitialDir;
    f.title = ofn->lpstrTitle;
    f.def_ext = ofn->lpstrDefExt;
    f.file = ofn->lpstrFile;
    f.max_file = ofn->nMaxFile;
    f.flags = ofn->Flags;
    f.filter_index = ofn->nFilterIndex;
    std::vector<std::wstring> paths;
    const int r = run_legacy_common(true, false, f, paths);
    if (r < 0) return g_saveW(ofn);
    if (r == 0) return FALSE;
    if (!write_result_buffer(false, ofn->lpstrFile, ofn->nMaxFile, paths, &ofn->nFileOffset,
                             &ofn->nFileExtension))
        return FALSE;
    return TRUE;
}

BOOL WINAPI HookGetOpenFileNameA(LPOPENFILENAMEA ofn)
{
    if (!ofn || !g_openA) return FALSE;
    const std::wstring filter = from_ansi(ofn->lpstrFilter);
    // ANSI double-null filter needs manual conversion; simple fallback keeps single filter.
    std::wstring filter_w;
    if (ofn->lpstrFilter) {
        const char* p = ofn->lpstrFilter;
        while (*p) {
            const std::string part = p;
            p += part.size() + 1;
            filter_w += from_ansi(part.c_str());
            filter_w.push_back(L'\0');
        }
        filter_w.push_back(L'\0');
    }
    const std::wstring init = from_ansi(ofn->lpstrInitialDir);
    const std::wstring title = from_ansi(ofn->lpstrTitle);
    const std::wstring ext = from_ansi(ofn->lpstrDefExt);
    std::wstring file;
    if (ofn->lpstrFile) {
        char buf[32768]{};
        strncpy_s(buf, ofn->lpstrFile, _TRUNCATE);
        file = from_ansi(buf);
    }
    OfnFields f;
    f.owner = ofn->hwndOwner;
    f.filter = filter_w.empty() ? nullptr : filter_w.c_str();
    f.initial_dir = init.empty() ? nullptr : init.c_str();
    f.title = title.empty() ? nullptr : title.c_str();
    f.def_ext = ext.empty() ? nullptr : ext.c_str();
    f.file = file.empty() ? nullptr : file.c_str();
    f.max_file = ofn->nMaxFile;
    f.flags = ofn->Flags;
    std::vector<std::wstring> paths;
    const int r = run_legacy_common(false, true, f, paths);
    if (r < 0) return g_openA(ofn);
    if (r == 0) return FALSE;
    if (!write_result_buffer(true, ofn->lpstrFile, ofn->nMaxFile, paths, &ofn->nFileOffset,
                             &ofn->nFileExtension))
        return FALSE;
    return TRUE;
}

BOOL WINAPI HookGetSaveFileNameA(LPOPENFILENAMEA ofn)
{
    if (!ofn || !g_saveA) return FALSE;
    std::wstring filter_w;
    if (ofn->lpstrFilter) {
        const char* p = ofn->lpstrFilter;
        while (*p) {
            const std::string part = p;
            p += part.size() + 1;
            filter_w += from_ansi(part.c_str());
            filter_w.push_back(L'\0');
        }
        filter_w.push_back(L'\0');
    }
    const std::wstring init = from_ansi(ofn->lpstrInitialDir);
    const std::wstring title = from_ansi(ofn->lpstrTitle);
    const std::wstring ext = from_ansi(ofn->lpstrDefExt);
    std::wstring file;
    if (ofn->lpstrFile) {
        char buf[32768]{};
        strncpy_s(buf, ofn->lpstrFile, _TRUNCATE);
        file = from_ansi(buf);
    }
    OfnFields f;
    f.owner = ofn->hwndOwner;
    f.filter = filter_w.empty() ? nullptr : filter_w.c_str();
    f.initial_dir = init.empty() ? nullptr : init.c_str();
    f.title = title.empty() ? nullptr : title.c_str();
    f.def_ext = ext.empty() ? nullptr : ext.c_str();
    f.file = file.empty() ? nullptr : file.c_str();
    f.max_file = ofn->nMaxFile;
    f.flags = ofn->Flags;
    std::vector<std::wstring> paths;
    const int r = run_legacy_common(true, true, f, paths);
    if (r < 0) return g_saveA(ofn);
    if (r == 0) return FALSE;
    if (!write_result_buffer(true, ofn->lpstrFile, ofn->nMaxFile, paths, &ofn->nFileOffset,
                             &ofn->nFileExtension))
        return FALSE;
    return TRUE;
}

bool patch_iat_for_module(HMODULE mod)
{
    if (!mod) return false;
    auto* base = reinterpret_cast<unsigned char*>(mod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress || !dir.Size) return false;
    bool changed = false;
    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    for (; desc->Name; ++desc) {
        const char* dll = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(dll, "comdlg32.dll") != 0) continue;
        auto* orig = desc->OriginalFirstThunk
                         ? reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->OriginalFirstThunk)
                         : reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);
        auto* iat = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);
        if (!orig || !iat) continue;
        for (; orig->u1.AddressOfData; ++orig, ++iat) {
            if (IMAGE_SNAP_BY_ORDINAL(orig->u1.Ordinal)) continue;
            auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + orig->u1.AddressOfData);
            const char* name = reinterpret_cast<const char*>(ibn->Name);
            void* repl = nullptr;
            if (strcmp(name, "GetOpenFileNameW") == 0) repl = reinterpret_cast<void*>(&HookGetOpenFileNameW);
            else if (strcmp(name, "GetOpenFileNameA") == 0) repl = reinterpret_cast<void*>(&HookGetOpenFileNameA);
            else if (strcmp(name, "GetSaveFileNameW") == 0) repl = reinterpret_cast<void*>(&HookGetSaveFileNameW);
            else if (strcmp(name, "GetSaveFileNameA") == 0) repl = reinterpret_cast<void*>(&HookGetSaveFileNameA);
            if (!repl || reinterpret_cast<void*>(iat->u1.Function) == repl) continue;
            DWORD old = 0;
            if (VirtualProtect(&iat->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) {
                iat->u1.Function = reinterpret_cast<ULONG_PTR>(repl);
                VirtualProtect(&iat->u1.Function, sizeof(void*), old, &old);
                changed = true;
            }
        }
    }
    return changed;
}

// ---- desktop / My PC right-click replacement (only inside explorer.exe) ----
WNDPROC g_defview_orig = nullptr;
HWND g_defview = nullptr;
WNDPROC g_desktop_lv_orig = nullptr;
HWND g_desktop_lv = nullptr;
struct DefViewHookEntry {
    HWND hwnd = nullptr;
    WNDPROC orig = nullptr;
};
DefViewHookEntry g_defview_hooks[32]{};
int g_defview_hook_count = 0;

WNDPROC defview_orig_for(HWND h)
{
    for (int i = 0; i < g_defview_hook_count; ++i)
        if (g_defview_hooks[i].hwnd == h)
            return g_defview_hooks[i].orig;
    return nullptr;
}

void remember_defview_hook(HWND h, WNDPROC orig)
{
    for (int i = 0; i < g_defview_hook_count; ++i) {
        if (g_defview_hooks[i].hwnd == h) {
            g_defview_hooks[i].orig = orig;
            return;
        }
    }
    if (g_defview_hook_count < 32)
        g_defview_hooks[g_defview_hook_count++] = DefViewHookEntry{ h, orig };
}

HWND find_desktop_listview(HWND defview)
{
    struct Ctx { HWND lv = nullptr; } ctx;
    EnumChildWindows(defview, [](HWND h, LPARAM lp) -> BOOL {
        wchar_t cls[64]{};
        GetClassNameW(h, cls, 63);
        if (_wcsicmp(cls, L"SysListView32") == 0) {
            reinterpret_cast<Ctx*>(lp)->lv = h;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.lv;
}

bool over_desktop_item(HWND defview, POINT screen_pt)
{
    HWND lv = find_desktop_listview(defview);
    if (!lv) return false;
    POINT pt = screen_pt;
    ScreenToClient(lv, &pt);
    LVHITTESTINFO hit{};
    hit.pt = pt;
    return ListView_HitTest(lv, &hit) >= 0;
}

void launch_light_explorer(const std::wstring& args);

std::wstring recycle_bin_display_name()
{
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHGetSpecialFolderLocation(nullptr, CSIDL_BITBUCKET, &pidl)) || !pidl)
        return std::wstring();
    PWSTR name = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetNameFromIDList(pidl, SIGDN_NORMALDISPLAY, &name)) && name) {
        out = name;
        CoTaskMemFree(name);
    }
    CoTaskMemFree(pidl);
    return out;
}

bool is_recycle_bin_lv_item(HWND lv, int idx)
{
    if (idx < 0) return false;
    wchar_t buf[260]{};
    LVITEMW item{};
    item.mask = LVIF_TEXT;
    item.iSubItem = 0;
    item.pszText = buf;
    item.cchTextMax = 259;
    if (!SendMessageW(lv, LVM_GETITEMTEXTW, static_cast<WPARAM>(idx), reinterpret_cast<LPARAM>(&item)))
        return false;
    const std::wstring want = recycle_bin_display_name();
    if (want.empty())
        return _wcsicmp(buf, L"Recycle Bin") == 0;
    return _wcsicmp(buf, want.c_str()) == 0;
}

LRESULT CALLBACK desktop_lv_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (hooks_enabled() && h == g_desktop_lv) {
        if (msg == WM_LBUTTONDBLCLK) {
            LVHITTESTINFO hit{};
            hit.pt = POINT{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            const int idx = static_cast<int>(SendMessageW(h, LVM_HITTEST, 0, reinterpret_cast<LPARAM>(&hit)));
            if (is_recycle_bin_lv_item(h, idx)) {
                launch_light_explorer(L"\"shell:RecycleBinFolder\"");
                return 0;
            }
        } else if (msg == WM_KEYDOWN && wp == VK_RETURN) {
            const int idx = static_cast<int>(SendMessageW(h, LVM_GETNEXTITEM, static_cast<WPARAM>(-1),
                                                         LVNI_SELECTED));
            if (is_recycle_bin_lv_item(h, idx)) {
                launch_light_explorer(L"\"shell:RecycleBinFolder\"");
                return 0;
            }
        }
    }
    return g_desktop_lv_orig ? CallWindowProcW(g_desktop_lv_orig, h, msg, wp, lp)
                             : DefWindowProcW(h, msg, wp, lp);
}

void install_desktop_lv_hook()
{
    if (!g_defview || !IsWindow(g_defview))
        return;
    if (g_desktop_lv && IsWindow(g_desktop_lv))
        return;
    HWND lv = find_desktop_listview(g_defview);
    if (!lv)
        return;
    const LONG_PTR prev = SetWindowLongPtrW(lv, GWLP_WNDPROC,
                                            reinterpret_cast<LONG_PTR>(&desktop_lv_proc));
    if (!prev)
        return;
    g_desktop_lv_orig = reinterpret_cast<WNDPROC>(prev);
    g_desktop_lv = lv;
}

std::wstring unique_child_name(const std::wstring& dir, const std::wstring& base,
                               const std::wstring& ext, bool directory)
{
    for (int i = 1; i < 10000; ++i) {
        const std::wstring name = base + (i == 1 ? L"" : L" (" + std::to_wstring(i) + L")") + ext;
        const std::wstring path = dir + L"\\" + name;
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
            return path;
    }
    return dir + L"\\" + base + ext;
}

void launch_light_explorer(const std::wstring& args)
{
    const std::wstring exe = exe_path();
    ShellExecuteW(nullptr, L"open", exe.c_str(), args.empty() ? nullptr : args.c_str(), nullptr,
                  SW_SHOWNORMAL);
}

// Opens/appears in the genuine Windows Explorer using absolute explorer.exe (bypasses our
// default-manager/App Paths overrides). Desktop opens the Desktop folder; My PC opens My PC.
bool open_in_windows_explorer(const std::wstring& target_folder)
{
    wchar_t windir[MAX_PATH]{};
    const UINT n = GetWindowsDirectoryW(windir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return false;
    const std::wstring exe = std::wstring(windir, n) + L"\\explorer.exe";
    const std::wstring params = core::windows_explorer_args_for_target(target_folder);
    std::wstring cmd = L"\"" + exe + L"\" " + params;
    std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                        &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// Origin detection for Explorer/desktop menus: LightExplorer foreground means the user is in
// LightExplorer (offer Windows Explorer); otherwise Explorer/desktop/My PC is the origin
// (offer LightExplorer).
bool foreground_is_light_explorer()
{
    const HWND fg = GetForegroundWindow();
    if (!fg || _wcsicmp(exe_base_name().c_str(), L"explorer.exe") != 0)
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (!pid)
        return false;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc)
        return false;
    wchar_t path[32768]{};
    DWORD size = static_cast<DWORD>(std::size(path));
    const bool ok = QueryFullProcessImageNameW(proc, 0, path, &size) != 0;
    CloseHandle(proc);
    if (!ok || size == 0)
        return false;
    const wchar_t* slash = wcsrchr(path, L'\\');
    const wchar_t* base = slash ? slash + 1 : path;
    if (_wcsnicmp(base, L"LightExplorerHookHost", 21) == 0 ||
        _wcsnicmp(base, L"LightExplorerSetup", 18) == 0)
        return false;
    return _wcsnicmp(base, L"LightExplorer", 13) == 0 || _wcsnicmp(base, L"LightExplorer-DEV", 17) == 0;
}

// ---- LightExplorer modern desktop menu (drawn with GDI+, real shell commands) ----
namespace gp = Gdiplus;

constexpr UINT kSyntheticShowMore = 0xFFFE;
constexpr UINT kSyntheticProperties = 0xFFFD;
constexpr UINT kSyntheticOpenLE = 0xFFFC;
constexpr UINT kSyntheticAmd = 0xFFFB;
constexpr UINT kSyntheticTerminal = 0xFFFA;
constexpr UINT kSyntheticNvidia = 0xFFF9;
constexpr UINT kSyntheticIntel = 0xFFF8;
constexpr UINT kSyntheticOpenWE = 0xFFF7;
std::wstring g_amd_shortcut;
std::wstring g_amd_label;
std::wstring g_nvidia_shortcut;
std::wstring g_nvidia_label;
std::wstring g_intel_shortcut;
std::wstring g_intel_label;

struct DeskMenuItem {
    std::wstring label;
    std::wstring shortcut;
    UINT id = 0;
    HMENU sub = nullptr;
    int sub_pos = -1;
    bool sep = false;
    bool disabled = false;
    bool checked = false;
    bool radio = false;
    bool populated = false;
    std::vector<DeskMenuItem> children;
};

// Locale-independent This PC / My Computer view detection (compares the active shell folder
// PIDL against CSIDL_DRIVES instead of relying on localized titles or location URLs).
bool shell_view_is_this_pc(IShellView* view)
{
    if (!view)
        return false;
    IFolderView* fv = nullptr;
    if (FAILED(view->QueryInterface(IID_IFolderView, reinterpret_cast<void**>(&fv))) || !fv)
        return false;
    IShellFolder* folder = nullptr;
    const HRESULT fhr = fv->GetFolder(IID_IShellFolder, reinterpret_cast<void**>(&folder));
    fv->Release();
    if (FAILED(fhr) || !folder)
        return false;
    IPersistFolder2* pf = nullptr;
    const HRESULT phr =
        folder->QueryInterface(IID_IPersistFolder2, reinterpret_cast<void**>(&pf));
    folder->Release();
    if (FAILED(phr) || !pf)
        return false;
    PIDLIST_ABSOLUTE cur = nullptr;
    const HRESULT ghr = pf->GetCurFolder(&cur);
    pf->Release();
    if (FAILED(ghr) || !cur)
        return false;
    PIDLIST_ABSOLUTE drives = nullptr;
    const bool have_drives =
        SUCCEEDED(SHGetSpecialFolderLocation(nullptr, CSIDL_DRIVES, &drives)) && drives != nullptr;
    const bool same = have_drives && ILIsEqual(cur, drives);
    if (drives)
        CoTaskMemFree(drives);
    CoTaskMemFree(cur);
    return same;
}

struct DeskShellMenu {
    IContextMenu* cm = nullptr;
    IContextMenu3* cm3 = nullptr;
    IContextMenu2* cm2 = nullptr;
    HMENU root = nullptr;

    ~DeskShellMenu() { close(); }
    void close()
    {
        if (root) { DestroyMenu(root); root = nullptr; }
        if (cm3) { cm3->Release(); cm3 = nullptr; }
        if (cm2) { cm2->Release(); cm2 = nullptr; }
        if (cm) { cm->Release(); cm = nullptr; }
    }
    void init_popup(HMENU hm, int pos)
    {
        if (!hm) return;
        const WPARAM wp = reinterpret_cast<WPARAM>(hm);
        const LPARAM lp = MAKELPARAM(pos, FALSE);
        if (cm3)
            cm3->HandleMenuMsg2(WM_INITMENUPOPUP, wp, lp, nullptr);
        else if (cm2)
            cm2->HandleMenuMsg(WM_INITMENUPOPUP, wp, lp);
    }
    bool is_open() const { return cm != nullptr && root != nullptr; }
    bool build_from_view(IShellView* view)
    {
        if (!view)
            return false;
        const HRESULT chr = view->GetItemObject(SVGIO_BACKGROUND, IID_IContextMenu,
                                                reinterpret_cast<void**>(&cm));
        if (FAILED(chr) || !cm) return false;
        root = CreatePopupMenu();
        if (!root) return false;
        const HRESULT qhr = cm->QueryContextMenu(root, 0, 1, 0x7FFF, CMF_NORMAL | CMF_EXPLORE);
        if (FAILED(qhr)) return false;
        if (FAILED(cm->QueryInterface(IID_IContextMenu3, reinterpret_cast<void**>(&cm3))) || !cm3) {
            cm3 = nullptr;
            if (FAILED(cm->QueryInterface(IID_IContextMenu2, reinterpret_cast<void**>(&cm2))))
                cm2 = nullptr;
        }
        init_popup(root, 0);
        return true;
    }
    bool open()
    {
        IShellWindows* sw = nullptr;
        if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER,
                                    IID_IShellWindows, reinterpret_cast<void**>(&sw))) || !sw)
            return false;
        VARIANT v{};
        VariantInit(&v);
        long hwnd = 0;
        IDispatch* disp = nullptr;
        const HRESULT fhr = sw->FindWindowSW(&v, &v, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, &disp);
        sw->Release();
        if (FAILED(fhr) || !disp) return false;
        IServiceProvider* sp = nullptr;
        const HRESULT shr = disp->QueryInterface(IID_IServiceProvider, reinterpret_cast<void**>(&sp));
        disp->Release();
        if (FAILED(shr) || !sp) return false;
        IShellBrowser* sb = nullptr;
        const HRESULT bhr = sp->QueryService(SID_STopLevelBrowser, IID_IShellBrowser,
                                             reinterpret_cast<void**>(&sb));
        sp->Release();
        if (FAILED(bhr) || !sb) return false;
        IShellView* view = nullptr;
        const HRESULT vhr = sb->QueryActiveShellView(&view);
        sb->Release();
        if (FAILED(vhr) || !view) return false;
        const bool ok = build_from_view(view);
        view->Release();
        return ok;
    }
    // Opens the background IContextMenu for an Explorer/desktop/My PC DefView and returns the
    // shell folder path (e.g. Desktop path or My Computer CLSID path) for the opposite action.
    bool open_for_view(HWND defview, std::wstring* folder_path)
    {
        if (!defview)
            return false;
        HWND top = GetAncestor(defview, GA_ROOT);
        IShellWindows* sw = nullptr;
        if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER,
                                    IID_IShellWindows, reinterpret_cast<void**>(&sw))) || !sw)
            return false;
        long count = 0;
        if (FAILED(sw->get_Count(&count))) {
            sw->Release();
            return false;
        }
        bool built = false;
        for (long i = count; i-- > 0 && !built;) {
            VARIANT idx;
            VariantInit(&idx);
            idx.vt = VT_I4;
            idx.lVal = i;
            IDispatch* disp = nullptr;
            if (FAILED(sw->Item(idx, &disp)) || !disp) {
                VariantClear(&idx);
                continue;
            }
            VariantClear(&idx);
            IWebBrowser2* browser = nullptr;
            HWND match = nullptr;
            if (SUCCEEDED(disp->QueryInterface(IID_IWebBrowser2, reinterpret_cast<void**>(&browser))) &&
                browser) {
                SHANDLE_PTR wh = 0;
                if (SUCCEEDED(browser->get_HWND(&wh)) && wh) {
                    HWND bh = reinterpret_cast<HWND>(wh);
                    if (bh == top || bh == defview || IsChild(bh, defview) ||
                        GetAncestor(bh, GA_ROOT) == top) {
                        match = bh;
                    }
                }
                if (match) {
                    IServiceProvider* sp = nullptr;
                    if (SUCCEEDED(disp->QueryInterface(IID_IServiceProvider,
                                                       reinterpret_cast<void**>(&sp))) && sp) {
                        IShellBrowser* sb = nullptr;
                        if (SUCCEEDED(sp->QueryService(SID_STopLevelBrowser, IID_IShellBrowser,
                                                       reinterpret_cast<void**>(&sb))) && sb) {
                            IShellView* view = nullptr;
                            if (SUCCEEDED(sb->QueryActiveShellView(&view)) && view) {
                                // Locale-independent This PC detection + best-effort folder path.
                                const bool this_pc_view = shell_view_is_this_pc(view);
                                std::wstring path;
                                std::wstring folder_title;
                                IDispatch* doc = nullptr;
                                if (SUCCEEDED(browser->get_Document(&doc)) && doc) {
                                    IShellFolderViewDual* fv = nullptr;
                                    if (SUCCEEDED(doc->QueryInterface(
                                            IID_IShellFolderViewDual, reinterpret_cast<void**>(&fv))) && fv) {
                                        Folder* folder = nullptr;
                                        if (SUCCEEDED(fv->get_Folder(&folder)) && folder) {
                                            BSTR btitle = nullptr;
                                            if (SUCCEEDED(folder->get_Title(&btitle)) && btitle) {
                                                folder_title.assign(btitle, SysStringLen(btitle));
                                                SysFreeString(btitle);
                                            }
                                            folder->Release();
                                        }
                                        fv->Release();
                                    }
                                    doc->Release();
                                }
                                {
                                    BSTR url = nullptr;
                                    if (SUCCEEDED(browser->get_LocationURL(&url)) && url) {
                                        path.assign(url, SysStringLen(url));
                                        SysFreeString(url);
                                    }
                                }
                                if (this_pc_view || core::is_this_pc_folder_path(path) ||
                                    core::is_this_pc_folder_path(folder_title)) {
                                    path = L"shell:MyComputerFolder";
                                } else if (!folder_title.empty()) {
                                    // Localized My PC / This PC display name from CSIDL_DRIVES.
                                    PIDLIST_ABSOLUTE pidl = nullptr;
                                    if (SUCCEEDED(SHGetSpecialFolderLocation(nullptr, CSIDL_DRIVES, &pidl)) && pidl) {
                                        PWSTR nm = nullptr;
                                        if (SUCCEEDED(SHGetNameFromIDList(pidl, SIGDN_NORMALDISPLAY, &nm)) && nm) {
                                            if (_wcsicmp(nm, folder_title.c_str()) == 0)
                                                path = L"shell:MyComputerFolder";
                                            CoTaskMemFree(nm);
                                        }
                                        CoTaskMemFree(pidl);
                                    }
                                }
                                if (build_from_view(view)) {
                                    built = true;
                                    if (folder_path)
                                        *folder_path = path;
                                }
                                view->Release();
                            }
                            sb->Release();
                        }
                        sp->Release();
                    }
                }
                browser->Release();
            }
            disp->Release();
        }
        sw->Release();
        return built;
    }
    void invoke(HWND owner, UINT id, POINT pt)
    {
        if (!cm || id == 0) return;
        CMINVOKECOMMANDINFOEX info{};
        info.cbSize = sizeof(info);
        info.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
        info.hwnd = owner;
        info.lpVerb = MAKEINTRESOURCEA(id - 1);
        info.lpVerbW = MAKEINTRESOURCEW(id - 1);
        info.nShow = SW_SHOWNORMAL;
        info.ptInvoke = pt;
        cm->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&info));
    }
};

// Warm host cache: keeping the desktop IShellView/IContextMenu + QueryContextMenu result
// alive in the hook-host process makes repeated desktop right-clicks open almost instantly
// (no CoCreateInstance/QueryContextMenu/shell-extension load per click).
DeskShellMenu g_cached_shell;
bool g_cached_shell_valid = false;
std::vector<DeskMenuItem> g_cached_root;
std::vector<DeskMenuItem> g_cached_root_le;
std::vector<DeskMenuItem> g_cached_raw_root;
bool g_host_com_ready = false;

std::wstring clean_menu_label(const std::wstring& raw, std::wstring* shortcut)
{
    std::wstring label;
    bool in_shortcut = false;
    for (wchar_t c : raw) {
        if (c == L'\t') { in_shortcut = true; continue; }
        if (in_shortcut) { if (shortcut) shortcut->push_back(c); continue; }
        if (c == L'&') continue;
        label.push_back(c);
    }
    while (!label.empty() && label.back() == L' ') label.pop_back();
    size_t lead = 0;
    while (lead < label.size() && label[lead] == L' ') ++lead;
    if (lead) label.erase(0, lead);
    // Shell labels sometimes carry padded double spaces ("Microsoft  PowerPoint ...").
    size_t w = 0;
    for (size_t r = 0; r < label.size(); ++r) {
        const wchar_t c = label[r];
        if (c == L' ' && w > 0 && label[w - 1] == L' ')
            continue;
        label[w++] = c;
    }
    label.resize(w);
    if (shortcut) {
        while (!shortcut->empty() && shortcut->back() == L' ') shortcut->pop_back();
        size_t slead = 0;
        while (slead < shortcut->size() && (*shortcut)[slead] == L' ') ++slead;
        if (slead) shortcut->erase(0, slead);
    }
    return label;
}

void parse_hmnu(HMENU hm, std::vector<DeskMenuItem>& out)
{
    out.clear();
    if (!hm) return;
    const int count = GetMenuItemCount(hm);
    for (int i = 0; i < count; ++i) {
        MENUITEMINFOW mi{};
        mi.cbSize = sizeof(mi);
        mi.fMask = MIIM_FTYPE | MIIM_ID | MIIM_STRING | MIIM_SUBMENU | MIIM_STATE;
        wchar_t buf[512]{};
        mi.dwTypeData = buf;
        mi.cch = 511;
        if (!GetMenuItemInfoW(hm, i, TRUE, &mi)) continue;
        DeskMenuItem item;
        item.id = mi.wID;
        item.sub = mi.hSubMenu;
        item.sub_pos = i;
        item.sep = (mi.fType & MFT_SEPARATOR) != 0;
        item.disabled = (mi.fState & (MF_DISABLED | MF_GRAYED)) != 0;
        item.checked = (mi.fState & MF_CHECKED) != 0;
        item.radio = (mi.fType & MFT_RADIOCHECK) != 0;
        if (item.sep) {
            if (!out.empty() && !out.back().sep) {
                item.label.clear();
                out.push_back(std::move(item));
            }
            continue;
        }
        item.label = clean_menu_label(buf, &item.shortcut);
        if (item.label.empty() && !item.sub) continue;
        out.push_back(std::move(item));
    }
    while (!out.empty() && out.back().sep) out.pop_back();
}

void populate_submenu(DeskShellMenu& sm, DeskMenuItem& item)
{
    if (item.populated || !item.sub) return;
    sm.init_popup(item.sub, item.sub_pos);
    parse_hmnu(item.sub, item.children);
    item.populated = true;
}

bool label_is(const std::wstring& a, const wchar_t* b)
{
    return _wcsicmp(a.c_str(), b) == 0;
}
bool label_starts(const std::wstring& a, const wchar_t* b)
{
    const size_t n = wcslen(b);
    return a.size() >= n && _wcsnicmp(a.c_str(), b, n) == 0;
}
bool label_has(const std::wstring& a, const wchar_t* b)
{
    return !a.empty() && StrStrIW(a.c_str(), b) != nullptr;
}

void filter_cross_explorer_entries(std::vector<DeskMenuItem>& items)
{
    items.erase(std::remove_if(items.begin(), items.end(),
                               [](const DeskMenuItem& it) {
                                   return !it.sep && core::is_cross_explorer_entry_label(it.label);
                               }),
                items.end());
    // Collapse separators left adjacent after removals.
    for (size_t i = 0; i < items.size();) {
        if (items[i].sep && (i == 0 || items[i - 1].sep || i + 1 == items.size()))
            items.erase(items.begin() + static_cast<long long>(i));
        else
            ++i;
    }
}

void trim_desk_separators(std::vector<DeskMenuItem>& items)
{
    while (!items.empty() && items.front().sep)
        items.erase(items.begin());
    while (!items.empty() && items.back().sep)
        items.pop_back();
}

int icon_kind_for_label(const std::wstring& label)
{
    if (label_starts(label, L"View") || label_starts(label, L"Group")) return 1;
    if (label_starts(label, L"Sort")) return 2;
    if (label_starts(label, L"Refresh")) return 3;
    if (label_starts(label, L"Undo")) return 4;
    if (label_starts(label, L"New")) return 5;
    if (label_starts(label, L"Open in Terminal")) return 6;
    if (label_starts(label, L"Display settings")) return 7;
    if (label_starts(label, L"Personalize")) return 8;
    if (label_starts(label, L"Next background") || label_starts(label, L"Next desktop background"))
        return 15;
    if (label.find(L"background") != std::wstring::npos) return 9;
    if (label_starts(label, L"Properties")) return 10;
    if (label_starts(label, L"Show more")) return 11;
    if (core::is_cross_explorer_entry_label(label))
        return 12;
    if (label_starts(label, L"Paste")) return 13;
    if (label_starts(label, L"AMD Software") || label_starts(label, L"Radeon")) return 14;
    if (label_starts(label, L"NVIDIA") || label.find(L"NVIDIA") != std::wstring::npos) return 24;
    if (label_starts(label, L"Intel")) return 25;
    if (label_starts(label, L"Open in Terminal")) return 6;
    if (label_starts(label, L"Extra large icons") || label_starts(label, L"Large icons")) return 16;
    if (label_starts(label, L"Medium icons")) return 17;
    if (label_starts(label, L"Small icons")) return 1;
    if (label_starts(label, L"List")) return 21;
    if (label_starts(label, L"Details")) return 22;
    if (label_starts(label, L"Tiles") || label_starts(label, L"Content")) return 23;
    if (label_starts(label, L"Auto arrange")) return 18;
    if (label_starts(label, L"Align icons")) return 19;
    if (label_starts(label, L"Show desktop icons")) return 20;
    if (label_is(label, L"Name") || label_is(label, L"Size") || label_is(label, L"Item type") ||
        label_starts(label, L"Date modified"))
        return 2;
    if (label_starts(label, L"Folder") || label_starts(label, L"Shortcut") ||
        label_starts(label, L"Text Document") || label_starts(label, L"Bitmap image") ||
        label_starts(label, L"Compressed") || label_starts(label, L"Rich Text"))
        return 5;
    return 0;
}

void clean_shortcut_label(std::wstring& base)
{
    for (wchar_t& c : base) {
        if (c == L'?' || c == L'_') c = L':';
    }
    while (!base.empty() && base.back() == L' ') base.pop_back();
}

// Detects GPU vendor control-panel Start Menu shortcuts (AMD / NVIDIA / Intel) so the
// desktop context menu carries the same vendor entry on any PC regardless of GPU vendor.
void find_amd_start_menu_shortcut()
{
    static bool searched = false;
    static DWORD last_search = 0;
    const bool any = !g_amd_shortcut.empty() || !g_nvidia_shortcut.empty() || !g_intel_shortcut.empty();
    if (searched && (any || GetTickCount() - last_search < 30000))
        return;
    searched = true;
    last_search = GetTickCount();
    g_amd_shortcut.clear(); g_amd_label.clear();
    g_nvidia_shortcut.clear(); g_nvidia_label.clear();
    g_intel_shortcut.clear(); g_intel_label.clear();
    std::vector<std::pair<std::wstring, int>> dirs;
    wchar_t buf[32768]{};
    DWORD n = GetEnvironmentVariableW(L"ProgramData", buf, 32767);
    if (n > 0 && n < 32767)
        dirs.emplace_back(std::wstring(buf, n) + L"\\Microsoft\\Windows\\Start Menu\\Programs", 0);
    n = GetEnvironmentVariableW(L"APPDATA", buf, 32767);
    if (n > 0 && n < 32767)
        dirs.emplace_back(std::wstring(buf, n) + L"\\Microsoft\\Windows\\Start Menu\\Programs", 0);
    int nv_score = 0;
    int intel_score = 0;
    for (size_t di = 0; di < dirs.size() && di < 600; ++di) {
        const std::wstring dir = dirs[di].first;
        const int depth = dirs[di].second;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == 0 ||
                (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0)))
                continue;
            const std::wstring full = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (depth < 3)
                    dirs.emplace_back(full, depth + 1);
                continue;
            }
            std::wstring low = fd.cFileName;
            for (wchar_t& c : low) c = static_cast<wchar_t>(towlower(c));
            if (low.size() <= 4 || low.compare(low.size() - 4, 4, L".lnk") != 0)
                continue;
            std::wstring base(fd.cFileName);
            if (base.size() > 4) base.resize(base.size() - 4);
            std::wstring low_name = low.substr(0, low.size() - 4);
            if (low_name.find(L"amd software") != std::wstring::npos &&
                low_name.find(L"adrenalin") != std::wstring::npos) {
                if (g_amd_shortcut.empty()) {
                    g_amd_shortcut = full;
                    g_amd_label = L"AMD Software: Adrenalin Edition";
                }
            } else if (low_name.rfind(L"nvidia", 0) == 0) {
                int score = 0;
                if (low_name.find(L"control panel") != std::wstring::npos) score = 2;
                else if (low_name.find(L"nvidia app") != std::wstring::npos) score = 1;
                if (score > nv_score) {
                    nv_score = score;
                    g_nvidia_shortcut = full;
                    clean_shortcut_label(base);
                    g_nvidia_label = base;
                }
            } else if (low_name.find(L"intel") != std::wstring::npos) {
                int score = 0;
                if (low_name.find(L"graphics command center") != std::wstring::npos) score = 2;
                else if (low_name.find(L"arc control") != std::wstring::npos) score = 1;
                if (score > intel_score) {
                    intel_score = score;
                    g_intel_shortcut = full;
                    clean_shortcut_label(base);
                    g_intel_label = base;
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}

// ---- GDI+ drawing helpers ----
void ensure_gdiplus()
{
    static ULONG_PTR token = 0;
    if (!token) {
        gp::GdiplusStartupInput in;
        gp::GdiplusStartup(&token, &in, nullptr);
    }
}

void fill_round(gp::Graphics& g, float x, float y, float w, float h, float r, const gp::Color& c)
{
    gp::SolidBrush b(c);
    gp::GraphicsPath path;
    const float d = std::min(r * 2.0f, std::min(w, h));
    if (d <= 0.5f) {
        path.AddRectangle(gp::RectF(x, y, w, h));
    } else {
        path.AddArc(x, y, d, d, 180, 90);
        path.AddArc(x + w - d, y, d, d, 270, 90);
        path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
        path.AddArc(x, y + h - d, d, d, 90, 90);
        path.CloseFigure();
    }
    g.FillPath(&b, &path);
}
void stroke_round(gp::Graphics& g, float x, float y, float w, float h, float r, const gp::Color& c, float sw)
{
    gp::Pen p(c, sw);
    gp::GraphicsPath path;
    const float d = std::min(r * 2.0f, std::min(w, h));
    if (d <= 0.5f) {
        path.AddRectangle(gp::RectF(x, y, w, h));
    } else {
        path.AddArc(x, y, d, d, 180, 90);
        path.AddArc(x + w - d, y, d, d, 270, 90);
        path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
        path.AddArc(x, y + h - d, d, d, 90, 90);
        path.CloseFigure();
    }
    g.DrawPath(&p, &path);
}

void draw_menu_icon(gp::Graphics& g, int kind, float cx, float cy, float S, const gp::Color& col,
                    const gp::Color& accent, bool dark)
{
    const float u = S / 16.0f;
    auto X = [&](float p) { return cx + (p - 8.0f) * u; };
    auto Y = [&](float p) { return cy + (p - 8.0f) * u; };
    gp::Pen pen(col, 1.15f * u);
    pen.SetStartCap(gp::LineCapRound);
    pen.SetEndCap(gp::LineCapRound);
    pen.SetLineJoin(gp::LineJoinRound);
    gp::Pen ap(accent, 1.3f * u);
    ap.SetStartCap(gp::LineCapRound);
    ap.SetEndCap(gp::LineCapRound);
    ap.SetLineJoin(gp::LineJoinRound);
    auto line = [&](const gp::Pen& p, float x1, float y1, float x2, float y2) {
        g.DrawLine(&p, X(x1), Y(y1), X(x2), Y(y2));
    };
    auto rect = [&](gp::Pen& p, float x, float y, float w, float h) {
        g.DrawRectangle(&p, X(x), Y(y), w * u, h * u);
    };
    auto rrect = [&](gp::Pen& p, float x, float y, float w, float h, float r) {
        gp::GraphicsPath path;
        const float d = std::min(r * 2.0f, std::min(w, h)) * u;
        const float x0 = X(x), y0 = Y(y), ww = w * u, hh = h * u;
        if (d <= 0.5f) {
            path.AddRectangle(gp::RectF(x0, y0, ww, hh));
        } else {
            path.AddArc(x0, y0, d, d, 180, 90);
            path.AddArc(x0 + ww - d, y0, d, d, 270, 90);
            path.AddArc(x0 + ww - d, y0 + hh - d, d, d, 0, 90);
            path.AddArc(x0, y0 + hh - d, d, d, 90, 90);
            path.CloseFigure();
        }
        g.DrawPath(&p, &path);
    };
    switch (kind) {
    case 1: {  // View / Small icons: four rounded squares
        gp::Pen p(col, 1.15f * u);
        for (int r = 0; r < 2; ++r)
            for (int c = 0; c < 2; ++c)
                rrect(p, 2.7f + c * 6.2f, 2.7f + r * 6.2f, 4.4f, 4.4f, 1.0f);
        break;
    }
    case 2: {  // Sort: up arrow + accent down arrow
        line(pen, 5.0f, 13.0f, 5.0f, 3.0f);
        line(pen, 2.4f, 5.6f, 5.0f, 3.0f);
        line(pen, 7.6f, 5.6f, 5.0f, 3.0f);
        line(ap, 11.0f, 3.0f, 11.0f, 13.0f);
        line(ap, 8.4f, 10.4f, 11.0f, 13.0f);
        line(ap, 13.6f, 10.4f, 11.0f, 13.0f);
        break;
    }
    case 3: {  // Refresh arc
        g.DrawArc(&pen, X(2.2f), Y(2.8f), 11.6f * u, 11.2f * u, -50.0f, 285.0f);
        line(pen, 11.0f, 2.3f, 13.4f, 5.0f);
        line(pen, 13.4f, 5.0f, 10.2f, 5.1f);
        break;
    }
    case 4: {  // Undo Delete curved arrow (accent like Win11)
        gp::Pen p(accent, 1.6f * u);
        p.SetStartCap(gp::LineCapRound);
        p.SetEndCap(gp::LineCapRound);
        g.DrawArc(&p, X(3.0f), Y(5.0f), 9.4f * u, 6.4f * u, 190.0f, 170.0f);
        line(p, 3.0f, 5.5f, 3.0f, 10.0f);
        line(p, 3.0f, 5.5f, 7.2f, 6.0f);
        break;
    }
    case 5: {  // New: circle plus
        g.DrawEllipse(&pen, X(2.5f), Y(2.5f), 11.0f * u, 11.0f * u);
        line(ap, 8.0f, 5.2f, 8.0f, 10.8f);
        line(ap, 5.2f, 8.0f, 10.8f, 8.0f);
        break;
    }
    case 6: {  // Terminal: filled dark tile with white prompt + accent underscore
        fill_round(g, X(1.5f), Y(2.6f), 13.0f * u, 10.8f * u, 1.4f * u, col);
        gp::Pen wp(dark ? gp::Color(255, 32, 32, 32) : gp::Color(255, 252, 252, 252), 1.5f * u);
        wp.SetStartCap(gp::LineCapRound);
        wp.SetEndCap(gp::LineCapRound);
        line(wp, 3.8f, 6.2f, 6.3f, 8.0f);
        line(wp, 6.3f, 8.0f, 3.8f, 9.8f);
        line(ap, 8.6f, 10.0f, 11.8f, 10.0f);
        break;
    }
    case 7: {  // Display + accent settings gear
        rect(pen, 1.8f, 2.6f, 12.4f, 8.4f);
        line(pen, 7.0f, 11.0f, 7.0f, 13.6f);
        line(pen, 4.4f, 13.6f, 9.6f, 13.6f);
        gp::SolidBrush ab(accent);
        g.FillEllipse(&ab, X(10.4f), Y(9.6f), 3.8f * u, 3.8f * u);
        line(ap, 12.3f, 9.8f, 12.3f, 13.2f);
        line(ap, 10.6f, 11.5f, 14.0f, 11.5f);
        break;
    }
    case 8: {  // Personalize: pencil
        line(pen, 3.2f, 12.8f, 11.2f, 4.8f);
        line(pen, 5.0f, 14.0f, 13.0f, 6.0f);
        line(pen, 11.2f, 4.8f, 13.0f, 6.0f);
        line(ap, 3.2f, 12.8f, 5.0f, 14.0f);
        line(ap, 2.4f, 13.6f, 3.2f, 12.8f);
        break;
    }
    case 9: {  // Background image
        rect(pen, 1.8f, 2.8f, 12.4f, 10.4f);
        line(pen, 2.6f, 11.4f, 6.0f, 7.8f);
        line(pen, 6.0f, 7.8f, 8.4f, 10.2f);
        line(pen, 8.4f, 10.2f, 10.4f, 8.4f);
        line(pen, 10.4f, 8.4f, 14.0f, 12.0f);
        gp::SolidBrush ab(accent);
        g.FillEllipse(&ab, X(10.4f), Y(4.6f), 2.4f * u, 2.4f * u);
        break;
    }
    case 10: {  // Properties wrench/gear
        g.DrawEllipse(&pen, X(2.8f), Y(2.8f), 9.0f * u, 9.0f * u);
        gp::SolidBrush ab(accent);
        g.FillEllipse(&ab, X(6.8f), Y(6.8f), 2.4f * u, 2.4f * u);
        line(pen, 10.4f, 10.4f, 13.6f, 13.6f);
        break;
    }
    case 11: {  // Show more options
        rect(pen, 2.4f, 4.8f, 8.8f, 8.8f);
        line(pen, 6.4f, 2.8f, 12.8f, 2.8f);
        line(pen, 13.2f, 3.2f, 13.2f, 9.6f);
        line(ap, 9.4f, 9.4f, 13.2f, 5.6f);
        line(ap, 10.0f, 5.6f, 13.2f, 5.6f);
        line(ap, 13.2f, 5.6f, 13.2f, 8.8f);
        break;
    }
    case 12: {  // Folder (Open in LightExplorer)
        gp::GraphicsPath fp;
        fp.AddLine(X(1.8f), Y(4.5f), X(6.0f), Y(4.5f));
        fp.AddLine(X(6.0f), Y(4.5f), X(7.2f), Y(6.0f));
        fp.AddLine(X(7.2f), Y(6.0f), X(14.2f), Y(6.0f));
        fp.AddLine(X(14.2f), Y(6.0f), X(13.2f), Y(13.2f));
        fp.AddLine(X(13.2f), Y(13.2f), X(1.8f), Y(13.2f));
        fp.CloseFigure();
        g.DrawPath(&pen, &fp);
        line(ap, 8.0f, 9.6f, 11.2f, 9.6f);
        break;
    }
    case 13: {  // Paste
        rect(pen, 3.4f, 3.0f, 9.2f, 11.0f);
        rect(pen, 6.0f, 1.8f, 4.0f, 2.6f);
        break;
    }
    case 15: {  // Next background: image frame + accent play triangle
        rect(pen, 1.8f, 2.8f, 12.4f, 10.4f);
        line(pen, 2.6f, 11.4f, 5.8f, 7.9f);
        line(pen, 5.8f, 7.9f, 8.2f, 10.2f);
        line(pen, 8.2f, 10.2f, 10.2f, 8.4f);
        line(pen, 10.2f, 8.4f, 14.0f, 12.0f);
        gp::SolidBrush ab(accent);
        gp::PointF tri[3] = { gp::PointF(X(2.8f), Y(5.2f)), gp::PointF(X(2.8f), Y(8.8f)),
                              gp::PointF(X(5.8f), Y(7.0f)) };
        g.FillPolygon(&ab, tri, 3);
        break;
    }
    case 16: {  // Extra large icons: rounded display + centered stand bar
        rrect(pen, 2.6f, 2.6f, 10.8f, 8.2f, 1.5f);
        line(pen, 6.0f, 13.0f, 10.0f, 13.0f);
        break;
    }
    case 17: {  // Medium icons: display + two caption lines
        rrect(pen, 2.8f, 2.4f, 10.4f, 7.4f, 1.4f);
        line(pen, 4.8f, 11.8f, 11.2f, 11.8f);
        line(pen, 4.8f, 13.9f, 9.8f, 13.9f);
        break;
    }
    case 18: {  // Auto arrange icons: rounded frame with accent lightning bolt
        rrect(pen, 2.6f, 2.6f, 10.8f, 10.8f, 1.6f);
        gp::SolidBrush ab(accent);
        gp::PointF bolt[6] = { gp::PointF(X(9.1f), Y(4.3f)), gp::PointF(X(5.6f), Y(8.7f)),
                               gp::PointF(X(7.8f), Y(8.7f)), gp::PointF(X(6.9f), Y(11.7f)),
                               gp::PointF(X(10.4f), Y(7.3f)), gp::PointF(X(8.2f), Y(7.3f)) };
        g.FillPolygon(&ab, bolt, 6);
        break;
    }
    case 19: {  // Align icons to grid: accent crop L + rounded square
        gp::Pen bp(accent, 1.3f * u);
        bp.SetStartCap(gp::LineCapRound);
        bp.SetEndCap(gp::LineCapRound);
        line(bp, 4.8f, 2.4f, 4.8f, 8.2f);
        line(bp, 4.8f, 8.2f, 10.6f, 8.2f);
        rrect(pen, 6.0f, 5.8f, 7.0f, 7.0f, 1.3f);
        break;
    }
    case 20: {  // Show desktop icons: rounded monitor with accent circle
        rrect(pen, 2.5f, 2.8f, 11.0f, 8.6f, 1.5f);
        line(pen, 6.0f, 13.3f, 10.0f, 13.3f);
        gp::SolidBrush ab(accent);
        g.FillEllipse(&ab, X(5.9f), Y(5.3f), 4.2f * u, 4.2f * u);
        break;
    }
    case 21: {  // List: bullets + lines
        for (int i = 0; i < 3; ++i) {
            const float yy = 4.8f + i * 3.4f;
            gp::SolidBrush b(col);
            g.FillEllipse(&b, X(2.5f), Y(yy - 0.8f), 1.8f * u, 1.8f * u);
            line(pen, 5.8f, yy, 13.4f, yy);
        }
        break;
    }
    case 22: {  // Details: header line + rows
        line(pen, 2.6f, 4.4f, 13.4f, 4.4f);
        line(pen, 2.6f, 8.0f, 13.4f, 8.0f);
        line(pen, 2.6f, 11.4f, 13.4f, 11.4f);
        line(ap, 6.2f, 5.6f, 6.2f, 10.2f);
        break;
    }
    case 23: {  // Tiles/Content: picture card
        rect(pen, 2.0f, 3.4f, 12.0f, 9.2f);
        line(pen, 2.8f, 11.2f, 6.0f, 7.8f);
        line(pen, 6.0f, 7.8f, 8.4f, 10.0f);
        line(pen, 8.4f, 10.0f, 10.2f, 8.2f);
        line(pen, 10.2f, 8.2f, 13.6f, 11.6f);
        gp::SolidBrush ab(accent);
        g.FillEllipse(&ab, X(10.2f), Y(5.0f), 2.4f * u, 2.4f * u);
        break;
    }
    case 14: {  // AMD Software (red tile with white arrow)
        fill_round(g, X(1.2f), Y(1.2f), 13.6f * u, 13.6f * u, 0.6f * u,
                   gp::Color(255, 200, 30, 45));
        gp::Pen wp(gp::Color(255, 255, 255, 255), 1.8f * u);
        wp.SetStartCap(gp::LineCapRound);
        wp.SetEndCap(gp::LineCapRound);
        g.DrawLine(&wp, X(4.2f), Y(11.2f), X(11.8f), Y(4.2f));
        g.DrawLine(&wp, X(6.6f), Y(4.2f), X(11.8f), Y(4.2f));
        g.DrawLine(&wp, X(11.8f), Y(4.2f), X(11.8f), Y(9.4f));
        g.DrawLine(&wp, X(4.6f), Y(7.4f), X(4.6f), Y(11.0f));
        g.DrawLine(&wp, X(4.6f), Y(11.0f), X(8.2f), Y(11.0f));
        break;
    }
    case 24: {  // NVIDIA (green tile with white eye swirl)
        fill_round(g, X(1.2f), Y(1.2f), 13.6f * u, 13.6f * u, 1.6f * u,
                   gp::Color(255, 60, 160, 60));
        gp::Pen wp(gp::Color(255, 255, 255, 255), 1.5f * u);
        wp.SetStartCap(gp::LineCapRound);
        wp.SetEndCap(gp::LineCapRound);
        g.DrawArc(&wp, X(2.8f), Y(4.6f), 10.4f * u, 7.0f * u, 180.0f, 180.0f);
        g.DrawArc(&wp, X(5.2f), Y(5.8f), 5.6f * u, 4.6f * u, 140.0f, 260.0f);
        g.DrawLine(&wp, X(5.0f), Y(8.2f), X(11.0f), Y(8.2f));
        break;
    }
    case 25: {  // Intel (blue tile with white i)
        fill_round(g, X(1.2f), Y(1.2f), 13.6f * u, 13.6f * u, 1.6f * u,
                   gp::Color(255, 0, 130, 200));
        gp::Pen wp(gp::Color(255, 255, 255, 255), 1.7f * u);
        wp.SetStartCap(gp::LineCapRound);
        wp.SetEndCap(gp::LineCapRound);
        g.DrawLine(&wp, X(7.8f), Y(6.4f), X(7.8f), Y(11.4f));
        g.DrawLine(&wp, X(6.2f), Y(11.4f), X(9.4f), Y(11.4f));
        gp::SolidBrush wb(gp::Color(255, 255, 255, 255));
        g.FillEllipse(&wb, X(7.1f), Y(3.8f), 1.5f * u, 1.5f * u);
        break;
    }
    default: {  // Generic dot/square
        gp::SolidBrush b(col);
        g.FillEllipse(&b, X(5.5f), Y(5.5f), 5.0f * u, 5.0f * u);
        break;
    }
    }
    (void)dark;
}

enum class DeskPanelStyle { ModernRoot, Flyout, ClassicRoot, ClassicFlyout };

gp::Bitmap* premultiply_icon_bitmap(gp::Bitmap* src)
{
    if (!src || src->GetLastStatus() != gp::Ok)
        return nullptr;
    const int w = static_cast<int>(src->GetWidth());
    const int h = static_cast<int>(src->GetHeight());
    if (w <= 0 || h <= 0)
        return nullptr;
    gp::Bitmap* dst = new gp::Bitmap(w, h, PixelFormat32bppPARGB);
    if (!dst || dst->GetLastStatus() != gp::Ok) {
        delete dst;
        return nullptr;
    }
    gp::Rect rc(0, 0, w, h);
    gp::BitmapData sd{}, dd{};
    if (src->LockBits(&rc, gp::ImageLockModeRead, PixelFormat32bppARGB, &sd) != gp::Ok) {
        delete dst;
        return nullptr;
    }
    if (dst->LockBits(&rc, gp::ImageLockModeWrite, PixelFormat32bppPARGB, &dd) != gp::Ok) {
        src->UnlockBits(&sd);
        delete dst;
        return nullptr;
    }
    for (int y = 0; y < h; ++y) {
        const unsigned char* s = static_cast<const unsigned char*>(sd.Scan0) + y * sd.Stride;
        unsigned char* d = static_cast<unsigned char*>(dd.Scan0) + y * dd.Stride;
        for (int x = 0; x < w; ++x) {
            const unsigned a = s[x * 4 + 3];
            d[x * 4 + 0] = static_cast<unsigned char>(s[x * 4 + 0] * a / 255);
            d[x * 4 + 1] = static_cast<unsigned char>(s[x * 4 + 1] * a / 255);
            d[x * 4 + 2] = static_cast<unsigned char>(s[x * 4 + 2] * a / 255);
            d[x * 4 + 3] = static_cast<unsigned char>(a);
        }
    }
    dst->UnlockBits(&dd);
    src->UnlockBits(&sd);
    return dst;
}

int icon_size_index_for(float S)
{
    const int target = static_cast<int>(std::lround(16.0f * S));
    if (target <= 16) return 0;
    if (target <= 20) return 1;
    if (target <= 24) return 2;
    return 3;
}

int new_icon_slot_for_label(const std::wstring& label)
{
    if (label_has(label, L"compress") || label_has(label, L"zip") || label_has(label, L"archive")) return 7;
    if (label_has(label, L"shortcut")) return 1;
    if (label_has(label, L"bitmap") || label_has(label, L"image")) return 3;
    if (label_has(label, L"word")) return 4;
    if (label_has(label, L"powerpoint")) return 5;
    if (label_has(label, L"excel")) return 6;
    if (label_has(label, L"access") || label_has(label, L"database")) return 8;
    if (label_has(label, L"text") || label_has(label, L"rich") || label_has(label, L"document")) return 2;
    if (label_has(label, L"folder") || label_has(label, L"library")) return 0;
    return -1;
}

enum ViewAssetSlot {
    VA_EXTRA_LARGE = 0, VA_LARGE = 1, VA_MEDIUM = 2, VA_SMALL = 3, VA_LIST = 4,
    VA_DETAILS = 5, VA_TILES = 6, VA_CONTENT = 7, VA_AUTO_ARRANGE = 8,
    VA_ALIGN_GRID = 9, VA_SHOW_ICONS = 10, VA_DETAILS_PANE = 11, VA_PREVIEW_PANE = 12,
    VA_CHECK = 13, VA_RADIO = 14, VA_SORT = 15, VA_GROUP = 16, VA_REFRESH = 17,
    VA_NEW = 18, VA_MORE_OPTIONS = 19, VA_COLLAPSE = 20, VA_EXPAND = 21,
    VA_DISPLAY = 22, VA_PERSONALIZE = 23, VA_NETWORK = 24, VA_GPU = 25,
    VA_TERMINAL = 26, VA_WALLPAPER = 27, VA_NEXT_WALLPAPER = 28, VA_WRENCH = 29,
};

int view_asset_resource_id(int slot, int size_idx, bool dark)
{
    return 3000 + (dark ? 1 : 0) * 120 + slot * 4 + size_idx;
}

int flyout_icon_asset_id(const std::wstring& label, bool dark, int size_idx)
{
    int slot = -1;
    if (label_starts(label, L"Extra large icons")) slot = VA_EXTRA_LARGE;
    else if (label_starts(label, L"Large icons")) slot = VA_LARGE;
    else if (label_starts(label, L"Medium icons")) slot = VA_MEDIUM;
    else if (label_starts(label, L"Small icons")) slot = VA_SMALL;
    else if (label_is(label, L"List")) slot = VA_LIST;
    else if (label_starts(label, L"Details pane")) slot = VA_DETAILS_PANE;
    else if (label_starts(label, L"Preview pane")) slot = VA_PREVIEW_PANE;
    else if (label_is(label, L"Details")) slot = VA_DETAILS;
    else if (label_is(label, L"Tiles")) slot = VA_TILES;
    else if (label_is(label, L"Content")) slot = VA_CONTENT;
    else if (label_starts(label, L"Auto arrange")) slot = VA_AUTO_ARRANGE;
    else if (label_starts(label, L"Align icons")) slot = VA_ALIGN_GRID;
    else if (label_starts(label, L"Show desktop icons")) slot = VA_SHOW_ICONS;
    return slot >= 0 ? view_asset_resource_id(slot, size_idx, dark) : -1;
}

int root_icon_asset_id(const std::wstring& label, bool dark, int size_idx)
{
    if (core::is_cross_explorer_entry_label(label))
        return 2000 + size_idx;  // new/folder asset
    int slot = -1;
    if (label_is(label, L"View")) slot = VA_SMALL;
    else if (label_starts(label, L"Sort by")) slot = VA_SORT;
    else if (label_starts(label, L"Group by")) slot = VA_GROUP;
    else if (label_starts(label, L"Refresh")) slot = VA_REFRESH;
    else if (label_is(label, L"New")) slot = VA_NEW;
    else if (label_starts(label, L"Next background") || label_starts(label, L"Next desktop background"))
        slot = VA_NEXT_WALLPAPER;
    else if (label_has(label, L"background")) slot = VA_WALLPAPER;
    else if (label_starts(label, L"Display settings")) slot = VA_DISPLAY;
    else if (label_starts(label, L"Personalize")) slot = VA_PERSONALIZE;
    else if (label_starts(label, L"Open in Terminal")) slot = VA_TERMINAL;
    else if (label_starts(label, L"Show more")) slot = VA_MORE_OPTIONS;
    else if (label_starts(label, L"Properties")) slot = VA_WRENCH;
    else if (label_has(label, L"amd") || label_has(label, L"radeon") || label_has(label, L"nvidia") ||
             label_has(label, L"intel"))
        slot = VA_GPU;
    return slot >= 0 ? view_asset_resource_id(slot, size_idx, dark) : -1;
}

HINSTANCE hook_module_instance()
{
    static HINSTANCE inst = nullptr;
    if (!inst) {
        HMODULE mod = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&hook_module_instance), &mod))
            inst = mod;
    }
    return inst;
}

gp::Bitmap* hook_asset_bitmap(int resource_id)
{
    static std::unordered_map<int, gp::Bitmap*> cache;
    auto it = cache.find(resource_id);
    if (it != cache.end()) return it->second;
    gp::Bitmap* bmp = nullptr;
    HINSTANCE inst = hook_module_instance();
    if (inst) {
        HRSRC res = FindResourceW(inst, MAKEINTRESOURCEW(resource_id), RT_RCDATA);
        if (res) {
            const DWORD size = SizeofResource(inst, res);
            HGLOBAL handle = LoadResource(inst, res);
            const void* data = handle ? LockResource(handle) : nullptr;
            if (data && size > 0) {
                IStream* stream = SHCreateMemStream(static_cast<const BYTE*>(data), size);
                gp::Bitmap* raw = stream ? gp::Bitmap::FromStream(stream, FALSE) : nullptr;
                if (stream) stream->Release();
                bmp = premultiply_icon_bitmap(raw);
                delete raw;
                if (bmp && bmp->GetLastStatus() != gp::Ok) {
                    delete bmp;
                    bmp = nullptr;
                }
            }
        }
    }
    cache[resource_id] = bmp;
    return bmp;
}

gp::Bitmap* shell_icon_for_label(const std::wstring& label)
{
    static std::unordered_map<std::wstring, gp::Bitmap*> cache;
    std::wstring low = label;
    for (wchar_t& c : low) c = static_cast<wchar_t>(towlower(c));
    auto has = [&](const wchar_t* s) { return low.find(s) != std::wstring::npos; };
    std::wstring sample = L"x.dat";
    UINT attrs = FILE_ATTRIBUTE_NORMAL;
    if (has(L"folder") || has(L"library")) {
        sample = L"folder"; attrs = FILE_ATTRIBUTE_DIRECTORY;
    } else if (has(L"shortcut")) {
        sample = L"x.lnk";
    } else if (has(L"text")) {
        sample = L"x.txt";
    } else if (has(L"word")) {
        sample = L"x.docx";
    } else if (has(L"excel")) {
        sample = L"x.xlsx";
    } else if (has(L"powerpoint")) {
        sample = L"x.pptx";
    } else if (has(L"bitmap") || has(L"image")) {
        sample = L"x.bmp";
    } else if (has(L"compress") || has(L"zip")) {
        sample = L"x.zip";
    } else if (has(L"rich")) {
        sample = L"x.rtf";
    } else if (has(L"contact")) {
        sample = L"x.contact";
    } else if (has(L"journal")) {
        sample = L"x.jnt";
    } else if (has(L"light")) {
        sample = L"x.exe";
    }
    const std::wstring key = sample + L"|" + std::to_wstring(attrs);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    SHFILEINFOW sfi{};
    gp::Bitmap* bmp = nullptr;
    if (SHGetFileInfoW(sample.c_str(), attrs, &sfi, sizeof(sfi),
                       SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES) && sfi.hIcon) {
        // Use the 32 px shell icon and premultiply its alpha so downscaling to the menu size
        // (16 logical px, DPI scaled) never pulls black fringes from transparent pixels.
        gp::Bitmap* raw = gp::Bitmap::FromHICON(sfi.hIcon);
        DestroyIcon(sfi.hIcon);
        bmp = premultiply_icon_bitmap(raw);
        delete raw;
        if (bmp && bmp->GetLastStatus() != gp::Ok) { delete bmp; bmp = nullptr; }
    }
    cache[key] = bmp;
    return bmp;
}

struct DeskPanel {
    std::vector<DeskMenuItem> items;
    int x = 0, y = 0, w = 0, h = 0;
    int hover = -1;
    int open_sub = -1;
    int parent_row = -1;      // parent panel row that opened this submenu (-1 for root)
    std::vector<int> row_y;   // relative to panel y
    std::vector<int> row_h;
    // Style metrics copied from the in-app folder context menu (MenuStyle).
    DeskPanelStyle style = DeskPanelStyle::ModernRoot;
    int style_width = 326;
    int row_h_logical = 32;
    int sep_h_logical = 9;
    int pad_top_logical = 4;
    int pad_bottom_logical = 4;
    int icon_x_logical = 24;       // icon center from panel left (0 = no icons)
    int icon_size_logical = 16;
    int text_x_logical = 42;
    int chevron_right_logical = 20;
    int sep_inset_logical = 4;
    int shortcut_x_logical = 243;  // left-anchored shortcut column (modern root only)
    int mark_x_logical = 0;        // bullet/check center (flyouts)
    bool full_sep = false;
    bool show_icons = true;
    bool shell_icons = false;
    bool bullet_marks = true;
    bool bullet_style = true;
};

struct DeskMenuSession;

HWND g_menu_wnd = nullptr;
DeskMenuSession* g_session = nullptr;

struct DeskMenuSession {
    HWND hwnd = nullptr;
    float S = 1.0f;
    bool dark = false;
    bool done = false;
    int outcome = -1;  // -1 cancel, 0 show more options (native), 1 invoked/closed
    bool invoking = false;
    RECT work{};
    POINT click_pt{};
    gp::PointF origin{};
    SIZE win_size{};
    std::vector<DeskPanel> panels;
    std::vector<DeskMenuItem> curated;
    const std::vector<DeskMenuItem>* raw_root = nullptr;
    bool classic = false;
    DeskShellMenu* shell = nullptr;
    HWND owner = nullptr;
    HMENU root_menu = nullptr;
    std::wstring target_folder;  // Desktop folder / My PC shell path for the opposite entry
    core::MenuOrigin menu_origin = core::MenuOrigin::WindowsExplorer;

    // Root modern context menu palette (theme.cpp menu_modern_* exact values).
    gp::Color col_text{255, 26, 26, 26};
    gp::Color col_text_dis{255, 160, 160, 160};
    gp::Color col_icon{255, 26, 26, 26};
    gp::Color col_accent{255, 0, 120, 215};
    gp::Color col_bg{255, 252, 252, 252};
    gp::Color col_border{255, 237, 237, 237};
    gp::Color col_hover{255, 242, 242, 242};
    gp::Color col_sep{255, 237, 237, 237};
    gp::Color col_shortcut{255, 96, 94, 94};
    gp::Color col_chev{255, 96, 94, 94};
    // Flyout submenu palette (theme.cpp menu_bg/menu_border/menu_hover/menu_sep/menu_chevron).
    gp::Color fly_bg{255, 250, 250, 250};
    gp::Color fly_border{255, 228, 228, 228};
    gp::Color fly_hover{255, 241, 241, 241};
    gp::Color fly_sep{255, 238, 238, 238};
    gp::Color fly_text{255, 26, 26, 26};
    gp::Color fly_disabled{255, 160, 160, 160};
    gp::Color fly_chev{255, 160, 160, 160};
    // Classic shell palette ("Show more options": Win11 classic context menu).
    gp::Color cls_bg{255, 249, 249, 249};
    gp::Color cls_border{255, 229, 229, 229};
    gp::Color cls_hover{255, 229, 229, 229};
    gp::Color cls_sep{255, 229, 229, 229};
    gp::Color cls_text{255, 0, 0, 0};
    gp::Color cls_disabled{255, 120, 120, 120};
    gp::Color cls_chev{255, 80, 80, 80};

    // Animation / hover timing (copied from the app: 150 ms ease-out root, 200 ms submenu dwell).
    bool animating = false;
    DWORD anim_start = 0;
    int anim_duration = 150;
    int pending_sub_panel = -1;
    int pending_sub_item = -1;
    DWORD pending_sub_since = 0;
    int pending_close_parent = -1;
    DWORD pending_close_since = 0;
    HBITMAP layered_dib = nullptr;
    HDC layered_dc = nullptr;
    unsigned char* layered_bits = nullptr;
    int layered_w = 0;
    int layered_h = 0;
    gp::Bitmap* frame_bmp = nullptr;
    int frame_w = 0;
    int frame_h = 0;
    ~DeskMenuSession()
    {
        release_layered();
        delete frame_bmp;
    }

    gp::FontFamily* family = nullptr;
    gp::FontFamily* family_fallback = nullptr;

    float text_w(gp::Graphics& g, const gp::Font& f, const std::wstring& s)
    {
        if (s.empty()) return 0.0f;
        gp::StringFormat fmt;
        fmt.SetFormatFlags(gp::StringFormatFlagsNoWrap | gp::StringFormatFlagsMeasureTrailingSpaces);
        fmt.SetHotkeyPrefix(gp::HotkeyPrefixNone);
        gp::RectF box;
        g.MeasureString(s.c_str(), static_cast<INT>(s.size()), &f, gp::PointF(0, 0), &fmt, &box);
        return box.Width;
    }

    void configure_panel(DeskPanel& p, bool root, const std::wstring& parent_label)
    {
        p.shell_icons = false;
        p.bullet_style = true;
        if (classic) {
            if (root) {
                p.style = DeskPanelStyle::ClassicRoot;
                p.style_width = 286;
                p.row_h_logical = 24;
                p.sep_h_logical = 7;
                p.pad_top_logical = 4;
                p.pad_bottom_logical = 4;
                p.icon_x_logical = 20;
                p.icon_size_logical = 16;
                p.text_x_logical = 38;
                p.chevron_right_logical = 14;
                p.sep_inset_logical = 8;
                p.shortcut_x_logical = 0;
                p.mark_x_logical = 0;
                p.full_sep = false;
                p.show_icons = true;
                p.bullet_marks = false;
                return;
            }
            p.style = DeskPanelStyle::ClassicFlyout;
            p.row_h_logical = 24;
            p.sep_h_logical = 7;
            p.pad_top_logical = 4;
            p.pad_bottom_logical = 4;
            p.sep_inset_logical = 8;
            p.full_sep = false;
            p.chevron_right_logical = 14;
            p.mark_x_logical = 0;
            p.icon_x_logical = 0;
            p.icon_size_logical = 16;
            p.text_x_logical = 38;
            p.show_icons = false;
            p.bullet_marks = false;
            if (label_is(parent_label, L"View")) {
                p.style_width = 210;
                p.mark_x_logical = 22;
                p.icon_x_logical = 44;
                p.text_x_logical = 64;
                p.show_icons = true;
                p.bullet_marks = true;
            } else if (label_is(parent_label, L"Sort by")) {
                p.style_width = 184;
                p.mark_x_logical = 22;
                p.text_x_logical = 44;
                p.bullet_marks = true;
            } else if (label_is(parent_label, L"Group by")) {
                p.style_width = 184;
                p.mark_x_logical = 22;
                p.text_x_logical = 44;
                p.bullet_marks = true;
            } else if (label_is(parent_label, L"New")) {
                p.style_width = 300;
                p.icon_x_logical = 20;
                p.text_x_logical = 40;
                p.show_icons = true;
                p.shell_icons = true;
            } else {
                p.style_width = 220;
            }
            return;
        }
        if (root) {
            p.style = DeskPanelStyle::ModernRoot;
            p.style_width = 326;
            p.row_h_logical = 32;
            p.sep_h_logical = 9;
            p.pad_top_logical = 4;
            p.pad_bottom_logical = 4;
            p.icon_x_logical = 24;
            p.icon_size_logical = 16;
            p.text_x_logical = 42;
            p.chevron_right_logical = 20;
            p.sep_inset_logical = 4;
            p.shortcut_x_logical = 243;
            p.mark_x_logical = 0;
            p.full_sep = false;
            p.show_icons = true;
            p.bullet_marks = true;
            return;
        }
        p.style = DeskPanelStyle::Flyout;
        p.row_h_logical = 32;
        p.sep_h_logical = 4;
        p.pad_top_logical = 2;
        p.pad_bottom_logical = 2;
        p.sep_inset_logical = 0;
        p.full_sep = true;
        p.chevron_right_logical = 12;
        p.mark_x_logical = 0;
        p.icon_x_logical = 0;
        p.icon_size_logical = 16;
        p.text_x_logical = 12;
        p.show_icons = false;
        p.bullet_marks = false;
        if (label_is(parent_label, L"View")) {
            p.style_width = 236;
            p.mark_x_logical = 21;
            p.icon_x_logical = 51;
            p.icon_size_logical = 16;
            p.text_x_logical = 71;
            p.chevron_right_logical = 22;
            p.show_icons = true;
            p.bullet_marks = true;
        } else if (label_is(parent_label, L"Sort by")) {
            p.style_width = 154;
            p.mark_x_logical = 20;
            p.text_x_logical = 43;
            p.chevron_right_logical = 22;
            p.bullet_marks = true;
        } else if (label_is(parent_label, L"Group by")) {
            p.style_width = 168;
            p.mark_x_logical = 21;
            p.text_x_logical = 44;
            p.chevron_right_logical = 22;
            p.bullet_marks = true;
            p.bullet_style = true;
        } else if (label_is(parent_label, L"New")) {
            p.style_width = 300;
            p.icon_x_logical = 23;
            p.icon_size_logical = 16;
            p.text_x_logical = 44;
            p.show_icons = true;
            p.shell_icons = true;
        } else {
            p.style_width = 180;
        }
    }

    void layout_panel(DeskPanel& p, bool root, const std::wstring& parent_label = {})
    {
        configure_panel(p, root, parent_label);
        p.w = static_cast<int>(std::lround(p.style_width * S));
        p.row_y.clear();
        p.row_h.clear();
        int y = static_cast<int>(std::lround(p.pad_top_logical * S));
        for (const auto& it : p.items) {
            const int ih = static_cast<int>(std::lround((it.sep ? p.sep_h_logical : p.row_h_logical) * S));
            p.row_y.push_back(y);
            p.row_h.push_back(ih);
            y += ih;
        }
        y += static_cast<int>(std::lround(p.pad_bottom_logical * S));
        p.h = y;
    }

    int row_at(const DeskPanel& p, int y) const
    {
        const int rel = y - p.y;
        for (size_t i = 0; i < p.row_y.size(); ++i) {
            if (rel >= p.row_y[i] && rel < p.row_y[i] + p.row_h[i])
                return static_cast<int>(i);
        }
        return -1;
    }

    void place_child(DeskPanel& child, const DeskPanel& parent, int parent_item_idx)
    {
        const int item_top = parent.y + parent.row_y[static_cast<size_t>(parent_item_idx)];
        // Never cover the parent panel: sit flush against its right edge, or flip left when
        // the right side has no room.
        int x = parent.x + parent.w;
        if (x + child.w > work.right) {
            const int flipped = parent.x - child.w;
            if (flipped >= work.left) {
                x = flipped;
            } else {
                const int space_right = static_cast<int>(work.right) - (parent.x + parent.w);
                const int space_left = parent.x - static_cast<int>(work.left);
                x = space_right >= space_left ? parent.x + parent.w : parent.x - child.w;
            }
        }
        x = std::clamp(x, static_cast<int>(work.left), std::max(static_cast<int>(work.left),
                                                                 static_cast<int>(work.right) - child.w));
        int y = item_top;
        if (y + child.h > work.bottom) y = work.bottom - child.h;
        y = std::clamp(y, static_cast<int>(work.top), std::max(static_cast<int>(work.top),
                                                               static_cast<int>(work.bottom) - child.h));
        child.x = x;
        child.y = y;
    }

    void render();
    void present(int alpha, int offset_y);
    void present_animated();
    void release_layered();
    void update_window_rect_and_paint();
    void open_submenu_for(int panel_idx, int item_idx);
    void open_classic_full_menu();
    void close_submenus_below(int keep_count);
    int close_target_at(POINT pt) const;
    void on_move(POINT pt);
    void on_click(POINT pt);
    void on_key(UINT vk);
    void finish(int out) { if (!done) { done = true; outcome = out; } }

    LRESULT wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg) {
        case WM_MOUSEMOVE: {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ClientToScreen(h, &pt);
            on_move(pt);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ClientToScreen(h, &pt);
            on_move(pt);
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ClientToScreen(h, &pt);
            on_click(pt);
            return 0;
        }
        case WM_RBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_MOUSEACTIVATE:
            if (msg == WM_MOUSEACTIVATE) return MA_ACTIVATE;
            finish(-1);
            return 0;
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        case WM_KEYDOWN:
            on_key(static_cast<UINT>(wp));
            return 0;
        case WM_CAPTURECHANGED:
            if (!invoking && !done) finish(-1);
            return 0;
        default:
            return DefWindowProcW(h, msg, wp, lp);
        }
    }
};

void DeskMenuSession::close_submenus_below(int keep_count)
{
    if (static_cast<int>(panels.size()) > keep_count) {
        panels.resize(static_cast<size_t>(keep_count));
        if (keep_count > 0) panels.back().open_sub = -1;
        update_window_rect_and_paint();
    }
}

int DeskMenuSession::close_target_at(POINT pt) const
{
    if (panels.size() <= 1)
        return -1;
    bool inside_any = false;
    for (const auto& p : panels) {
        if (pt.x >= p.x && pt.x < p.x + p.w && pt.y >= p.y && pt.y < p.y + p.h) {
            inside_any = true;
            break;
        }
    }
    if (!inside_any)
        return -1;  // leaving every menu never closes anything
    bool small[32]{};
    const size_t n = std::min<size_t>(panels.size(), 32);
    small[0] = true;
    for (size_t k = 1; k < n; ++k) {
        const DeskPanel& child = panels[k];
        const bool inside_child =
            pt.x >= child.x && pt.x < child.x + child.w && pt.y >= child.y && pt.y < child.y + child.h;
        bool on_origin_row = false;
        const DeskPanel& parent = panels[k - 1];
        if (pt.x >= parent.x && pt.x < parent.x + parent.w && pt.y >= parent.y && pt.y < parent.y + parent.h) {
            const int row = row_at(parent, pt.y);
            on_origin_row = row >= 0 && row == child.parent_row;
        }
        small[k] = inside_child || on_origin_row;
    }
    return core::submenu_close_parent_level(static_cast<int>(n), small);
}

void DeskMenuSession::open_submenu_for(int panel_idx, int item_idx)
{
    pending_sub_panel = -1;
    pending_sub_item = -1;
    if (panel_idx < 0 || panel_idx >= static_cast<int>(panels.size())) return;
    if (item_idx < 0 || item_idx >= static_cast<int>(panels[static_cast<size_t>(panel_idx)].items.size()))
        return;
    DeskPanel& parent = panels[static_cast<size_t>(panel_idx)];
    auto& item = parent.items[static_cast<size_t>(item_idx)];
    if (!item.sub || !shell) return;
    populate_submenu(*shell, item);
    std::vector<DeskMenuItem> children;
    for (auto& c : item.children) children.push_back(c);
    if (children.empty()) {
        if (parent.open_sub == item_idx) {
            parent.open_sub = -1;
            close_submenus_below(panel_idx + 1);
            pending_close_parent = -1;
        }
        return;
    }
    pending_close_parent = -1;
    panels.resize(static_cast<size_t>(panel_idx + 1));
    panels[static_cast<size_t>(panel_idx)].open_sub = item_idx;
    DeskPanel child;
    child.items = std::move(children);
    child.parent_row = item_idx;
    layout_panel(child, false, item.label);
    place_child(child, panels[static_cast<size_t>(panel_idx)], item_idx);
    panels.push_back(std::move(child));
    update_window_rect_and_paint();
}

void DeskMenuSession::open_classic_full_menu()
{
    if (!raw_root || raw_root->empty())
        return;
    pending_sub_panel = -1;
    pending_sub_item = -1;
    pending_close_parent = -1;
    classic = true;
    panels.clear();
    DeskPanel root;
    root.items = *raw_root;
    // Classic shell menu from raw cached items: remove any cross-Explorer entries and append
    // exactly one opposite entry before Properties when the unified toggle is ON.
    filter_cross_explorer_entries(root.items);
    if (show_in_explorer_entry_enabled()) {
        DeskMenuItem it;
        it.label = core::opposite_explorer_entry_label(menu_origin);
        it.id = menu_origin == core::MenuOrigin::LightExplorer ? kSyntheticOpenWE : kSyntheticOpenLE;
        auto pos = root.items.end();
        for (auto iter = root.items.begin(); iter != root.items.end(); ++iter) {
            if (!iter->sep && label_is(iter->label, L"Properties")) {
                pos = iter;
                break;
            }
        }
        root.items.insert(pos, std::move(it));
    }
    layout_panel(root, true);
    int x = click_pt.x;
    int y = click_pt.y;
    if (x + root.w > work.right) {
        const int flipped = click_pt.x - root.w;
        x = flipped >= work.left ? flipped : static_cast<int>(work.right) - root.w;
    }
    x = std::clamp(x, static_cast<int>(work.left),
                   std::max(static_cast<int>(work.left), static_cast<int>(work.right) - root.w));
    const int space_below = static_cast<int>(work.bottom) - click_pt.y;
    const int space_above = click_pt.y - static_cast<int>(work.top);
    if (space_below >= root.h)
        y = click_pt.y;
    else if (space_above >= root.h)
        y = click_pt.y - root.h;
    else if (space_above > space_below)
        y = work.top;
    else
        y = static_cast<int>(work.bottom) - root.h;
    y = std::clamp(y, static_cast<int>(work.top),
                   std::max(static_cast<int>(work.top), static_cast<int>(work.bottom) - root.h));
    root.x = x;
    root.y = y;
    panels.push_back(std::move(root));
    update_window_rect_and_paint();
}

void DeskMenuSession::on_move(POINT pt)
{
    int deepest = -1;
    for (int i = static_cast<int>(panels.size()) - 1; i >= 0; --i) {
        const auto& p = panels[static_cast<size_t>(i)];
        if (pt.x >= p.x && pt.x < p.x + p.w && pt.y >= p.y && pt.y < p.y + p.h) {
            deepest = i;
            break;
        }
    }
    if (deepest < 0) {
        // Outside every card: cancel pending timers, clear hover, keep open submenus.
        pending_sub_panel = -1;
        pending_sub_item = -1;
        pending_close_parent = -1;
        bool changed = false;
        for (auto& p : panels) {
            if (p.hover != -1) {
                p.hover = -1;
                changed = true;
            }
        }
        if (changed)
            update_window_rect_and_paint();
        return;
    }
    const int close_target = close_target_at(pt);
    if (close_target >= 0) {
        if (pending_close_parent != close_target) {
            pending_close_parent = close_target;
            pending_close_since = GetTickCount();
        }
    } else {
        pending_close_parent = -1;
    }
    DeskPanel& p = panels[static_cast<size_t>(deepest)];
    int idx = row_at(p, pt.y);
    if (idx >= 0) {
        const auto& it = p.items[static_cast<size_t>(idx)];
        if (it.sep || it.disabled) idx = -1;
    }
    bool changed = false;
    if (p.hover != idx) {
        p.hover = idx;
        changed = true;
    }
    for (int i = deepest + 1; i < static_cast<int>(panels.size()); ++i) {
        if (panels[static_cast<size_t>(i)].hover != -1) {
            panels[static_cast<size_t>(i)].hover = -1;
            changed = true;
        }
    }
    if (idx >= 0 && p.items[static_cast<size_t>(idx)].sub) {
        if (p.open_sub != idx) {
            if (pending_sub_panel != deepest || pending_sub_item != idx) {
                pending_sub_panel = deepest;
                pending_sub_item = idx;
                pending_sub_since = GetTickCount();
            }
        } else {
            pending_sub_panel = -1;
            pending_sub_item = -1;
        }
    } else {
        pending_sub_panel = -1;
        pending_sub_item = -1;
    }
    if (changed) update_window_rect_and_paint();
}

void DeskMenuSession::on_click(POINT pt)
{
    int deepest = -1;
    for (int i = static_cast<int>(panels.size()) - 1; i >= 0; --i) {
        const auto& p = panels[static_cast<size_t>(i)];
        if (pt.x >= p.x && pt.x < p.x + p.w && pt.y >= p.y && pt.y < p.y + p.h) {
            deepest = i;
            break;
        }
    }
    if (deepest < 0) { finish(-1); return; }
    DeskPanel& p = panels[static_cast<size_t>(deepest)];
    const int idx = row_at(p, pt.y);
    if (idx < 0) return;
    const auto& it = p.items[static_cast<size_t>(idx)];
    if (it.sep || it.disabled) return;
    if (it.sub) {
        if (p.open_sub != idx) open_submenu_for(deepest, idx);
        return;
    }
    const UINT id = it.id;
    if (id == kSyntheticShowMore) {
        if (raw_root && !raw_root->empty()) {
            open_classic_full_menu();
            return;
        }
        finish(0);
        return;
    }
    finish(1);
    if (id == kSyntheticOpenLE) {
        invoking = true;
        launch_light_explorer(core::light_explorer_launch_args_for_target(target_folder));
        return;
    }
    if (id == kSyntheticOpenWE) {
        invoking = true;
        open_in_windows_explorer(target_folder);
        return;
    }
    if (id == kSyntheticAmd) {
        invoking = true;
        if (!g_amd_shortcut.empty())
            ShellExecuteW(nullptr, L"open", g_amd_shortcut.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    if (id == kSyntheticNvidia) {
        invoking = true;
        if (!g_nvidia_shortcut.empty())
            ShellExecuteW(nullptr, L"open", g_nvidia_shortcut.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    if (id == kSyntheticIntel) {
        invoking = true;
        if (!g_intel_shortcut.empty())
            ShellExecuteW(nullptr, L"open", g_intel_shortcut.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    if (id == kSyntheticTerminal) {
        invoking = true;
        const std::wstring desk = desktop_path();
        const std::wstring wt_args = L"-d \"" + desk + L"\"";
        const HINSTANCE wt = ShellExecuteW(nullptr, L"open", L"wt.exe", wt_args.c_str(), nullptr,
                                           SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(wt) <= 32) {
            const std::wstring cmd_args = L"/k cd /d \"" + desk + L"\"";
            ShellExecuteW(nullptr, L"open", L"cmd.exe", cmd_args.c_str(), nullptr, SW_SHOWNORMAL);
        }
        return;
    }
    invoking = true;
    if (id == kSyntheticProperties) return;
    if (shell) shell->invoke(owner, id, click_pt);
}

void DeskMenuSession::on_key(UINT vk)
{
    pending_sub_panel = -1;
    pending_sub_item = -1;
    pending_close_parent = -1;
    if (vk == VK_ESCAPE) { finish(-1); return; }
    if (panels.empty()) return;
    DeskPanel& p = panels.back();
    const int n = static_cast<int>(p.items.size());
    auto move_hover = [&](int dir) {
        int start = p.hover;
        if (start < 0 || start >= n) start = dir > 0 ? -1 : n;
        int cur = start;
        for (int step = 0; step < n; ++step) {
            cur += dir;
            if (cur < 0) cur = n - 1;
            if (cur >= n) cur = 0;
            const auto& it = p.items[static_cast<size_t>(cur)];
            if (!it.sep && !it.disabled) {
                p.hover = cur;
                if (it.sub) open_submenu_for(static_cast<int>(panels.size()) - 1, cur);
                else if (static_cast<int>(panels.size()) > 1) {
                    // keep parent chain, close child only
                }
                update_window_rect_and_paint();
                return;
            }
        }
    };
    if (vk == VK_DOWN) { move_hover(1); return; }
    if (vk == VK_UP) { move_hover(-1); return; }
    if (vk == VK_RIGHT) {
        if (p.hover >= 0 && p.items[static_cast<size_t>(p.hover)].sub)
            open_submenu_for(static_cast<int>(panels.size()) - 1, p.hover);
        return;
    }
    if (vk == VK_LEFT) {
        if (panels.size() > 1) {
            panels.pop_back();
            panels.back().open_sub = -1;
            update_window_rect_and_paint();
        }
        return;
    }
    if (vk == VK_RETURN || vk == VK_SPACE) {
        if (p.hover >= 0) {
            const RECT rc{ p.x, p.y + p.row_y[static_cast<size_t>(p.hover)], p.x + p.w,
                           p.y + p.row_y[static_cast<size_t>(p.hover)] + p.row_h[static_cast<size_t>(p.hover)] };
            POINT center{ (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 };
            on_click(center);
        }
        return;
    }
}

void DeskMenuSession::release_layered()
{
    if (layered_dib) { DeleteObject(layered_dib); layered_dib = nullptr; }
    if (layered_dc) { DeleteDC(layered_dc); layered_dc = nullptr; }
    layered_bits = nullptr;
    layered_w = 0;
    layered_h = 0;
}

void DeskMenuSession::present(int alpha, int offset_y)
{
    if (!hwnd || !layered_dc || !layered_dib || layered_w <= 0 || layered_h <= 0)
        return;
    HDC screen = GetDC(nullptr);
    POINT dst_pt{ static_cast<LONG>(std::lround(origin.X)),
                  static_cast<LONG>(std::lround(origin.Y)) + offset_y };
    SIZE sz{ layered_w, layered_h };
    POINT src_pt{ 0, 0 };
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = static_cast<BYTE>(std::clamp(alpha, 0, 255));
    blend.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(hwnd, screen, &dst_pt, &sz, layered_dc, &src_pt, 0, &blend, ULW_ALPHA);
    ReleaseDC(nullptr, screen);
}

void DeskMenuSession::present_animated()
{
    if (!animating) { present(255, 0); return; }
    const DWORD now = GetTickCount();
    const DWORD elapsed = now > anim_start ? now - anim_start : 0;
    const double t = std::clamp(static_cast<double>(elapsed) / std::max(1, anim_duration), 0.0, 1.0);
    const double e = 1.0 - (1.0 - t) * (1.0 - t);  // app ease-out 150 ms, 2 px slide
    const int alpha = static_cast<int>(std::lround(e * 255.0));
    const int offset = static_cast<int>(std::lround((1.0 - e) * 2.0 * S));
    present(alpha, offset);
}

void DeskMenuSession::update_window_rect_and_paint()
{
    if (panels.empty()) return;
    int min_x = panels[0].x, min_y = panels[0].y;
    int max_x = panels[0].x + panels[0].w, max_y = panels[0].y + panels[0].h;
    for (const auto& p : panels) {
        min_x = std::min(min_x, p.x);
        min_y = std::min(min_y, p.y);
        max_x = std::max(max_x, p.x + p.w);
        max_y = std::max(max_y, p.y + p.h);
    }
    // App menus draw only the rounded 1 px outline (no external shadow halo).
    const int margin = std::max(1, static_cast<int>(std::lround(2.0f * S)));
    origin.X = static_cast<float>(min_x - margin);
    origin.Y = static_cast<float>(min_y - margin);
    win_size.cx = (max_x - min_x) + margin * 2;
    win_size.cy = (max_y - min_y) + margin * 2;
    render();
}

void DeskMenuSession::render()
{
    ensure_gdiplus();
    const int W = std::max(1, static_cast<int>(win_size.cx));
    const int H = std::max(1, static_cast<int>(win_size.cy));
    if (!frame_bmp || frame_w != W || frame_h != H) {
        delete frame_bmp;
        frame_bmp = new gp::Bitmap(W, H, PixelFormat32bppPARGB);
        frame_w = W;
        frame_h = H;
    }
    if (!frame_bmp || frame_bmp->GetLastStatus() != gp::Ok)
        return;
    gp::Bitmap& bmp = *frame_bmp;
    gp::Graphics g(&bmp);
    g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
    g.SetInterpolationMode(gp::InterpolationModeHighQualityBicubic);
    g.SetTextRenderingHint(gp::TextRenderingHintAntiAliasGridFit);
    g.SetPixelOffsetMode(gp::PixelOffsetModeHighQuality);
    g.Clear(gp::Color(0, 0, 0, 0));
    const gp::FontFamily& fam = (family && family->GetLastStatus() == gp::Ok) ? *family : *family_fallback;
    const gp::Font font(&fam, 14.0f * S, gp::FontStyleRegular, gp::UnitPixel);
    const gp::Font font_classic(&fam, 13.0f * S, gp::FontStyleRegular, gp::UnitPixel);
    const gp::Font font_short(&fam, 12.0f * S, gp::FontStyleRegular, gp::UnitPixel);
    const float radius = 8.0f * S;
    const float border = std::max(1.0f, 1.0f * S);

    auto draw_bitmap_icon = [&](gp::Bitmap* ib, float center_x, float center_y, float logical_size) {
        if (!ib) return;
        const int px = std::max(1, static_cast<int>(std::lround(logical_size * S)));
        const int left = static_cast<int>(std::lround(center_x - px * 0.5f));
        const int top = static_cast<int>(std::lround(center_y - px * 0.5f));
        const gp::InterpolationMode old = g.GetInterpolationMode();
        const bool exact = static_cast<int>(ib->GetWidth()) == px && static_cast<int>(ib->GetHeight()) == px;
        g.SetInterpolationMode(exact ? gp::InterpolationModeNearestNeighbor
                                     : gp::InterpolationModeHighQualityBicubic);
        g.DrawImage(ib, gp::Rect(left, top, px, px));
        g.SetInterpolationMode(old);
    };

    gp::StringFormat text_fmt;
    text_fmt.SetFormatFlags(gp::StringFormatFlagsNoWrap | gp::StringFormatFlagsNoClip);
    text_fmt.SetHotkeyPrefix(gp::HotkeyPrefixNone);
    text_fmt.SetTrimming(gp::StringTrimmingEllipsisCharacter);
    text_fmt.SetAlignment(gp::StringAlignmentNear);
    auto draw_text = [&](const std::wstring& s, const gp::Font& f, const gp::Color& col,
                         float x, float y, float w, float h) {
        if (s.empty() || w <= 1.0f) return;
        gp::SolidBrush br(col);
        gp::RectF rc(x, y, w, h);
        g.DrawString(s.c_str(), static_cast<INT>(s.size()), &f, rc, &text_fmt, &br);
    };

    // Draw each panel exactly like draw_menu_content: flat rounded card + 1 px hairline
    // outline (modern context surface for root, flyout surface for submenus).
    for (const auto& p : panels) {
        const float px = static_cast<float>(p.x) - origin.X;
        const float py = static_cast<float>(p.y) - origin.Y;
        const float pw = static_cast<float>(p.w);
        const float ph = static_cast<float>(p.h);
        const bool classic_root = p.style == DeskPanelStyle::ClassicRoot;
        const bool classic_panel = classic_root || p.style == DeskPanelStyle::ClassicFlyout;
        const bool root = p.style == DeskPanelStyle::ModernRoot || classic_root;
        const gp::Color bg = classic_panel ? cls_bg : (root ? col_bg : fly_bg);
        const gp::Color border_col = classic_panel ? cls_border : (root ? col_border : fly_border);
        const gp::Color text_col = classic_panel ? cls_text : (root ? col_text : fly_text);
        const gp::Color dis_col = classic_panel ? cls_disabled : (root ? col_text_dis : fly_disabled);
        const gp::Color hover_col = classic_panel ? cls_hover : (root ? col_hover : fly_hover);
        const gp::Color sep_col = classic_panel ? cls_sep : (root ? col_sep : fly_sep);
        const gp::Color chev_col = classic_panel ? cls_chev : (root ? col_chev : fly_chev);
        const float panel_radius = classic_panel ? 6.0f * S : radius;
        const gp::Font& pfont = classic_panel ? font_classic : font;
        fill_round(g, px, py, pw, ph, panel_radius, bg);
        stroke_round(g, px + border * 0.5f, py + border * 0.5f, pw - border, ph - border,
                     std::max(0.0f, panel_radius - border * 0.5f), border_col, border);
        const float th = pfont.GetHeight(&g);
        for (size_t i = 0; i < p.items.size(); ++i) {
            const auto& it = p.items[i];
            const float row_y = py + p.row_y[i];
            const float row_h = static_cast<float>(p.row_h[i]);
            if (it.sep) {
                const float ly = row_y + row_h * 0.5f;
                const float inset = p.full_sep ? 0.0f : p.sep_inset_logical * S;
                gp::Pen sp(sep_col, 1.0f * S);
                g.DrawLine(&sp, px + inset, ly, px + pw - inset, ly);
                continue;
            }
            const float cy = row_y + row_h * 0.5f;
            const bool hovered = static_cast<int>(i) == p.hover && !it.disabled;
            if (hovered) {
                const float hy = classic_panel ? 1.0f * S : (root ? 2.0f * S : 3.0f * S);
                const float h_radius = classic_panel ? 2.0f * S : 4.0f * S;
                fill_round(g, px + 4.0f * S, row_y + hy, pw - 8.0f * S, row_h - 2.0f * hy,
                           h_radius, hover_col);
            }
            const gp::Color tc = it.disabled ? dis_col : text_col;
            if (p.bullet_marks && p.mark_x_logical > 0 && it.checked) {
                const float cx = px + p.mark_x_logical * S;
                const int glyph_slot = it.radio ? VA_RADIO : VA_CHECK;
                gp::Bitmap* glyph = hook_asset_bitmap(view_asset_resource_id(
                    glyph_slot, icon_size_index_for(S), dark));
                if (glyph) {
                    draw_bitmap_icon(glyph, cx, cy, 16.0f);
                } else if (it.radio || p.bullet_style) {
                    gp::SolidBrush bb(it.disabled ? dis_col : text_col);
                    const float r = 2.0f * S;
                    g.FillEllipse(&bb, cx - r, cy - r, r * 2.0f, r * 2.0f);
                } else {
                    // Check mark column (Details/Preview/Show icons toggles).
                    gp::Pen ck(tc, 1.5f * S);
                    ck.SetStartCap(gp::LineCapRound);
                    ck.SetEndCap(gp::LineCapRound);
                    ck.SetLineJoin(gp::LineJoinRound);
                    gp::PointF pts[3] = { gp::PointF(cx - 4.0f * S, cy + 0.5f * S),
                                          gp::PointF(cx - 1.0f * S, cy + 3.5f * S),
                                          gp::PointF(cx + 4.0f * S, cy - 3.5f * S) };
                    g.DrawLines(&ck, pts, 3);
                }
            }
            if (p.show_icons && p.icon_x_logical > 0) {
                const float icx = px + p.icon_x_logical * S;
                const float isz = p.icon_size_logical * S;
                const int size_idx = icon_size_index_for(S);
                if (p.shell_icons) {
                    const int slot = new_icon_slot_for_label(it.label);
                    gp::Bitmap* ib = slot >= 0 ? hook_asset_bitmap(2000 + slot * 4 + size_idx)
                                               : shell_icon_for_label(it.label);
                    if (ib) {
                        draw_bitmap_icon(ib, icx, cy, static_cast<float>(p.icon_size_logical));
                    } else if (it.checked) {
                        gp::SolidBrush bb(tc);
                        const float r = 2.0f * S;
                        g.FillEllipse(&bb, px + 20.0f * S - r, cy - r, r * 2.0f, r * 2.0f);
                    }
                } else {
                    const int kind = icon_kind_for_label(it.label);
                    const int asset_id =
                        it.disabled ? -1
                                    : (root ? root_icon_asset_id(it.label, dark, size_idx)
                                            : flyout_icon_asset_id(it.label, dark, size_idx));
                    gp::Bitmap* vb = asset_id >= 0 ? hook_asset_bitmap(asset_id) : nullptr;
                    if (vb) {
                        draw_bitmap_icon(vb, icx, cy, static_cast<float>(p.icon_size_logical));
                    } else if (!(classic_panel && kind == 0)) {
                        const gp::Color ic = it.disabled ? dis_col : col_icon;
                        const gp::Color ac = it.disabled ? dis_col : col_accent;
                        draw_menu_icon(g, kind, icx, cy, isz, ic, ac, dark);
                    }
                }
            }
            const float text_x = px + p.text_x_logical * S;
            float label_r = px + pw - (it.sub ? (p.chevron_right_logical + 10.0f) : 12.0f) * S;
            if (p.style == DeskPanelStyle::ModernRoot && !it.shortcut.empty()) {
                const float sx = px + p.shortcut_x_logical * S;
                const float sth = font_short.GetHeight(&g);
                draw_text(it.shortcut, font_short, it.disabled ? dis_col : col_shortcut, sx,
                          cy - sth * 0.5f - 0.5f * S - 1.0f * S, std::max(1.0f, px + pw - 12.0f * S - sx),
                          sth + 2.0f * S);
                label_r = std::min(label_r, sx - 8.0f * S);
            } else if (!classic_panel && !root && !it.shortcut.empty()) {
                const float sth = font_short.GetHeight(&g);
                const float sw = text_w(g, font_short, it.shortcut);
                const float sx = px + pw - 12.0f * S - sw;
                draw_text(it.shortcut, font_short, it.disabled ? dis_col : text_col, sx,
                          cy - sth * 0.5f - 0.5f * S - 1.0f * S, sw + 2.0f * S, sth + 2.0f * S);
                label_r = std::min(label_r, sx - 8.0f * S);
            }
            const float label_w = std::max(1.0f, label_r - text_x);
            draw_text(it.label, pfont, tc, text_x, cy - th * 0.5f - 0.5f * S - 1.0f * S,
                      label_w, th + 2.0f * S);
            if (it.sub) {
                // Thin neutral chevron: 4x7 logical shape, 1 px stroke (app modern/flyout).
                const float ccx = px + pw - p.chevron_right_logical * S;
                const float half_h = 4.0f * S;
                const float half_w = 2.0f * S;
                gp::Pen cp(it.disabled ? dis_col : chev_col, 1.0f * S);
                cp.SetStartCap(gp::LineCapRound);
                cp.SetEndCap(gp::LineCapRound);
                gp::PointF pts[3] = { gp::PointF(ccx - half_w, cy - half_h),
                                      gp::PointF(ccx + half_w, cy),
                                      gp::PointF(ccx - half_w, cy + half_h) };
                g.DrawLines(&cp, pts, 3);
            }
        }
    }

    // Copy premultiplied BGRA pixels to a cached top-down DIB (reused during the open
    // animation so fade/slide frames do not re-render the menu).
    gp::Rect lock_rc(0, 0, W, H);
    gp::BitmapData bd{};
    if (bmp.LockBits(&lock_rc, gp::ImageLockModeRead, PixelFormat32bppPARGB, &bd) != gp::Ok)
        return;
    if (!layered_dc || !layered_dib || layered_w != W || layered_h != H) {
        release_layered();
        HDC screen = GetDC(nullptr);
        layered_dc = CreateCompatibleDC(screen);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = W;
        bi.bmiHeader.biHeight = -H;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        layered_dib = layered_dc ? CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0)
                                 : nullptr;
        layered_bits = static_cast<unsigned char*>(bits);
        if (layered_dc && layered_dib) {
            SelectObject(layered_dc, layered_dib);
            layered_w = W;
            layered_h = H;
        }
        ReleaseDC(nullptr, screen);
    }
    if (layered_bits) {
        const int copy_w = std::min(W * 4, std::abs(bd.Stride));
        for (int y = 0; y < H; ++y) {
            const unsigned char* src = static_cast<const unsigned char*>(bd.Scan0) + y * bd.Stride;
            unsigned char* dst = layered_bits + y * W * 4;
            memcpy(dst, src, static_cast<size_t>(copy_w));
        }
    }
    bmp.UnlockBits(&bd);
    if (animating) present_animated(); else present(255, 0);
}

LRESULT CALLBACK modern_menu_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_session) return g_session->wnd_proc(h, msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

HINSTANCE g_menu_hinst = nullptr;
bool register_modern_menu_class()
{
    static bool registered = false;
    if (registered) return true;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&modern_menu_proc),
                       reinterpret_cast<HMODULE*>(&g_menu_hinst));
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &modern_menu_proc;
    wc.hInstance = g_menu_hinst;
    wc.lpszClassName = L"LightExplorerModernMenu";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    registered = RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    return registered;
}

void curate_desktop_root(std::vector<DeskMenuItem>& raw, std::vector<DeskMenuItem>& out,
                         core::MenuOrigin origin = core::MenuOrigin::WindowsExplorer)
{
    std::vector<bool> used(raw.size(), false);
    auto take_if = [&](auto&& pred) -> DeskMenuItem* {
        for (size_t i = 0; i < raw.size(); ++i) {
            if (used[i] || raw[i].sep) continue;
            if (pred(raw[i].label)) {
                used[i] = true;
                return &raw[i];
            }
        }
        return nullptr;
    };
    auto push_move = [&](DeskMenuItem* it) {
        if (it) out.push_back(std::move(*it));
    };
    auto sep_if_needed = [&]() {
        if (!out.empty() && !out.back().sep) {
            DeskMenuItem s; s.sep = true; out.push_back(std::move(s));
        }
    };
    auto trim_sep = [&]() {
        while (!out.empty() && out.back().sep) out.pop_back();
    };

    push_move(take_if([](const std::wstring& l) { return label_is(l, L"View"); }));
    push_move(take_if([](const std::wstring& l) { return label_is(l, L"Sort by"); }));
    push_move(take_if([](const std::wstring& l) { return label_is(l, L"Group by"); }));
    push_move(take_if([](const std::wstring& l) { return label_starts(l, L"Refresh"); }));

    const size_t g1 = out.size();
    push_move(take_if([](const std::wstring& l) { return label_starts(l, L"Undo"); }));
    push_move(take_if([](const std::wstring& l) { return label_starts(l, L"Paste"); }));
    push_move(take_if([](const std::wstring& l) { return label_is(l, L"New"); }));
    if (out.size() > g1) sep_if_needed();

    const size_t g2 = out.size();
    push_move(take_if([](const std::wstring& l) { return label_starts(l, L"Explore background"); }));
    push_move(take_if([](const std::wstring& l) { return label_starts(l, L"Next background"); }));
    push_move(take_if([](const std::wstring& l) { return label_starts(l, L"Set as desktop background"); }));
    push_move(take_if([](const std::wstring& l) { return label_starts(l, L"Next desktop background"); }));
    push_move(take_if([](const std::wstring& l) { return label_starts(l, L"Display settings"); }));
    push_move(take_if([](const std::wstring& l) { return label_starts(l, L"Personalize"); }));
    if (out.size() > g2) sep_if_needed();

    const size_t g3 = out.size();
    find_amd_start_menu_shortcut();
    auto push_vendor = [&](const wchar_t* prefix, const std::wstring& shortcut_path,
                           const std::wstring& shortcut_label, UINT synthetic_id, const wchar_t* fallback) {
        DeskMenuItem* raw_item = take_if([prefix](const std::wstring& l) {
            return label_starts(l, prefix);
        });
        if (raw_item) {
            out.push_back(std::move(*raw_item));
        } else if (!shortcut_path.empty()) {
            DeskMenuItem gpu;
            gpu.label = shortcut_label.empty() ? fallback : shortcut_label;
            gpu.id = synthetic_id;
            out.push_back(std::move(gpu));
        }
    };
    push_vendor(L"AMD Software", g_amd_shortcut, g_amd_label, kSyntheticAmd,
                L"AMD Software: Adrenalin Edition");
    push_vendor(L"NVIDIA", g_nvidia_shortcut, g_nvidia_label, kSyntheticNvidia,
                L"NVIDIA Control Panel");
    push_vendor(L"Intel", g_intel_shortcut, g_intel_label, kSyntheticIntel,
                L"Intel Graphics Command Center");
    DeskMenuItem* terminal = take_if([](const std::wstring& l) { return label_starts(l, L"Open in Terminal"); });
    if (terminal) {
        push_move(terminal);
    } else {
        DeskMenuItem wt;
        wt.label = L"Open in Terminal";
        wt.id = kSyntheticTerminal;
        out.push_back(std::move(wt));
    }
    // Always synthetic: shell verb invocation for our own folder handler was unreliable
    // (some shell builds return success without launching); launch LightExplorer directly.
    // Opposite entry by menu origin: LightExplorer-owned desktop menu offers "Open in Windows
    // Explorer"; Windows Explorer/stock menus offer "Open in LightExplorer"; never both.
    if (show_in_explorer_entry_enabled()) {
        DeskMenuItem it;
        it.label = core::opposite_explorer_entry_label(origin);
        it.id = origin == core::MenuOrigin::LightExplorer ? kSyntheticOpenWE : kSyntheticOpenLE;
        out.push_back(std::move(it));
    }
    DeskMenuItem* props = take_if([](const std::wstring& l) { return label_is(l, L"Properties"); });
    if (props) {
        push_move(props);
    } else {
        DeskMenuItem it;
        it.label = L"Properties";
        it.id = kSyntheticProperties;
        it.disabled = true;
        out.push_back(std::move(it));
    }
    if (out.size() > g3) sep_if_needed();
    DeskMenuItem more;
    more.label = L"Show more options";
    more.id = kSyntheticShowMore;
    out.push_back(std::move(more));
    trim_sep();
}

// Generic Explorer window background menu (My PC / This PC): keep real shell items, strip all
// cross-Explorer entries, add exactly one canonical "Open in LightExplorer" when enabled.
void curate_window_root(const std::vector<DeskMenuItem>& raw, std::vector<DeskMenuItem>& out,
                        core::MenuOrigin origin = core::MenuOrigin::WindowsExplorer)
{
    out.clear();
    DeskMenuItem props;
    bool has_props = false;
    for (const auto& r : raw) {
        if (r.sep)
            continue;
        if (label_is(r.label, L"Properties")) {
            props = r;
            has_props = true;
            continue;
        }
        out.push_back(r);
    }
    trim_desk_separators(out);
    auto push_sep = [&]() {
        if (!out.empty() && !out.back().sep) {
            DeskMenuItem s;
            s.sep = true;
            out.push_back(std::move(s));
        }
    };
    if (has_props)
        push_sep();
    if (show_in_explorer_entry_enabled()) {
        push_sep();
        DeskMenuItem it;
        it.label = core::opposite_explorer_entry_label(origin);
        it.id = origin == core::MenuOrigin::LightExplorer ? kSyntheticOpenWE : kSyntheticOpenLE;
        out.push_back(std::move(it));
    }
    if (has_props)
        push_sep();
    if (has_props)
        out.push_back(std::move(props));
    push_sep();
    DeskMenuItem more;
    more.label = L"Show more options";
    more.id = kSyntheticShowMore;
    out.push_back(std::move(more));
}

void ensure_host_com()
{
    if (g_host_com_ready) return;
    g_host_com_ready = true;
    // One STA for the host lifetime: cached IContextMenu objects must stay in the apartment.
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
}

bool ensure_cached_shell(bool force)
{
    if (!force && g_cached_shell_valid && g_cached_shell.cm)
        return true;
    g_cached_shell_valid = false;
    g_cached_root.clear();
    g_cached_raw_root.clear();
    g_cached_shell.close();
    ensure_gdiplus();
    ensure_host_com();
    if (!g_cached_shell.open()) {
        g_cached_shell.close();
        return false;
    }
    std::vector<DeskMenuItem> raw;
    parse_hmnu(g_cached_shell.root, raw);
    // Never keep cross-Explorer entries from the raw shell menu (legacy registry verbs,
    // duplicates); the owner appends exactly one canonical "Open in ..." entry when enabled.
    filter_cross_explorer_entries(raw);
    g_cached_raw_root = raw;  // copy BEFORE curation (curation moves labels out of raw)
    std::vector<DeskMenuItem> curated;
    curate_desktop_root(raw, curated, core::MenuOrigin::WindowsExplorer);
    std::vector<DeskMenuItem> raw_for_le = g_cached_raw_root;
    std::vector<DeskMenuItem> curated_le;
    curate_desktop_root(raw_for_le, curated_le, core::MenuOrigin::LightExplorer);
    if (curated.empty() || curated_le.empty()) {
        g_cached_shell.close();
        return false;
    }
    g_cached_root = std::move(curated);
    g_cached_root_le = std::move(curated_le);
    g_cached_shell_valid = true;
    return true;
}

gp::FontFamily* cached_menu_family(bool fallback)
{
    static bool init = false;
    static gp::FontFamily* primary = nullptr;
    static gp::FontFamily* secondary = nullptr;
    if (!init) {
        init = true;
        primary = new gp::FontFamily(L"Segoe UI Variable Text");
        if (primary->GetLastStatus() != gp::Ok) { delete primary; primary = nullptr; }
        secondary = new gp::FontFamily(L"Segoe UI");
        if (secondary->GetLastStatus() != gp::Ok) { delete secondary; secondary = nullptr; }
    }
    return fallback ? secondary : primary;
}

bool is_desktop_defview(HWND defview)
{
    if (!defview)
        return true;
    wchar_t cls[64]{};
    HWND cur = defview;
    for (int depth = 0; depth < 8 && cur; ++depth) {
        if (GetClassNameW(cur, cls, 63) && (_wcsicmp(cls, L"Progman") == 0 ||
                                             _wcsicmp(cls, L"WorkerW") == 0))
            return true;
        cur = GetParent(cur);
    }
    return false;
}

// Returns -1 when cancelled/invoked, 0 when the stock Windows menu should be shown.
int show_light_explorer_context_menu(HWND owner, HWND defview, POINT pt,
                                     core::MenuOrigin origin = core::MenuOrigin::WindowsExplorer)
{
    if (!register_modern_menu_class()) return 0;
    ensure_gdiplus();
    ensure_host_com();
    const bool desktop = is_desktop_defview(defview);
    if (!desktop)
        origin = core::MenuOrigin::WindowsExplorer;  // Explorer window/My PC is Explorer origin
    DeskShellMenu local_shell;
    std::vector<DeskMenuItem> local_raw;
    std::vector<DeskMenuItem> local_curated;
    DeskShellMenu* shell = nullptr;
    const std::vector<DeskMenuItem>* raw_root = nullptr;
    const std::vector<DeskMenuItem>* curated = nullptr;
    std::wstring target_folder;
    if (desktop) {
        if (!ensure_cached_shell(false)) return 0;
        shell = &g_cached_shell;
        raw_root = &g_cached_raw_root;
        curated = origin == core::MenuOrigin::LightExplorer ? &g_cached_root_le : &g_cached_root;
        target_folder = desktop_path();
    } else {
        if (!local_shell.open_for_view(defview, &target_folder) || !local_shell.is_open())
            return 0;
        std::vector<DeskMenuItem> parsed;
        parse_hmnu(local_shell.root, parsed);
        filter_cross_explorer_entries(parsed);
        // Explorer window backgrounds: only the My PC / This PC view is handled here.
        if (!core::is_this_pc_folder_path(target_folder))
            return 0;
        local_raw = parsed;
        curate_window_root(local_raw, local_curated, origin);
        if (local_curated.empty())
            return 0;
        shell = &local_shell;
        raw_root = &local_raw;
        curated = &local_curated;
        if (target_folder.empty())
            target_folder = L"shell:MyComputerFolder";
    }
    DeskMenuSession s;
    s.owner = owner;
    s.click_pt = pt;
    s.shell = shell;
    s.root_menu = shell->root;
    s.curated = *curated;
    s.raw_root = raw_root;
    s.target_folder = target_folder;
    s.menu_origin = origin;
    if (s.curated.empty()) return 0;
    // DPI scale of the monitor actually clicked (mixed-DPI setups) and light/dark preference.
    UINT dpi = 0;
    {
        static HMODULE shcore = LoadLibraryW(L"shcore.dll");
        using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        auto get_dpi = shcore ? reinterpret_cast<GetDpiForMonitorFn>(
                                    GetProcAddress(shcore, "GetDpiForMonitor"))
                              : nullptr;
        HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        UINT dx = 96, dy = 96;
        if (get_dpi && mon && SUCCEEDED(get_dpi(mon, 0 /*MDT_EFFECTIVE_DPI*/, &dx, &dy)) && dx > 0)
            dpi = dx;
        if (dpi == 0)
            dpi = GetDpiForSystem();
        if (dpi == 0)
            dpi = 96;
    }
    s.S = static_cast<float>(dpi) / 96.0f;
    DWORD light = 1;
    HKEY pk = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0,
                      KEY_READ, &pk) == ERROR_SUCCESS) {
        DWORD type = 0, bytes = sizeof(light);
        RegQueryValueExW(pk, L"AppsUseLightTheme", nullptr, &type,
                         reinterpret_cast<BYTE*>(&light), &bytes);
        RegCloseKey(pk);
    }
    s.dark = light == 0;
    // System accent (same source as theme.cpp: DWM AccentColor 0xAABBGGRR).
    COLORREF accent = RGB(0, 120, 215);
    {
        DWORD acc = 0, type = 0, bytes = sizeof(acc);
        HKEY ak = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", 0, KEY_READ, &ak) ==
            ERROR_SUCCESS) {
            if (RegQueryValueExW(ak, L"AccentColor", nullptr, &type, reinterpret_cast<BYTE*>(&acc),
                                 &bytes) == ERROR_SUCCESS && type == REG_DWORD)
                accent = RGB(acc & 0xFF, (acc >> 8) & 0xFF, (acc >> 16) & 0xFF);
            RegCloseKey(ak);
        }
    }
    auto blendc = [](COLORREF a, COLORREF b, double t) {
        auto mix = [t](int x, int y) {
            return static_cast<int>(std::lround(x * (1.0 - t) + y * t));
        };
        return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)),
                   mix(GetBValue(a), GetBValue(b)));
    };
    auto gpc = [](COLORREF c) {
        return gp::Color(255, GetRValue(c), GetGValue(c), GetBValue(c));
    };
    s.col_accent = gpc(accent);
    if (s.dark) {
        s.col_text = gpc(RGB(242, 242, 242));
        s.col_text_dis = gpc(RGB(124, 124, 124));
        s.col_icon = gpc(RGB(205, 205, 205));
        s.col_bg = gpc(RGB(44, 44, 44));
        s.col_border = gpc(RGB(58, 58, 58));
        s.col_hover = gpc(RGB(58, 58, 58));
        s.col_sep = gpc(RGB(58, 58, 58));
        s.col_shortcut = gpc(RGB(160, 160, 160));
        s.col_chev = s.col_shortcut;
        const COLORREF fbg = blendc(RGB(44, 44, 44), accent, 0.015);
        const COLORREF fbd = blendc(blendc(fbg, RGB(242, 242, 242), 0.05), accent, 0.01);
        s.fly_bg = gpc(fbg);
        s.fly_border = gpc(fbd);
        s.fly_hover = gpc(blendc(RGB(62, 64, 67), accent, 0.12));
        s.fly_sep = gpc(blendc(fbg, fbd, 0.45));
        s.fly_text = gpc(RGB(242, 242, 242));
        s.fly_disabled = gpc(RGB(124, 124, 124));
        s.fly_chev = gpc(blendc(RGB(242, 242, 242), fbg, 0.36));
        s.cls_bg = gpc(RGB(43, 43, 43));
        s.cls_border = gpc(RGB(58, 58, 58));
        s.cls_hover = gpc(RGB(62, 62, 62));
        s.cls_sep = gpc(RGB(58, 58, 58));
        s.cls_text = gpc(RGB(242, 242, 242));
        s.cls_disabled = gpc(RGB(124, 124, 124));
        s.cls_chev = gpc(RGB(160, 160, 160));
    } else {
        s.col_text = gpc(RGB(26, 26, 26));
        s.col_text_dis = gpc(RGB(160, 160, 160));
        s.col_icon = gpc(RGB(72, 72, 72));
        s.col_bg = gpc(RGB(252, 252, 252));
        s.col_border = gpc(RGB(237, 237, 237));
        s.col_hover = gpc(RGB(242, 242, 242));
        s.col_sep = gpc(RGB(237, 237, 237));
        s.col_shortcut = gpc(RGB(96, 94, 94));
        s.col_chev = s.col_shortcut;
        const COLORREF fbg = blendc(RGB(250, 250, 250), accent, 0.01);
        const COLORREF fbd = blendc(blendc(fbg, RGB(26, 26, 26), 0.06), accent, 0.01);
        s.fly_bg = gpc(fbg);
        s.fly_border = gpc(fbd);
        s.fly_hover = gpc(blendc(RGB(240, 240, 240), accent, 0.10));
        s.fly_sep = gpc(blendc(fbg, fbd, 0.45));
        s.fly_text = gpc(RGB(26, 26, 26));
        s.fly_disabled = gpc(RGB(160, 160, 160));
        s.fly_chev = gpc(blendc(RGB(26, 26, 26), fbg, 0.30));
        s.cls_bg = gpc(RGB(249, 249, 249));
        s.cls_border = gpc(RGB(229, 229, 229));
        s.cls_hover = gpc(RGB(229, 229, 229));
        s.cls_sep = gpc(RGB(229, 229, 229));
        s.cls_text = gpc(RGB(0, 0, 0));
        s.cls_disabled = gpc(RGB(120, 120, 120));
        s.cls_chev = gpc(RGB(80, 80, 80));
    }
    s.family = cached_menu_family(false);
    s.family_fallback = cached_menu_family(true);
    if (!s.family && !s.family_fallback)
        return 0;

    RECT work{ 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        mon && GetMonitorInfoW(mon, &mi))
        work = mi.rcWork;
    s.work = work;

    DeskPanel root;
    root.items = s.curated;
    s.layout_panel(root, true);
    int x = pt.x;
    int y = pt.y;
    if (x + root.w > work.right) {
        const int flipped = pt.x - root.w;
        x = flipped >= work.left ? flipped : work.right - root.w;
    }
    x = std::clamp(x, static_cast<int>(work.left), std::max(static_cast<int>(work.left),
                                                            static_cast<int>(work.right) - root.w));
    const int space_below = static_cast<int>(work.bottom) - pt.y;
    const int space_above = pt.y - static_cast<int>(work.top);
    if (space_below >= root.h)
        y = pt.y;
    else if (space_above >= root.h)
        y = pt.y - root.h;
    else if (space_above > space_below)
        y = work.top;
    else
        y = work.bottom - root.h;
    y = std::clamp(y, static_cast<int>(work.top), std::max(static_cast<int>(work.top),
                                                           static_cast<int>(work.bottom) - root.h));
    root.x = x;
    root.y = y;
    s.panels.push_back(std::move(root));

    s.hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                             L"LightExplorerModernMenu", L"", WS_POPUP, x, y, 1, 1, owner,
                             nullptr, g_menu_hinst, nullptr);
    if (!s.hwnd) return 0;
    g_session = &s;
    s.animating = true;
    s.anim_start = GetTickCount();
    s.update_window_rect_and_paint();
    ShowWindow(s.hwnd, SW_SHOW);
    SetForegroundWindow(s.hwnd);
    SetFocus(s.hwnd);
    SetCapture(s.hwnd);
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    while (!s.done) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                PostQuitMessage(static_cast<int>(msg.wParam));
                s.finish(-1);
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (s.done) break;
        }
        if (s.done) break;
        const DWORD now = GetTickCount();
        POINT cursor{};
        const bool have_cursor = GetCursorPos(&cursor) != FALSE;
        if (s.pending_sub_panel >= 0 &&
            now - s.pending_sub_since >= static_cast<DWORD>(core::kSubmenuHoverDelayMs)) {
            const int pp = s.pending_sub_panel;
            const int pi = s.pending_sub_item;
            s.pending_sub_panel = -1;
            s.pending_sub_item = -1;
            bool still_valid = false;
            if (have_cursor && pp >= 0 && pp < static_cast<int>(s.panels.size()) && pi >= 0) {
                const DeskPanel& p = s.panels[static_cast<size_t>(pp)];
                const bool inside = cursor.x >= p.x && cursor.x < p.x + p.w &&
                                    cursor.y >= p.y && cursor.y < p.y + p.h;
                still_valid = inside && static_cast<size_t>(pi) < p.items.size() &&
                              s.row_at(p, cursor.y) == pi && p.items[static_cast<size_t>(pi)].sub &&
                              !p.items[static_cast<size_t>(pi)].sep &&
                              !p.items[static_cast<size_t>(pi)].disabled;
            }
            if (still_valid)
                s.open_submenu_for(pp, pi);
        }
        if (s.pending_close_parent >= 0 &&
            now - s.pending_close_since >= static_cast<DWORD>(core::kSubmenuCloseGraceMs)) {
            const int level = s.pending_close_parent;
            s.pending_close_parent = -1;
            if (have_cursor && level >= 0 && static_cast<int>(s.panels.size()) > level + 1 &&
                s.close_target_at(cursor) == level) {
                s.panels.resize(static_cast<size_t>(level + 1));
                s.panels[static_cast<size_t>(level)].open_sub = -1;
                s.update_window_rect_and_paint();
            }
        }
        if (s.animating) {
            if (now - s.anim_start >= static_cast<DWORD>(std::max(0, s.anim_duration))) {
                s.animating = false;
                s.present(255, 0);
            } else {
                s.present_animated();
            }
        }
        const bool waiting_timer = s.pending_sub_panel >= 0 || s.pending_close_parent >= 0;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, s.animating || waiting_timer ? 8 : 15,
                                  QS_ALLINPUT);
    }
    if (GetCapture() == s.hwnd) ReleaseCapture();
    ShowWindow(s.hwnd, SW_HIDE);
    DestroyWindow(s.hwnd);
    g_session = nullptr;
    g_menu_wnd = nullptr;
    s.release_layered();
    return s.outcome == 0 ? 0 : -1;
}

bool invoke_menu_in_host(POINT pt, HWND defview, bool origin_light_explorer)
{
    HWND host = FindWindowW(L"LightExplorerHookHostWnd", nullptr);
    if (!host) return false;
    // The menu itself is built and owned by the separate hook-host process: IShellWindows
    // lookup fails when called re-entrantly from inside explorer.exe, but works from an
    // external process. Grant foreground rights so the popup gets keyboard focus.
    AllowSetForegroundWindow(ASFW_ANY);
    LPARAM lparam = static_cast<LPARAM>(
        static_cast<DWORD>(MAKELPARAM(static_cast<short>(pt.x), static_cast<short>(pt.y))));
    if (origin_light_explorer)
        lparam |= static_cast<LPARAM>(1) << 32;
    DWORD_PTR res = 0;
    const DWORD_PTR sent = SendMessageTimeoutW(
        host, WM_APP + 0x51, reinterpret_cast<WPARAM>(defview), lparam, SMTO_ABORTIFHUNG, 500,
        &res);
    if (!sent)
        return false;  // host hung: fail open to the stock menu
    return res == 2;
}

bool over_explorer_item(HWND defview, POINT screen_pt)
{
    HWND lv = find_desktop_listview(defview);
    if (!lv) return false;
    POINT pt = screen_pt;
    ScreenToClient(lv, &pt);
    LVHITTESTINFO hit{};
    hit.pt = pt;
    return ListView_HitTest(lv, &hit) >= 0;
}

LRESULT CALLBACK defview_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    const bool is_desktop = h == g_defview;
    if (msg == WM_CONTEXTMENU && desktop_menu_enabled() && lp != -1 && defview_orig_for(h)) {
        // DefView may arm a wait cursor before dispatching WM_CONTEXTMENU; clear it
        // immediately so the right-click never flashes the loading cursor.
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        const POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        const bool over_item = is_desktop ? over_desktop_item(h, pt) : over_explorer_item(h, pt);
        const bool origin_le = is_desktop && foreground_is_light_explorer();
        if (!over_item && invoke_menu_in_host(pt, h, origin_le)) {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        // Host missing / failed / not My PC / user chose Show more options: fall through.
    }
    WNDPROC orig = defview_orig_for(h);
    const LRESULT res = orig ? CallWindowProcW(orig, h, msg, wp, lp)
                             : DefWindowProcW(h, msg, wp, lp);
    if (desktop_menu_enabled() &&
        (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP || msg == WM_RBUTTONDBLCLK))
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    return res;
}

void install_defview_hook(HWND defview)
{
    if (!defview || defview_orig_for(defview)) return;
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&defview_proc), &self);
    const LONG_PTR prev = SetWindowLongPtrW(defview, GWLP_WNDPROC,
                                            reinterpret_cast<LONG_PTR>(&defview_proc));
    if (!prev) return;
    remember_defview_hook(defview, reinterpret_cast<WNDPROC>(prev));
}

void install_desktop_hook()
{
    if (g_defview && !IsWindow(g_defview)) {
        g_defview = nullptr;
        g_defview_orig = nullptr;
    }
    if (!g_defview) {
        HWND defview = nullptr;
        if (HWND progman = FindWindowW(L"Progman", nullptr))
            defview = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
        if (!defview) {
            HWND worker = nullptr;
            while ((worker = FindWindowExW(nullptr, worker, L"WorkerW", nullptr)) != nullptr) {
                defview = FindWindowExW(worker, nullptr, L"SHELLDLL_DefView", nullptr);
                if (defview) break;
            }
        }
        if (!defview) return;
        install_defview_hook(defview);
        g_defview = defview;
        g_defview_orig = defview_orig_for(defview);
        if (!g_defview_orig) {
            g_defview = nullptr;
            return;
        }
        hlog(L"desktop DefView hook installed hwnd=%p", static_cast<void*>(defview));
        setup_trace(L"hookdll", L"desktop DefView hook installed pid=%lu hwnd=%p",
                    GetCurrentProcessId(), static_cast<void*>(defview));
        // Tell the hook host the desktop is ready so it can pre-warm the cached shell menu
        // immediately (keeps the first right-click fast after explorer restart/logon).
        if (HWND host = FindWindowW(L"LightExplorerHookHostWnd", nullptr))
            PostMessageW(host, WM_APP + 0x53, 0, 0);
    }
    // Also subclass Explorer window DefViews so the My PC / This PC modern menu gets the
    // canonical "Open in LightExplorer" entry (non-My-PC views fall through to stock).
    struct EnumCtx { int unused; } ctx;
    EnumWindows([](HWND top, LPARAM lp) -> BOOL {
        wchar_t cls[64]{};
        if (!GetClassNameW(top, cls, 63) ||
            (_wcsicmp(cls, L"CabinetWClass") != 0 && _wcsicmp(cls, L"ExploreWClass") != 0))
            return TRUE;
        struct FindCtx { HWND dv = nullptr; } fc;
        EnumChildWindows(top, [](HWND child, LPARAM p) -> BOOL {
            wchar_t cc[64]{};
            if (GetClassNameW(child, cc, 63) && _wcsicmp(cc, L"SHELLDLL_DefView") == 0) {
                reinterpret_cast<FindCtx*>(p)->dv = child;
                return FALSE;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&fc));
        if (fc.dv)
            install_defview_hook(fc.dv);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
}

// Legacy comdlg32 IAT patching required global injection into every GUI process, which broke
// Start/Search hosts and stalled unrelated apps. The host now injects this DLL only into
// explorer.exe threads; modern file dialogs are handled by the registered IFileDialog COM
// hook (LightExplorerFileHook). Keep the code compiled but permanently disabled.
constexpr bool kLegacyComdlgIatHooks = false;

void init_process_hooks()
{
    static DWORD last_check = 0;
    // Runs from the targeted WH_GETMESSAGE hook inside explorer.exe threads. Throttle the
    // registry check and DefView discovery instead of querying on every message.
    const DWORD now = GetTickCount();
    if (last_check != 0 && now - last_check < 250)
        return;
    last_check = now;
    const std::wstring& exe = exe_base_name();
    if (_wcsicmp(exe.c_str(), L"explorer.exe") != 0)
        return;
    const bool comdlg_on = hooks_enabled();
    const bool desktop_on = desktop_menu_enabled();
    if (kLegacyComdlgIatHooks && comdlg_on) {
        // Disabled compatibility branch (see kLegacyComdlgIatHooks).
        static LONG once = 0;
        if (InterlockedCompareExchange(&once, 1, 0) == 0) {
            HMODULE comdlg = LoadLibraryW(L"comdlg32.dll");
            if (comdlg) {
                g_openW = reinterpret_cast<GetOpenFileNameWFn>(GetProcAddress(comdlg, "GetOpenFileNameW"));
                g_openA = reinterpret_cast<GetOpenFileNameAFn>(GetProcAddress(comdlg, "GetOpenFileNameA"));
                g_saveW = reinterpret_cast<GetSaveFileNameWFn>(GetProcAddress(comdlg, "GetSaveFileNameW"));
                g_saveA = reinterpret_cast<GetSaveFileNameAFn>(GetProcAddress(comdlg, "GetSaveFileNameA"));
                HMODULE mods[1024]{};
                DWORD needed = 0;
                if (EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) {
                    const DWORD count = std::min<DWORD>(needed / sizeof(HMODULE), 1024);
                    for (DWORD i = 0; i < count; ++i)
                        patch_iat_for_module(mods[i]);
                }
            }
        }
    }
    if (desktop_on) {
        // The shell may still be starting up when the hook is first injected: retry the
        // DefView subclass until the desktop/Explorer windows exist (or were recreated).
        install_desktop_hook();
        if (g_defview)
            install_desktop_lv_hook();
    }
}

}  // namespace

extern "C" __declspec(dllexport) LRESULT CALLBACK LightExplorerHookProc(int code, WPARAM wp, LPARAM lp)
{
    if (code >= 0)
        init_process_hooks();
    return CallNextHookEx(nullptr, code, wp, lp);
}

extern "C" __declspec(dllexport) int WINAPI LightExplorerShowDesktopMenu(HWND owner, int x, int y)
{
    const int out = show_light_explorer_context_menu(owner, nullptr, POINT{ x, y },
                                                     core::MenuOrigin::WindowsExplorer);
    return out < 0 ? 1 : 0;
}

extern "C" __declspec(dllexport) int WINAPI LightExplorerShowContextMenu(HWND owner, HWND defview,
                                                                         int x, int y,
                                                                         int origin_light_explorer)
{
    const int out = show_light_explorer_context_menu(
        owner, defview, POINT{ x, y },
        origin_light_explorer ? core::MenuOrigin::LightExplorer : core::MenuOrigin::WindowsExplorer);
    if (out < 0)
        return 1;  // handled (invoked/cancelled)
    return out == 0 ? 0 : 1;
}

extern "C" __declspec(dllexport) int WINAPI LightExplorerWarmDesktopMenu(int force)
{
    ensure_gdiplus();
    ensure_host_com();
    return ensure_cached_shell(force != 0) ? 1 : 0;
}

extern "C" BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(GetModuleHandleW(nullptr));
    return TRUE;
}
