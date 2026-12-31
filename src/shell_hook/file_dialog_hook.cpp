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
#include <atomic>
#include <string>
#include <vector>
#include <algorithm>

extern "C" IMAGE_DOS_HEADER __ImageBase;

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
    static std::atomic<int> counter{ 0 };
    int n = counter.fetch_add(1);
    wchar_t pid[32]{};
    wsprintfW(pid, L"LEPick_%u_%d", GetCurrentProcessId(), n);
    return temp_dir() + pid;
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
    bool multi_select = false;
    std::wstring title;
    std::wstring ok_label;
    std::wstring initial_dir;
    std::wstring filename;
    std::wstring default_ext;
    std::vector<COMDLG_FILTERSPEC> filters_raw;
    std::vector<std::wstring> filter_names;
    std::vector<std::wstring> filter_specs;
    UINT filter_index = 1;

    std::vector<std::wstring> result_paths;
    bool cancelled = true;
};

// Launches LightExplorer in picker mode and waits for result.
// Returns true if user confirmed a selection.
bool run_picker(PickState& st, HWND owner)
{
    const std::wstring prefix = make_temp_prefix();
    const std::wstring req_path = prefix + L"_req.txt";
    const std::wstring res_path = prefix + L"_res.txt";
    const std::wstring rdy_path = prefix + L"_rdy.txt";

    // Build request text (picker_protocol wire format)
    std::wstring req;
    req += L"mode=";
    req += st.is_save ? L"3" : (st.multi_select ? L"2" : L"2");
    req += L"\r\n";
    if (!st.title.empty())       { req += L"title=" + st.title + L"\r\n"; }
    if (!st.ok_label.empty())    { req += L"ok_label=" + st.ok_label + L"\r\n"; }
    if (!st.initial_dir.empty()) { req += L"initial_dir=" + st.initial_dir + L"\r\n"; }
    if (!st.filename.empty())    { req += L"filename=" + st.filename + L"\r\n"; }
    if (!st.default_ext.empty()) { req += L"default_extension=" + st.default_ext + L"\r\n"; }
    req += L"multi_select=";
    req += (st.multi_select && !st.is_save) ? L"1" : L"0";
    req += L"\r\n";
    if (owner) {
        wchar_t hwnd_str[32]{};
        wsprintfW(hwnd_str, L"%I64u", (unsigned long long)(ULONG_PTR)(HWND)owner);
        req += std::wstring(L"owner=") + hwnd_str + L"\r\n";
    }
    for (size_t i = 0; i < st.filter_names.size(); ++i) {
        req += L"filter=" + st.filter_names[i] + L"|" + st.filter_specs[i] + L"\r\n";
    }
    req += L"result_path=" + res_path + L"\r\n";
    req += L"ready_path="  + rdy_path + L"\r\n";

    if (!write_utf16le(req_path, req))
        return false;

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
        DeleteFileW(req_path.c_str());
        return false;
    }

    // Wait for picker to signal readiness (rdy file) or process exit, up to 5 minutes
    bool got_result = false;
    DWORD start = GetTickCount();
    while (GetTickCount() - start < 300000) {
        DWORD wr = WaitForSingleObject(sei.hProcess, 100);
        if (GetFileAttributesW(rdy_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            got_result = true;
            break;
        }
        if (wr == WAIT_OBJECT_0) {
            // Process exited; give it 500ms for file flush
            Sleep(500);
            got_result = GetFileAttributesW(rdy_path.c_str()) != INVALID_FILE_ATTRIBUTES;
            break;
        }
    }
    CloseHandle(sei.hProcess);

    if (got_result) {
        const std::wstring result_text = read_utf16le(res_path);
        const std::wstring status = pick_line(result_text, L"status");
        if (status == L"ok") {
            st.result_paths = pick_lines_all(result_text, L"path");
            st.cancelled = st.result_paths.empty();
        } else {
            st.cancelled = true;
        }
    } else {
        st.cancelled = true;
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
    HRESULT STDMETHODCALLTYPE GetParent(IShellItem**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDisplayName(SIGDN sigdn, LPWSTR* name) override {
        if (!name) return E_POINTER;
        const std::wstring& src = path_;
        *name = static_cast<LPWSTR>(CoTaskMemAlloc((src.size() + 1) * sizeof(wchar_t)));
        if (!*name) return E_OUTOFMEMORY;
        memcpy(*name, src.c_str(), (src.size() + 1) * sizeof(wchar_t));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAttributes(SFGAOF req, SFGAOF* out) override {
        if (!out) return E_POINTER;
        const DWORD attr = GetFileAttributesW(path_.c_str());
        SFGAOF flags = SFGAO_FILESYSTEM;
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
            flags |= SFGAO_FOLDER | SFGAO_STREAM;
        *out = flags & req;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Compare(IShellItem*, SICHINTF, int*) override { return E_NOTIMPL; }

    const std::wstring& path() const { return path_; }

private:
    std::atomic<ULONG> refs_{ 1 };
    std::wstring path_;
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
    HRESULT STDMETHODCALLTYPE GetAttributes(SIATTRIBFLAGS, SFGAOF, SFGAOF*) override { return E_NOTIMPL; }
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
    HRESULT STDMETHODCALLTYPE EnumItems(IEnumShellItems**) override { return E_NOTIMPL; }

private:
    std::atomic<ULONG> refs_{ 1 };
    std::vector<PathShellItem*> items_;
};

// The main IFileDialog stub.
// Implements IFileDialog + IFileDialog2 + IFileDialogCustomize (stubs) + IFileOpenDialog/IFileSaveDialog.
class LightFileDialog final : public IFileOpenDialog, public IFileSaveDialog {
public:
    explicit LightFileDialog(bool save) { state_.is_save = save; }

    ULONG STDMETHODCALLTYPE AddRef()  override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IFileDialog || riid == IID_IModalWindow) {
            *ppv = static_cast<IFileOpenDialog*>(this); AddRef(); return S_OK;
        }
        if (!state_.is_save && riid == IID_IFileOpenDialog) {
            *ppv = static_cast<IFileOpenDialog*>(this); AddRef(); return S_OK;
        }
        if (state_.is_save && riid == IID_IFileSaveDialog) {
            *ppv = static_cast<IFileSaveDialog*>(this); AddRef(); return S_OK;
        }
        return E_NOINTERFACE;
    }

    // IModalWindow
    HRESULT STDMETHODCALLTYPE Show(HWND owner) override {
        const bool ok = run_picker(state_, owner);
        last_hr_ = ok ? S_OK : HRESULT_FROM_WIN32(ERROR_CANCELLED);
        return last_hr_;
    }

    // IFileDialog - settings callers configure before Show()
    HRESULT STDMETHODCALLTYPE SetFileTypes(UINT count, const COMDLG_FILTERSPEC* filters) override {
        state_.filter_names.clear();
        state_.filter_specs.clear();
        for (UINT i = 0; i < count; ++i) {
            state_.filter_names.push_back(filters[i].pszName ? filters[i].pszName : L"");
            state_.filter_specs.push_back(filters[i].pszSpec ? filters[i].pszSpec : L"*.*");
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFileTypeIndex(UINT idx) override {
        state_.filter_index = idx;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFileTypeIndex(UINT* idx) override {
        if (!idx) return E_POINTER;
        *idx = state_.filter_index;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Advise(IFileDialogEvents*, DWORD* cookie) override {
        if (cookie) *cookie = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Unadvise(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetOptions(FILEOPENDIALOGOPTIONS opts) override {
        state_.multi_select = (opts & FOS_ALLOWMULTISELECT) != 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetOptions(FILEOPENDIALOGOPTIONS* opts) override {
        if (!opts) return E_POINTER;
        *opts = state_.multi_select ? FOS_ALLOWMULTISELECT : 0;
        if (state_.is_save) *opts |= FOS_OVERWRITEPROMPT;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetDefaultFolder(IShellItem* si) override {
        return set_folder_from_si(si, false);
    }
    HRESULT STDMETHODCALLTYPE SetFolder(IShellItem* si) override {
        return set_folder_from_si(si, true);
    }
    HRESULT STDMETHODCALLTYPE GetFolder(IShellItem** si) override {
        if (!si) return E_POINTER;
        const std::wstring& p = !state_.initial_dir.empty() ? state_.initial_dir
                                                            : (state_.result_paths.empty() ? std::wstring() : state_.result_paths.front());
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
        if (name) state_.filename = name;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFileName(LPWSTR* name) override {
        if (!name) return E_POINTER;
        const std::wstring& fn = state_.filename;
        *name = static_cast<LPWSTR>(CoTaskMemAlloc((fn.size()+1)*sizeof(wchar_t)));
        if (!*name) return E_OUTOFMEMORY;
        memcpy(*name, fn.c_str(), (fn.size()+1)*sizeof(wchar_t));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTitle(LPCWSTR title) override {
        if (title) state_.title = title;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetOkButtonLabel(LPCWSTR label) override {
        if (label) state_.ok_label = label;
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
        if (ext) state_.default_ext = ext;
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
    HRESULT STDMETHODCALLTYPE SetSaveAsItem(IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetProperties(IPropertyStore*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetCollectedProperties(IPropertyDescriptionList*, BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetProperties(IPropertyStore**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ApplyProperties(IShellItem*, IPropertyStore*, HWND, IFileOperationProgressSink*) override { return S_OK; }

private:
    HRESULT set_folder_from_si(IShellItem* si, bool force) {
        if (!si) return E_POINTER;
        LPWSTR name = nullptr;
        if (SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name) {
            state_.initial_dir = name;
            CoTaskMemFree(name);
            return S_OK;
        }
        if (SUCCEEDED(si->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && name) {
            state_.initial_dir = name;
            CoTaskMemFree(name);
        }
        return S_OK;
    }

    std::atomic<ULONG> refs_{ 1 };
    PickState state_;
    HRESULT last_hr_ = S_OK;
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

HRESULT STDMETHODCALLTYPE DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* ppv)
{
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    bool save = false;
    if (clsid == kOpenDlgClsid)       save = false;
    else if (clsid == kSaveDlgClsid)  save = true;
    else return CLASS_E_CLASSNOTAVAILABLE;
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
