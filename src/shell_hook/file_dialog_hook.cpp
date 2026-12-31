// LightExplorer IFileDialog COM surrogate hook.
// Registered as InprocServer32 for CLSID_FileOpenDialog and CLSID_FileSaveDialog in HKCU.
// When any application calls CoCreateInstance(CLSID_FileOpenDialog/FileSaveDialog),
// Windows routes it here. Our IFileDialog stub launches LightExplorer in picker mode,
// waits for the result file, and returns paths to the caller — making every Open/Save
// dialog in every application use LightExplorer as the file picker.
//
// Works with: .NET apps, Electron (VS Code, Cursor, Kiro), CEF, Qt, MFC, raw Win32.
// Does NOT break elevated apps (they use HKLM, not HKCU).
// Does NOT break .NET system dialogs on a different thread model (they fall back gracefully).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <objbase.h>
#include <ocidl.h>
#include <urlmon.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>
#include <algorithm>

extern "C" IMAGE_DOS_HEADER __ImageBase;

// Lightweight diagnostic log (UTF-8) shared with the LightExplorer diag log.
static void hook_log(const wchar_t* fmt, ...)
{
    // Opt-in diagnostics only: never write logs in normal use.
    wchar_t override_path[32768]{};
    const DWORD on = GetEnvironmentVariableW(L"LIGHTEXPLORER_DIAG_LOG", override_path,
                                             static_cast<DWORD>(std::size(override_path)));
    if (on == 0 || on >= std::size(override_path))
        return;
    wchar_t msg[4096]{};
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(msg, std::size(msg) - 1, fmt, ap);
    va_end(ap);
    msg[std::size(msg) - 1] = L'\0';
    wchar_t exe[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    const wchar_t* base = wcsrchr(exe, L'\\');
    base = base ? base + 1 : exe;
    wchar_t line[8192]{};
    _snwprintf(line, std::size(line) - 1, L"%llu pid=%lu %ls: [FileHook] %ls\r\n",
               static_cast<unsigned long long>(GetTickCount64()), GetCurrentProcessId(), base, msg);
    line[std::size(line) - 1] = L'\0';
    char utf8[16384]{};
    const int len = WideCharToMultiByte(CP_UTF8, 0, line, static_cast<int>(wcslen(line)), utf8,
                                        static_cast<int>(std::size(utf8)) - 1, nullptr, nullptr);
    if (len <= 0) return;
    utf8[len] = 0;
    DWORD n = GetEnvironmentVariableW(L"LIGHTEXPLORER_DIAG_LOG", override_path,
                                      static_cast<DWORD>(std::size(override_path)));
    std::wstring path;
    if (n > 0 && n < std::size(override_path)) {
        path.assign(override_path, n);
    } else {
        wchar_t local[32768]{};
        n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, static_cast<DWORD>(std::size(local)));
        path = (n > 0 && n < std::size(local)) ? std::wstring(local, n) : std::wstring(L".");
        path += L"\\LightExplorer";
        CreateDirectoryW(path.c_str(), nullptr);
        path += L"\\diag.log";
    }
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(h, utf8, static_cast<DWORD>(len), &w, nullptr);
        CloseHandle(h);
    }
}

namespace {

// {DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7} = CLSID_FileOpenDialog
// {C0B4E2F3-BA21-4773-8DBA-335EC946EB8B} = CLSID_FileSaveDialog
const GUID kOpenDlgClsid  = {0xDC1C5A9C,0xE88A,0x4dde,{0xA5,0xA1,0x60,0xF8,0x2A,0x20,0xAE,0xF7}};
const GUID kSaveDlgClsid  = {0xC0B4E2F3,0xBA21,0x4773,{0x8D,0xBA,0x33,0x5E,0xC9,0x46,0xEB,0x8B}};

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

// Write UTF-16LE file (matches picker_protocol wire format)
bool write_utf16le(const std::wstring& path, const std::wstring& text)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    // BOM
    static const unsigned char bom[] = { 0xFF, 0xFE };
    DWORD w = 0;
    WriteFile(h, bom, 2, &w, nullptr);
    WriteFile(h, text.data(), static_cast<DWORD>(text.size() * sizeof(wchar_t)), &w, nullptr);
    CloseHandle(h);
    return true;
}

std::wstring read_utf16le(const std::wstring& path)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    DWORD size = GetFileSize(h, nullptr);
    if (size < 2) { CloseHandle(h); return {}; }
    std::vector<unsigned char> buf(size);
    DWORD r = 0;
    ReadFile(h, buf.data(), size, &r, nullptr);
    CloseHandle(h);
    size_t off = 0;
    if (r >= 2 && buf[0] == 0xFF && buf[1] == 0xFE) off = 2;  // skip BOM
    const size_t nchars = (r - off) / 2;
    if (nchars == 0) return {};
    return std::wstring(reinterpret_cast<const wchar_t*>(buf.data() + off), nchars);
}

std::wstring temp_dir()
{
    wchar_t tmp[MAX_PATH * 2]{};
    GetTempPathW(static_cast<DWORD>(std::size(tmp)), tmp);
    return tmp;
}

// Generate a unique temp path prefix for this invocation
std::wstring make_temp_prefix()
{
    wchar_t tmp[MAX_PATH * 2]{};
    GetTempPathW(static_cast<DWORD>(std::size(tmp)), tmp);
    GUID g{};
    if (SUCCEEDED(CoCreateGuid(&g))) {
        wchar_t gs[64]{};
        StringFromGUID2(g, gs, static_cast<int>(std::size(gs)));
        std::wstring compact;
        for (const wchar_t* p = gs; *p; ++p) {
            if ((*p >= L'0' && *p <= L'9') || (*p >= L'a' && *p <= L'f') || (*p >= L'A' && *p <= L'F'))
                compact.push_back(*p);
        }
        if (!compact.empty())
            return std::wstring(tmp) + L"LEPick_" + compact;
    }
    static std::atomic<int> counter{ 0 };
    int n = counter.fetch_add(1);
    wchar_t pid[64]{};
    wsprintfW(pid, L"LEPick_%u_%d_%u", GetCurrentProcessId(), n, GetTickCount());
    return std::wstring(tmp) + pid;
}

std::wstring sanitize_wire_value(std::wstring value)
{
    for (wchar_t& ch : value) {
        if (ch == L'\r' || ch == L'\n' || ch == L'|')
            ch = L' ';
    }
    return value;
}

// Lines: key=value. Returns value for first matching key, or empty.
std::wstring pick_line(const std::wstring& text, const wchar_t* key)
{
    const std::wstring kk = key + std::wstring(L"=");
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find(L'\n', pos);
        const size_t end = (nl == std::wstring::npos) ? text.size() : nl;
        const std::wstring line = text.substr(pos, end - pos);
        const std::wstring stripped = (!line.empty() && line.back() == L'\r')
                                          ? line.substr(0, line.size() - 1) : line;
        if (stripped.size() > kk.size() && stripped.compare(0, kk.size(), kk) == 0)
            return stripped.substr(kk.size());
        pos = (nl == std::wstring::npos) ? text.size() : nl + 1;
    }
    return {};
}

std::vector<std::wstring> pick_lines_all(const std::wstring& text, const wchar_t* key)
{
    std::vector<std::wstring> out;
    const std::wstring kk = key + std::wstring(L"=");
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find(L'\n', pos);
        const size_t end = (nl == std::wstring::npos) ? text.size() : nl;
        const std::wstring line = text.substr(pos, end - pos);
        const std::wstring stripped = (!line.empty() && line.back() == L'\r')
                                          ? line.substr(0, line.size() - 1) : line;
        if (stripped.size() > kk.size() && stripped.compare(0, kk.size(), kk) == 0)
            out.push_back(stripped.substr(kk.size()));
        pos = (nl == std::wstring::npos) ? text.size() : nl + 1;
    }
    return out;
}

// Wait for a file to appear (created by LightExplorer picker when done), up to timeout_ms.
bool wait_for_file(const std::wstring& path, DWORD timeout_ms)
{
    const DWORD start = GetTickCount();
    while (GetTickCount() - start < timeout_ms) {
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
            return true;
        Sleep(30);
    }
    return false;
}

struct PickState {
    bool is_save = false;
    FILEOPENDIALOGOPTIONS options = FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR;
    std::wstring title;
    std::wstring ok_label;
    std::wstring initial_dir;
    std::wstring filename;
    std::wstring default_ext;
    std::vector<std::wstring> filter_names;
    std::vector<std::wstring> filter_specs;
    UINT filter_index = 1;
    std::vector<std::pair<DWORD, IFileDialogEvents*>> events;
    DWORD next_event_cookie = 0;

    std::vector<std::wstring> result_paths;
    bool cancelled = true;

    bool pick_folders() const { return !is_save && (options & FOS_PICKFOLDERS) != 0; }
    bool multi_select() const
    {
        return !is_save && !pick_folders() && (options & FOS_ALLOWMULTISELECT) != 0;
    }
};

// Launches LightExplorer in picker mode and waits for result.
// Returns true if user confirmed a selection.
bool run_picker(PickState& st, HWND owner, bool* out_failed = nullptr)
{
    if (out_failed) *out_failed = false;
    st.result_paths.clear();
    st.cancelled = true;
    const std::wstring prefix = make_temp_prefix();
    const std::wstring req_path = prefix + L"_req.txt";
    const std::wstring res_path = prefix + L"_res.txt";
    const std::wstring rdy_path = prefix + L"_rdy.txt";

    const int mode = st.is_save ? 3 : (st.pick_folders() ? 1 : 2);
    const bool multi = st.multi_select();
    hook_log(L"run_picker mode=%d multi=%d exe=\"%ls\"", mode, multi ? 1 : 0, exe_path().c_str());

    // Build request text (picker_protocol wire format)
    std::wstring req;
    req += L"mode=" + std::to_wstring(mode) + L"\r\n";
    if (!st.title.empty())
        req += L"title=" + sanitize_wire_value(st.title) + L"\r\n";
    if (!st.ok_label.empty())
        req += L"ok_label=" + sanitize_wire_value(st.ok_label) + L"\r\n";
    if (!st.initial_dir.empty())
        req += L"initial_dir=" + sanitize_wire_value(st.initial_dir) + L"\r\n";
    if (!st.filename.empty())
        req += L"filename=" + sanitize_wire_value(st.filename) + L"\r\n";
    if (!st.default_ext.empty())
        req += L"default_extension=" + sanitize_wire_value(st.default_ext) + L"\r\n";
    req += std::wstring(L"multi_select=") + (multi ? L"1" : L"0") + L"\r\n";
    req += std::wstring(L"overwrite_prompt=") + ((st.options & FOS_OVERWRITEPROMPT) ? L"1" : L"0") + L"\r\n";
    if (owner) {
        wchar_t hwnd_str[32]{};
        wsprintfW(hwnd_str, L"%I64u", (unsigned long long)(ULONG_PTR)(HWND)owner);
        req += std::wstring(L"owner=") + hwnd_str + L"\r\n";
    }
    for (size_t i = 0; i < st.filter_names.size(); ++i) {
        req += L"filter=" + sanitize_wire_value(st.filter_names[i]) + L"|" +
               sanitize_wire_value(st.filter_specs[i]) + L"\r\n";
    }
    req += L"result_path=" + res_path + L"\r\n";
    req += L"ready_path=" + rdy_path + L"\r\n";

    if (!write_utf16le(req_path, req)) {
        hook_log(L"write request failed path=\"%ls\"", req_path.c_str());
        if (out_failed) *out_failed = true;
        return false;
    }

    // Launch LightExplorer with --picker <req_path>
    const std::wstring exe = exe_path();
    std::wstring params = L"--picker \"" + req_path + L"\"";
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.lpVerb = L"open";
    sei.lpFile = exe.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) {
        hook_log(L"ShellExecuteExW failed err=%lu exe=\"%ls\" params=\"%ls\"", GetLastError(),
                 exe.c_str(), params.c_str());
        DeleteFileW(req_path.c_str());
        if (out_failed) *out_failed = true;
        return false;
    }
    hook_log(L"picker launched pid=%lu", GetProcessId(sei.hProcess));

    // Modal loop: keep the calling UI thread pumping messages while the LightExplorer picker is
    // open, and leave the owner disabled (same as the native dialog) until it closes.
    const bool disable_owner = owner && IsWindow(owner) && IsWindowEnabled(owner);
    if (disable_owner)
        EnableWindow(owner, FALSE);

    bool got_result = false;
    const DWORD start = GetTickCount();
    bool quit_requested = false;
    UINT quit_code = 0;
    for (;;) {
        if (GetFileAttributesW(rdy_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            got_result = true;
            break;
        }
        const DWORD elapsed = GetTickCount() - start;
        if (elapsed >= 300000)
            break;
        const DWORD remaining = 300000 - elapsed;
        const DWORD wait_ms = remaining < 40 ? remaining : 40;
        const DWORD wait = MsgWaitForMultipleObjects(1, &sei.hProcess, FALSE, wait_ms, QS_ALLINPUT);
        if (wait == WAIT_OBJECT_0) {
            // Picker process exited: allow a short flush window for the result files.
            for (int i = 0; i < 50; ++i) {
                if (GetFileAttributesW(rdy_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    got_result = true;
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
                    quit_requested = true;
                    quit_code = static_cast<UINT>(msg.wParam);
                    continue;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (quit_requested)
                break;
        }
    }

    if (disable_owner && IsWindow(owner))
        EnableWindow(owner, TRUE);
    CloseHandle(sei.hProcess);
    if (quit_requested)
        PostQuitMessage(static_cast<int>(quit_code));

    if (got_result) {
        const std::wstring result_text = read_utf16le(res_path);
        const std::wstring status = pick_line(result_text, L"status");
        if (status == L"ok") {
            st.result_paths = pick_lines_all(result_text, L"path");
            st.cancelled = st.result_paths.empty();
        }
    } else {
        hook_log(L"run_picker ended without ready file (timeout=%d quit=%d elapsed=%lu)",
                 (GetTickCount() - start) >= 300000 ? 1 : 0, quit_requested ? 1 : 0,
                 GetTickCount() - start);
        if (out_failed) *out_failed = true;
    }

    DeleteFileW(req_path.c_str());
    DeleteFileW(res_path.c_str());
    DeleteFileW(rdy_path.c_str());
    return !st.cancelled;
}

// IShellItem stub backed by a plain path
class PathShellItem final : public IShellItem {
public:
    explicit PathShellItem(std::wstring path) : path_(std::move(path)) {}

    ULONG STDMETHODCALLTYPE AddRef()  override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IShellItem) {
            *ppv = static_cast<IShellItem*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE BindToHandler(IBindCtx*, REFGUID, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetParent(IShellItem** parent) override {
        if (!parent) return E_POINTER;
        *parent = nullptr;
        const size_t slash = path_.find_last_of(L"\\/");
        if (slash == std::wstring::npos)
            return E_FAIL;
        std::wstring dir = path_.substr(0, slash);
        if (dir.size() == 2 && dir[1] == L':')
            dir += L'\\';
        if (dir.empty() || _wcsicmp(dir.c_str(), path_.c_str()) == 0)
            return E_FAIL;
        *parent = new PathShellItem(dir);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDisplayName(SIGDN sigdn, LPWSTR* name) override {
        if (!name) return E_POINTER;
        *name = nullptr;
        std::wstring out;
        if (sigdn == SIGDN_URL) {
            wchar_t url[4096]{};
            DWORD len = static_cast<DWORD>(std::size(url));
            if (SUCCEEDED(UrlCreateFromPathW(path_.c_str(), url, &len, 0)) && url[0])
                out = url;
        }
        if (out.empty()) {
            const bool full = sigdn == SIGDN_FILESYSPATH || sigdn == SIGDN_DESKTOPABSOLUTEPARSING ||
                              sigdn == SIGDN_DESKTOPABSOLUTEEDITING || sigdn == SIGDN_DESKTOPABSOLUTEPARSING;
            if (full) {
                out = path_;
            } else {
                const size_t slash = path_.find_last_of(L"\\/");
                out = slash == std::wstring::npos ? path_ : path_.substr(slash + 1);
                if (out.empty())
                    out = path_;
            }
        }
        *name = static_cast<LPWSTR>(CoTaskMemAlloc((out.size() + 1) * sizeof(wchar_t)));
        if (!*name) return E_OUTOFMEMORY;
        memcpy(*name, out.c_str(), (out.size() + 1) * sizeof(wchar_t));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAttributes(SFGAOF req, SFGAOF* out) override {
        if (!out) return E_POINTER;
        const DWORD attr = GetFileAttributesW(path_.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES)
            return HRESULT_FROM_WIN32(GetLastError());
        SFGAOF flags = SFGAO_FILESYSTEM | SFGAO_CANCOPY | SFGAO_CANMOVE;
        if (attr & FILE_ATTRIBUTE_DIRECTORY)
            flags |= SFGAO_FOLDER | SFGAO_STORAGE;
        *out = flags & req;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Compare(IShellItem* other, SICHINTF, int* order) override {
        if (!other) return E_INVALIDARG;
        PathShellItem* rhs = nullptr;
        if (FAILED(other->QueryInterface(IID_IShellItem, reinterpret_cast<void**>(&rhs))) || !rhs)
            return E_NOINTERFACE;
        const int cmp = _wcsicmp(path_.c_str(), rhs->path().c_str());
        rhs->Release();
        if (order) *order = cmp;
        return cmp == 0 ? S_OK : S_FALSE;
    }

    const std::wstring& path() const { return path_; }

private:
    std::atomic<ULONG> refs_{ 1 };
    std::wstring path_;
};

// Minimal IEnumShellItems over a copied path vector.
class PathShellItemEnumerator final : public IEnumShellItems {
public:
    PathShellItemEnumerator(std::vector<std::wstring> paths, size_t index = 0)
        : paths_(std::move(paths)), index_(index) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IEnumShellItems) {
            *ppv = static_cast<IEnumShellItems*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG count, IShellItem** items, ULONG* fetched) override {
        if (!items) return E_POINTER;
        ULONG n = 0;
        while (n < count && index_ < paths_.size()) {
            items[n] = new PathShellItem(paths_[index_]);
            ++n;
            ++index_;
        }
        if (fetched) *fetched = n;
        return n == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG count) override {
        index_ += count;
        if (index_ > paths_.size()) index_ = paths_.size();
        return index_ < paths_.size() ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Reset() override { index_ = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE Clone(IEnumShellItems** out) override {
        if (!out) return E_POINTER;
        *out = new PathShellItemEnumerator(paths_, index_);
        return S_OK;
    }

private:
    std::atomic<ULONG> refs_{ 1 };
    std::vector<std::wstring> paths_;
    size_t index_ = 0;
};

// IShellItemArray stub
class PathShellItemArray final : public IShellItemArray {
public:
    explicit PathShellItemArray(std::vector<std::wstring> paths) {
        for (auto& p : paths)
            items_.push_back(new PathShellItem(std::move(p)));
    }
    ~PathShellItemArray() {
        for (auto* i : items_) i->Release();
    }
    ULONG STDMETHODCALLTYPE AddRef()  override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IShellItemArray) {
            *ppv = static_cast<IShellItemArray*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE BindToHandler(IBindCtx*, REFGUID, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPropertyStore(GETPROPERTYSTOREFLAGS, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPropertyDescriptionList(REFPROPERTYKEY, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetAttributes(SIATTRIBFLAGS, SFGAOF req, SFGAOF* out) override {
        if (!out) return E_POINTER;
        if (items_.empty()) return E_FAIL;
        SFGAOF flags = SFGAO_FILESYSTEM;
        bool all_dirs = true;
        for (auto* item : items_) {
            const DWORD attr = GetFileAttributesW(item->path().c_str());
            if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
                all_dirs = false;
        }
        if (all_dirs) flags |= SFGAO_FOLDER;
        *out = flags & req;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCount(DWORD* count) override {
        if (!count) return E_POINTER;
        *count = static_cast<DWORD>(items_.size());
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetItemAt(DWORD idx, IShellItem** item) override {
        if (!item) return E_POINTER;
        if (idx >= items_.size()) return E_INVALIDARG;
        *item = items_[idx];
        (*item)->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumItems(IEnumShellItems** out) override {
        if (!out) return E_POINTER;
        std::vector<std::wstring> paths;
        paths.reserve(items_.size());
        for (auto* item : items_) paths.push_back(item->path());
        *out = new PathShellItemEnumerator(std::move(paths));
        return S_OK;
    }

private:
    std::atomic<ULONG> refs_{ 1 };
    std::vector<PathShellItem*> items_;
};

// The main IFileDialog implementation: IFileDialog + IFileDialog2 + IFileOpenDialog/IFileSaveDialog.
class LightFileDialog final : public IFileOpenDialog, public IFileSaveDialog, public IFileDialog2,
                              public IFileDialogCustomize, public IObjectWithSite,
                              public IInternetSecurityManager, public IOleWindow {
public:
    explicit LightFileDialog(bool save) {
        state_.is_save = save;
        state_.options = save ? (FOS_PATHMUSTEXIST | FOS_NOREADONLYRETURN | FOS_OVERWRITEPROMPT |
                                 FOS_NOCHANGEDIR)
                              : (FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR);
        create_native_dialog();
    }
    ~LightFileDialog() {
        for (auto& e : state_.events) {
            if (e.second) e.second->Release();
        }
        if (site_) site_->Release();
        if (native_open_) native_open_->Release();
        if (native_save_) native_save_->Release();
        if (native_dialog_) native_dialog_->Release();
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IFileDialog || riid == IID_IModalWindow) {
            *ppv = static_cast<IFileDialog*>(static_cast<IFileOpenDialog*>(this));
            AddRef();
            return S_OK;
        }
        if (!state_.is_save && riid == IID_IFileOpenDialog) {
            *ppv = static_cast<IFileOpenDialog*>(this);
            AddRef();
            return S_OK;
        }
        if (state_.is_save && riid == IID_IFileSaveDialog) {
            *ppv = static_cast<IFileSaveDialog*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IFileDialog2) {
            *ppv = static_cast<IFileDialog2*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IFileDialogCustomize) {
            *ppv = static_cast<IFileDialogCustomize*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IObjectWithSite) {
            *ppv = static_cast<IObjectWithSite*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IInternetSecurityManager) {
            *ppv = static_cast<IInternetSecurityManager*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IOleWindow) {
            *ppv = static_cast<IOleWindow*>(this);
            AddRef();
            return S_OK;
        }
        wchar_t gs[64]{};
        StringFromGUID2(riid, gs, 64);
        if (native_dialog_) {
            void* native_iface = nullptr;
            if (SUCCEEDED(native_dialog_->QueryInterface(riid, &native_iface)) && native_iface) {
                *ppv = native_iface;
                force_native_ = true;
                hook_log(L"QueryInterface %ls delegated to native (save=%d)", gs,
                         state_.is_save ? 1 : 0);
                return S_OK;
            }
        }
        hook_log(L"QueryInterface UNSUPPORTED %ls is_save=%d", gs, state_.is_save ? 1 : 0);
        return E_NOINTERFACE;
    }

    // IModalWindow
    HRESULT STDMETHODCALLTYPE Show(HWND owner) override {
        owner_hwnd_ = owner;
        hook_log(L"Show is_save=%d pick_folders=%d multi=%d options=0x%lx title=\"%ls\" filename=\"%ls\" initial_dir=\"%ls\" filters=%zu owner=%p native=%d",
                 state_.is_save ? 1 : 0, state_.pick_folders() ? 1 : 0, state_.multi_select() ? 1 : 0,
                 static_cast<unsigned long>(state_.options), state_.title.c_str(),
                 state_.filename.c_str(), state_.initial_dir.c_str(), state_.filter_names.size(),
                 static_cast<void*>(owner), force_native_ ? 1 : 0);
        if (force_native_)
            return show_native(owner);
        last_hr_ = S_OK;
        state_.result_paths.clear();
        for (;;) {
            bool launch_failed = false;
            if (!run_picker(state_, owner, &launch_failed)) {
                if (launch_failed) {
                    hook_log(L"LightExplorer picker unavailable -> native fallback");
                    return show_native(owner);
                }
                hook_log(L"Show result=cancel hr=0x800704c7");
                state_.result_paths.clear();
                last_hr_ = HRESULT_FROM_WIN32(ERROR_CANCELLED);
                return last_hr_;
            }
            hook_log(L"Show picked count=%zu path=\"%ls\"", state_.result_paths.size(),
                     state_.result_paths.empty() ? L"" : state_.result_paths.front().c_str());
            bool allow = true;
            for (auto& entry : state_.events) {
                if (entry.second &&
                    entry.second->OnFileOk(static_cast<IFileDialog*>(
                        static_cast<IFileOpenDialog*>(this))) == S_FALSE) {
                    allow = false;
                    break;
                }
            }
            if (allow)
                break;
            // Event sink rejected the selection: reopen with the picked item preselected.
            if (!state_.result_paths.empty()) {
                const std::wstring picked = state_.result_paths.front();
                const size_t slash = picked.find_last_of(L"\\/");
                if (slash != std::wstring::npos) {
                    state_.initial_dir = picked.substr(0, slash);
                    state_.filename = picked.substr(slash + 1);
                }
                state_.result_paths.clear();
            }
        }
        last_hr_ = S_OK;
        if (!state_.result_paths.empty()) {
            const std::wstring& picked = state_.result_paths.front();
            const size_t slash = picked.find_last_of(L"\\/");
            if (slash != std::wstring::npos)
                state_.filename = picked.substr(slash + 1);
        }
        return S_OK;
    }

    // IFileDialog
    HRESULT STDMETHODCALLTYPE SetFileTypes(UINT count, const COMDLG_FILTERSPEC* filters) override {
        hook_log(L"SetFileTypes count=%u", count);
        state_.filter_names.clear();
        state_.filter_specs.clear();
        for (UINT i = 0; i < count; ++i) {
            state_.filter_names.push_back(filters[i].pszName ? filters[i].pszName : L"");
            state_.filter_specs.push_back(filters[i].pszSpec ? filters[i].pszSpec : L"*.*");
        }
        if (state_.filter_index == 0)
            state_.filter_index = 1;
        if (native_dialog_)
            native_dialog_->SetFileTypes(count, filters);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFileTypeIndex(UINT idx) override {
        state_.filter_index = idx;
        if (native_dialog_) native_dialog_->SetFileTypeIndex(idx);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFileTypeIndex(UINT* idx) override {
        if (!idx) return E_POINTER;
        *idx = state_.filter_index;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Advise(IFileDialogEvents* sink, DWORD* cookie) override {
        hook_log(L"Advise sink=%p", static_cast<void*>(sink));
        if (!sink || !cookie) return E_POINTER;
        const DWORD c = ++state_.next_event_cookie;
        sink->AddRef();
        state_.events.emplace_back(c, sink);
        *cookie = c;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Unadvise(DWORD cookie) override {
        for (auto it = state_.events.begin(); it != state_.events.end(); ++it) {
            if (it->first == cookie) {
                if (it->second) it->second->Release();
                state_.events.erase(it);
                return S_OK;
            }
        }
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE SetOptions(FILEOPENDIALOGOPTIONS opts) override {
        state_.options = opts;
        hook_log(L"SetOptions 0x%lx", static_cast<unsigned long>(opts));
        if (native_dialog_) native_dialog_->SetOptions(opts);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetOptions(FILEOPENDIALOGOPTIONS* opts) override {
        if (!opts) return E_POINTER;
        *opts = state_.options;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetDefaultFolder(IShellItem* si) override {
        hook_log(L"SetDefaultFolder");
        if (native_dialog_) native_dialog_->SetDefaultFolder(si);
        return set_folder_from_si(si, false);
    }
    HRESULT STDMETHODCALLTYPE SetFolder(IShellItem* si) override {
        hook_log(L"SetFolder");
        if (native_dialog_) native_dialog_->SetFolder(si);
        return set_folder_from_si(si, true);
    }
    HRESULT STDMETHODCALLTYPE GetFolder(IShellItem** si) override {
        if (!si) return E_POINTER;
        std::wstring p = state_.initial_dir;
        if (p.empty() && !state_.result_paths.empty()) {
            p = state_.result_paths.front();
            const size_t slash = p.find_last_of(L"\\/");
            if (slash != std::wstring::npos)
                p = p.substr(0, slash);
        }
        if (p.empty()) return E_FAIL;
        *si = new PathShellItem(p);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentSelection(IShellItem** si) override {
        if (!si) return E_POINTER;
        if (state_.result_paths.empty()) return E_FAIL;
        *si = new PathShellItem(state_.result_paths.front());
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFileName(LPCWSTR name) override {
        hook_log(L"SetFileName \"%ls\"", name ? name : L"");
        if (name) state_.filename = name;
        if (native_dialog_ && name) native_dialog_->SetFileName(name);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFileName(LPWSTR* name) override {
        if (!name) return E_POINTER;
        std::wstring fn = state_.filename;
        if (fn.empty() && !state_.result_paths.empty()) {
            fn = state_.result_paths.front();
            const size_t slash = fn.find_last_of(L"\\/");
            if (slash != std::wstring::npos)
                fn = fn.substr(slash + 1);
        }
        *name = static_cast<LPWSTR>(CoTaskMemAlloc((fn.size() + 1) * sizeof(wchar_t)));
        if (!*name) return E_OUTOFMEMORY;
        memcpy(*name, fn.c_str(), (fn.size() + 1) * sizeof(wchar_t));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTitle(LPCWSTR title) override {
        hook_log(L"SetTitle \"%ls\"", title ? title : L"");
        if (title) state_.title = title;
        if (native_dialog_ && title) native_dialog_->SetTitle(title);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetOkButtonLabel(LPCWSTR label) override {
        if (label) state_.ok_label = label;
        if (native_dialog_ && label) native_dialog_->SetOkButtonLabel(label);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFileNameLabel(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetResult(IShellItem** si) override {
        if (!si) return E_POINTER;
        if (state_.result_paths.empty()) return E_FAIL;
        *si = new PathShellItem(state_.result_paths.front());
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE AddPlace(IShellItem*, FDAP) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetDefaultExtension(LPCWSTR ext) override {
        hook_log(L"SetDefaultExtension \"%ls\"", ext ? ext : L"");
        if (ext) state_.default_ext = ext;
        if (native_dialog_ && ext) native_dialog_->SetDefaultExtension(ext);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Close(HRESULT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetClientGuid(REFGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ClearClientData() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetFilter(IShellItemFilter*) override { return S_OK; }

    // IFileOpenDialog extra
    HRESULT STDMETHODCALLTYPE GetResults(IShellItemArray** items) override {
        if (!items) return E_POINTER;
        if (state_.result_paths.empty()) return E_FAIL;
        *items = new PathShellItemArray(state_.result_paths);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSelectedItems(IShellItemArray** items) override {
        return GetResults(items);
    }

    // IFileSaveDialog extra
    HRESULT STDMETHODCALLTYPE SetSaveAsItem(IShellItem* si) override {
        if (!si) return E_POINTER;
        LPWSTR name = nullptr;
        if (SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name) {
            std::wstring p = name;
            CoTaskMemFree(name);
            const DWORD attr = GetFileAttributesW(p.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
                state_.initial_dir = p;
            } else {
                const size_t slash = p.find_last_of(L"\\/");
                if (slash != std::wstring::npos) {
                    state_.initial_dir = p.substr(0, slash);
                    state_.filename = p.substr(slash + 1);
                }
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetProperties(IPropertyStore*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetCollectedProperties(IPropertyDescriptionList*, BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetProperties(IPropertyStore**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ApplyProperties(IShellItem*, IPropertyStore*, HWND, IFileOperationProgressSink*) override { return S_OK; }

    // IFileDialog2 extra
    HRESULT STDMETHODCALLTYPE SetCancelButtonLabel(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetNavigationRoot(IShellItem* si) override {
        if (!state_.is_save && state_.initial_dir.empty())
            return set_folder_from_si(si, false);
        return S_OK;
    }

    // IFileDialogCustomize: accepted for compatibility; custom controls are not rendered.
    HRESULT STDMETHODCALLTYPE EnableOpenDropDown(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE AddMenu(DWORD, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE AddPushButton(DWORD, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE AddComboBox(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE AddRadioButtonList(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE AddCheckButton(DWORD, LPCWSTR, WINBOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE AddEditBox(DWORD, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE AddSeparator(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE AddText(DWORD, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetControlLabel(DWORD, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetControlState(DWORD, CDCONTROLSTATEF* state) override {
        if (state) *state = CDCS_VISIBLE | CDCS_ENABLED;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetControlState(DWORD, CDCONTROLSTATEF) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetEditBoxText(DWORD, WCHAR** text) override {
        if (!text) return E_POINTER;
        const wchar_t* empty = L"";
        *text = static_cast<WCHAR*>(CoTaskMemAlloc(sizeof(wchar_t)));
        if (!*text) return E_OUTOFMEMORY;
        (*text)[0] = empty[0];
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetEditBoxText(DWORD, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetCheckButtonState(DWORD, WINBOOL* checked) override {
        if (checked) *checked = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetCheckButtonState(DWORD, WINBOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE AddControlItem(DWORD, DWORD, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE RemoveControlItem(DWORD, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE RemoveAllControlItems(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetControlItemState(DWORD, DWORD, CDCONTROLSTATEF* state) override {
        if (state) *state = CDCS_VISIBLE | CDCS_ENABLED;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetControlItemState(DWORD, DWORD, CDCONTROLSTATEF) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetSelectedControlItem(DWORD, DWORD* item) override {
        if (item) *item = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSelectedControlItem(DWORD, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE StartVisualGroup(DWORD, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EndVisualGroup() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE MakeProminent(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetControlItemText(DWORD, DWORD, LPCWSTR) override { return S_OK; }

    // IObjectWithSite
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) override {
        hook_log(L"SetSite %p", static_cast<void*>(site));
        if (native_dialog_) {
            IObjectWithSite* nsite = nullptr;
            if (SUCCEEDED(native_dialog_->QueryInterface(IID_IObjectWithSite,
                                                         reinterpret_cast<void**>(&nsite))) && nsite) {
                nsite->SetSite(site);
                nsite->Release();
            }
        }
        if (site_) site_->Release();
        site_ = site;
        if (site_) {
            site_->AddRef();
            IOleWindow* ow = nullptr;
            if (SUCCEEDED(site->QueryInterface(IID_IOleWindow, reinterpret_cast<void**>(&ow))) && ow) {
                HWND h = nullptr;
                if (SUCCEEDED(ow->GetWindow(&h)) && h) owner_hwnd_ = h;
                ow->Release();
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (!site_) return E_FAIL;
        return site_->QueryInterface(riid, ppv);
    }

    // IInternetSecurityManager (minimal permissive implementation)
    HRESULT STDMETHODCALLTYPE SetSecuritySite(IInternetSecurityMgrSite*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetSecuritySite(IInternetSecurityMgrSite** site) override {
        if (site) *site = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE MapUrlToZone(LPCWSTR, DWORD* zone, DWORD) override {
        if (zone) *zone = URLZONE_LOCAL_MACHINE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSecurityId(LPCWSTR, BYTE*, DWORD*, DWORD_PTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ProcessUrlAction(LPCWSTR, DWORD, BYTE* policy, DWORD cbPolicy,
                                               BYTE*, DWORD, DWORD, DWORD) override {
        if (policy && cbPolicy) memset(policy, 0, cbPolicy);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryCustomPolicy(LPCWSTR, REFGUID, BYTE**, DWORD*, BYTE*, DWORD, DWORD) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetZoneMapping(DWORD, LPCWSTR, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetZoneMappings(DWORD, IEnumString**, DWORD) override { return E_NOTIMPL; }

    // IOleWindow
    HRESULT STDMETHODCALLTYPE GetWindow(HWND* hwnd) override {
        if (!hwnd) return E_POINTER;
        *hwnd = owner_hwnd_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }

private:
    void create_native_dialog()
    {
        wchar_t sysdir[MAX_PATH * 2]{};
        if (GetSystemDirectoryW(sysdir, static_cast<UINT>(std::size(sysdir))) == 0)
            return;
        const std::wstring path = std::wstring(sysdir) + L"\\comdlg32.dll";
        HMODULE comdlg = LoadLibraryW(path.c_str());
        if (!comdlg) {
            hook_log(L"native fallback: LoadLibrary comdlg32 failed err=%lu", GetLastError());
            return;
        }
        using DllGetClassObjectFn = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
        auto get_class = reinterpret_cast<DllGetClassObjectFn>(
            GetProcAddress(comdlg, "DllGetClassObject"));
        if (!get_class) {
            hook_log(L"native fallback: comdlg32 DllGetClassObject missing");
            return;
        }
        IClassFactory* factory = nullptr;
        const CLSID cls = state_.is_save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
        HRESULT hr = get_class(cls, IID_IClassFactory, reinterpret_cast<LPVOID*>(&factory));
        if (FAILED(hr) || !factory) {
            hook_log(L"native fallback: DllGetClassObject failed hr=0x%lx",
                     static_cast<unsigned long>(hr));
            return;
        }
        hr = factory->CreateInstance(nullptr, IID_IFileDialog,
                                     reinterpret_cast<void**>(&native_dialog_));
        factory->Release();
        if (FAILED(hr) || !native_dialog_) {
            hook_log(L"native fallback: CreateInstance failed hr=0x%lx",
                     static_cast<unsigned long>(hr));
            return;
        }
        if (state_.is_save)
            native_dialog_->QueryInterface(IID_IFileSaveDialog,
                                           reinterpret_cast<void**>(&native_save_));
        else
            native_dialog_->QueryInterface(IID_IFileOpenDialog,
                                           reinterpret_cast<void**>(&native_open_));
        native_dialog_->SetOptions(state_.options);
        hook_log(L"native fallback created ok save=%d", state_.is_save ? 1 : 0);
    }

    HRESULT show_native(HWND owner)
    {
        if (!native_dialog_) {
            last_hr_ = HRESULT_FROM_WIN32(ERROR_CANCELLED);
            return last_hr_;
        }
        hook_log(L"show_native is_save=%d", state_.is_save ? 1 : 0);
        HRESULT hr = native_dialog_->Show(owner);
        state_.result_paths.clear();
        if (SUCCEEDED(hr)) {
            if (state_.is_save && native_save_) {
                IShellItem* item = nullptr;
                if (SUCCEEDED(native_save_->GetResult(&item)) && item) {
                    LPWSTR p = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                        state_.result_paths.emplace_back(p);
                        CoTaskMemFree(p);
                    }
                    item->Release();
                }
            } else if (!state_.is_save && native_open_) {
                IShellItemArray* arr = nullptr;
                if (SUCCEEDED(native_open_->GetResults(&arr)) && arr) {
                    DWORD count = 0;
                    arr->GetCount(&count);
                    for (DWORD i = 0; i < count; ++i) {
                        IShellItem* item = nullptr;
                        if (SUCCEEDED(arr->GetItemAt(i, &item)) && item) {
                            LPWSTR p = nullptr;
                            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                                state_.result_paths.emplace_back(p);
                                CoTaskMemFree(p);
                            }
                            item->Release();
                        }
                    }
                    arr->Release();
                }
            }
        }
        hook_log(L"show_native hr=0x%lx count=%zu", static_cast<unsigned long>(hr),
                 state_.result_paths.size());
        last_hr_ = SUCCEEDED(hr) ? S_OK : hr;
        return hr;
    }

    HRESULT set_folder_from_si(IShellItem* si, bool force) {
        if (!si) return E_POINTER;
        if (!force && !state_.initial_dir.empty())
            return S_OK;
        LPWSTR name = nullptr;
        if (SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name) {
            state_.initial_dir = name;
            CoTaskMemFree(name);
            return S_OK;
        }
        if (SUCCEEDED(si->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &name)) && name) {
            state_.initial_dir = name;
            CoTaskMemFree(name);
        }
        return S_OK;
    }

    std::atomic<ULONG> refs_{ 1 };
    PickState state_;
    HRESULT last_hr_ = S_OK;
    IUnknown* site_ = nullptr;
    HWND owner_hwnd_ = nullptr;
    IFileDialog* native_dialog_ = nullptr;
    IFileOpenDialog* native_open_ = nullptr;
    IFileSaveDialog* native_save_ = nullptr;
    bool force_native_ = false;
};

class FileDialogFactory final : public IClassFactory {
public:
    explicit FileDialogFactory(bool save) : save_(save) {}
    ULONG STDMETHODCALLTYPE AddRef()  override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this); AddRef(); return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        wchar_t gs[64]{};
        StringFromGUID2(riid, gs, 64);
        hook_log(L"CreateInstance riid=%ls save=%d", gs, save_ ? 1 : 0);
        auto* obj = new LightFileDialog(save_);
        const HRESULT hr = obj->QueryInterface(riid, ppv);
        obj->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
private:
    std::atomic<ULONG> refs_{ 1 };
    bool save_;
};

// DLL-level server lock count
std::atomic<long> g_lock_count{ 0 };
std::atomic<long> g_obj_count{ 0 };

}  // namespace

extern "C" {

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    return TRUE;
}

static HRESULT native_comdlg_class_object(REFCLSID clsid, REFIID riid, LPVOID* ppv)
{
    wchar_t sysdir[MAX_PATH * 2]{};
    if (GetSystemDirectoryW(sysdir, static_cast<UINT>(std::size(sysdir))) == 0)
        return E_FAIL;
    const std::wstring path = std::wstring(sysdir) + L"\\comdlg32.dll";
    HMODULE comdlg = LoadLibraryW(path.c_str());
    if (!comdlg)
        return HRESULT_FROM_WIN32(GetLastError());
    using DllGetClassObjectFn = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
    auto get_class = reinterpret_cast<DllGetClassObjectFn>(
        GetProcAddress(comdlg, "DllGetClassObject"));
    if (!get_class)
        return CLASS_E_CLASSNOTAVAILABLE;
    return get_class(clsid, riid, ppv);
}

static bool hooks_enabled()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\LightExplorer", 0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;
    DWORD value = 0, type = 0, bytes = sizeof(value);
    const LONG r = RegQueryValueExW(key, L"HooksEnabled", nullptr, &type,
                                    reinterpret_cast<BYTE*>(&value), &bytes);
    RegCloseKey(key);
    return r == ERROR_SUCCESS && type == REG_DWORD && value == 1;
}

HRESULT STDMETHODCALLTYPE DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* ppv)
{
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    // Real OFF: even if an app still has this COM DLL mapped from an earlier dialog,
    // hand it the genuine comdlg32 factory so Windows dialogs are 100% stock again.
    if (!hooks_enabled())
        return native_comdlg_class_object(clsid, riid, ppv);
    bool save = false;
    if (clsid == kOpenDlgClsid)       save = false;
    else if (clsid == kSaveDlgClsid)  save = true;
    else return CLASS_E_CLASSNOTAVAILABLE;
    wchar_t gs[64]{};
    StringFromGUID2(riid, gs, 64);
    // The Windows 11 WinRT picker host uses the private IFileDialogPrivate ABI and converts the
    // result to a StorageFile. Hand it the genuine system dialog directly so WinRT pickers
    // (Media Player, Photos, etc.) stay completely stable; our wrapper cannot safely reproduce
    // that private conversion.
    wchar_t self[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    const wchar_t* base = wcsrchr(self, L'\\');
    base = base ? base + 1 : self;
    if (_wcsicmp(base, L"PickerHost.exe") == 0) {
        hook_log(L"DllGetClassObject %ls riid=%ls -> PickerHost native passthrough",
                 save ? L"FileSaveDialog" : L"FileOpenDialog", gs);
        return native_comdlg_class_object(clsid, riid, ppv);
    }
    hook_log(L"DllGetClassObject %ls riid=%ls", save ? L"FileSaveDialog" : L"FileOpenDialog", gs);
    auto* f = new FileDialogFactory(save);
    ++g_obj_count;
    const HRESULT hr = f->QueryInterface(riid, ppv);
    f->Release();
    if (FAILED(hr)) --g_obj_count;
    return hr;
}

HRESULT STDMETHODCALLTYPE DllCanUnloadNow()
{
    return (g_lock_count == 0 && g_obj_count == 0) ? S_OK : S_FALSE;
}

HRESULT STDMETHODCALLTYPE DllRegisterServer()   { return S_OK; }
HRESULT STDMETHODCALLTYPE DllUnregisterServer() { return S_OK; }

}  // extern "C"
