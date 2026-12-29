// LightExplorer global file-dialog hook DLL (x64).
//
// Injected into allowed third-party GUI processes by LightExplorerHookHost.exe via a global
// WH_GETMESSAGE hook. Intercepts:
//   - comdlg32!GetOpenFileNameW/A, GetSaveFileNameW/A
//   - ole32/combase!CoCreateInstance(CLSID_FileOpenDialog/CLSID_FileSaveDialog)
// Every hook fails open: any picker error/timeout/missing exe calls the original Windows API
// immediately. The disabled flag file makes every hook call the original function directly.

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <tlhelp32.h>

#include "core/hook_recovery.h"
#include "core/model.h"
#include "core/picker_protocol.h"

namespace {

// ---------------------------------------------------------------------------
// Process-local config (read once per target process from the HKCU hook key).
// ---------------------------------------------------------------------------
struct HookConfig {
    bool valid = false;
    bool dev = false;
    bool dev_test = false;
    std::wstring exe_path;
    std::wstring exe_args;
    std::wstring dll_path;
    std::wstring state_dir;
    std::wstring events_file;
    std::wstring disabled_file;
    std::wstring dev_allow_file;
    std::wstring dev_allow;
    std::wstring test_auto;
};

std::wstring reg_read_string(const std::wstring& key_name, const wchar_t* name)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key_name.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS)
        return L"";
    DWORD type = 0, bytes = 0;
    std::wstring out;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) == ERROR_SUCCESS && type == REG_SZ &&
        bytes >= sizeof(wchar_t) && bytes <= 64 * 1024) {
        out.resize(bytes / sizeof(wchar_t));
        if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(out.data()), &bytes) != ERROR_SUCCESS)
            out.clear();
        while (!out.empty() && out.back() == L'\0')
            out.pop_back();
    }
    RegCloseKey(key);
    return out;
}

DWORD reg_read_dword(const std::wstring& key_name, const wchar_t* name)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key_name.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS)
        return 0;
    DWORD type = 0, value = 0, bytes = sizeof(value);
    const LONG rc = RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &bytes);
    RegCloseKey(key);
    return (rc == ERROR_SUCCESS && type == REG_DWORD) ? value : 0;
}

bool env_flag(const wchar_t* name)
{
    wchar_t buf[16]{};
    const DWORD n = GetEnvironmentVariableW(name, buf, 15);
    if (n == 0 || n >= 15)
        return false;
    return buf[0] == L'1' || buf[0] == L't' || buf[0] == L'T';
}

HookConfig load_config()
{
    HookConfig c;
    const bool force_dev = env_flag(L"LIGHTEXPLORER_HOOK_FORCE_DEV");
    const core::HookPaths prod = core::hook_paths(false);
    const core::HookPaths dev = core::hook_paths(true);
    bool use_dev = force_dev;
    if (!use_dev) {
        const bool prod_on = reg_read_dword(prod.registry_key, L"Enabled") != 0;
        const bool dev_on = reg_read_dword(dev.registry_key, L"Enabled") != 0 &&
                            reg_read_dword(dev.registry_key, L"DevTest") != 0;
        if (dev_on && !prod_on)
            use_dev = true;
    }
    const core::HookPaths& p = use_dev ? dev : prod;
    c.dev = use_dev;
    c.dev_test = use_dev;
    if (reg_read_dword(p.registry_key, L"Enabled") == 0)
        return c;
    c.exe_path = reg_read_string(p.registry_key, L"ExePath");
    c.exe_args = reg_read_string(p.registry_key, L"ExeArgs");
    c.dll_path = reg_read_string(p.registry_key, L"DllPath");
    c.state_dir = reg_read_string(p.registry_key, L"DataDir");
    if (c.state_dir.empty())
        c.state_dir = p.state_dir;
    c.events_file = c.state_dir + L"\\events.log";
    c.disabled_file = c.state_dir + L"\\disabled.flag";
    c.dev_allow_file = c.state_dir + L"\\dev_allow.txt";
    c.test_auto = reg_read_string(p.registry_key, L"TestAuto");
    if (c.dev_test) {
        std::wstring text;
        if (core::read_picker_text_file(c.dev_allow_file, text))
            c.dev_allow = text;
    }
    c.valid = !c.exe_path.empty() && !c.dll_path.empty();
    return c;
}

HookConfig g_config;
volatile LONG g_state = 0;  // 0 = unpatched, 1 = patching, 2 = patched/decision-final
thread_local int g_in_hook = 0;

bool hook_disabled()
{
    return !g_config.valid || g_config.exe_path.empty() ||
           GetFileAttributesW(g_config.disabled_file.c_str()) != INVALID_FILE_ATTRIBUTES;
}

void record_event(bool success, const std::wstring& reason)
{
    if (!g_config.valid || g_config.events_file.empty())
        return;
    const std::wstring line = core::hook_event_line(success, GetTickCount64(), reason) + L"\r\n";
    HANDLE file = CreateFileW(g_config.events_file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(file, line.data(), static_cast<DWORD>(line.size() * sizeof(wchar_t)), &written, nullptr);
    CloseHandle(file);
}

// ---------------------------------------------------------------------------
// Picker bridge: request file -> LightExplorer.exe --picker -> result file.
// ---------------------------------------------------------------------------
constexpr DWORD kReadyTimeoutMs = 8000;
constexpr DWORD kResultTimeoutMs = 10 * 60 * 1000;
constexpr DWORD kAfterResultExitMs = 1500;

enum class BridgeOutcome { Ok, Cancel, Failed };

std::wstring pid_tick_name()
{
    static volatile LONG counter = 1;
    return std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64()) + L"_" +
           std::to_wstring(InterlockedIncrement(&counter));
}

BridgeOutcome run_bridge(const std::wstring& owner_text, core::PickerRequest request,
                         std::vector<std::wstring>& paths_out, std::wstring& error_out)
{
    paths_out.clear();
    error_out.clear();
    if (GetFileAttributesW(g_config.exe_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        record_event(false, L"missing_exe");
        error_out = L"missing_picker_exe";
        return BridgeOutcome::Failed;
    }
    wchar_t temp[MAX_PATH * 2]{};
    const DWORD temp_len = GetTempPathW(static_cast<DWORD>(std::size(temp)), temp);
    if (temp_len == 0 || temp_len >= std::size(temp)) {
        record_event(false, L"temp_path");
        error_out = L"temp_path";
        return BridgeOutcome::Failed;
    }
    const std::wstring base = std::wstring(temp, temp_len) + L"LightExplorerPicker";
    CreateDirectoryW(base.c_str(), nullptr);
    const std::wstring dir = base + L"\\" + pid_tick_name();
    if (!CreateDirectoryW(dir.c_str(), nullptr)) {
        record_event(false, L"temp_dir");
        error_out = L"temp_dir";
        return BridgeOutcome::Failed;
    }
    const std::wstring req_path = dir + L"\\request.txt";
    const std::wstring ready_path = dir + L"\\ready.txt";
    const std::wstring result_path = dir + L"\\result.txt";
    request.owner = owner_text;
    request.result_path = result_path;
    request.ready_path = ready_path;
    request.auto_result = g_config.test_auto;
    if (!core::write_picker_text_file(req_path, core::picker_request_serialize(request))) {
        record_event(false, L"write_request");
        error_out = L"write_request";
        RemoveDirectoryW(dir.c_str());
        return BridgeOutcome::Failed;
    }

    std::wstring cmd = L"\"" + g_config.exe_path + L"\"";
    if (!g_config.exe_args.empty())
        cmd += L" " + g_config.exe_args;
    cmd += L" --picker \"" + req_path + L"\"";
    std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(g_config.exe_path.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                        &si, &pi)) {
        record_event(false, L"create_process");
        error_out = L"create_process";
        DeleteFileW(req_path.c_str());
        RemoveDirectoryW(dir.c_str());
        return BridgeOutcome::Failed;
    }
    CloseHandle(pi.hThread);
    HANDLE proc = pi.hProcess;

    // Wait for READY (window painted). Any timeout/early exit -> fail-open native dialog.
    const ULONGLONG start = GetTickCount64();
    bool ready = false;
    bool exited_prematurely = false;
    while (GetTickCount64() - start < kReadyTimeoutMs) {
        if (GetFileAttributesW(ready_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            ready = true;
            break;
        }
        if (WaitForSingleObject(proc, 0) == WAIT_OBJECT_0) {
            if (GetFileAttributesW(result_path.c_str()) == INVALID_FILE_ATTRIBUTES)
                exited_prematurely = true;
            break;
        }
        Sleep(20);
    }

    BridgeOutcome outcome = BridgeOutcome::Failed;
    if (!ready && !exited_prematurely && GetFileAttributesW(result_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        TerminateProcess(proc, 0);
        record_event(false, L"ready_timeout");
        error_out = L"ready_timeout";
    } else if (exited_prematurely) {
        record_event(false, L"exited_before_ready");
        error_out = L"exited_before_ready";
    } else {
        bool got_result = false;
        std::wstring result_text;
        const ULONGLONG wait_start = GetTickCount64();
        while (GetTickCount64() - wait_start < kResultTimeoutMs) {
            if (GetFileAttributesW(result_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                if (core::read_picker_text_file(result_path, result_text)) {
                    got_result = true;
                    break;
                }
            }
            if (WaitForSingleObject(proc, 0) == WAIT_OBJECT_0) {
                if (core::read_picker_text_file(result_path, result_text) && !result_text.empty()) {
                    got_result = true;
                } else {
                    record_event(false, L"exited_without_result");
                    error_out = L"exited_without_result";
                }
                break;
            }
            Sleep(30);
        }
        if (got_result) {
            const core::PickerResult result = core::picker_result_parse(result_text);
            if (result.status == core::PickerResult::Status::Ok && !result.paths.empty()) {
                paths_out = result.paths;
                outcome = BridgeOutcome::Ok;
                record_event(true, L"");
            } else if (result.status == core::PickerResult::Status::Cancel) {
                outcome = BridgeOutcome::Cancel;
                record_event(true, L"");
            } else {
                error_out = result.error.empty() ? L"picker_error" : result.error;
                record_event(false, L"picker_error:" + error_out);
                outcome = BridgeOutcome::Failed;
            }
        } else if (error_out.empty()) {
            TerminateProcess(proc, 0);
            record_event(false, L"result_timeout");
            error_out = L"result_timeout";
        }
    }

    // The picker disables its owner while open; always restore it when the bridge returns
    // (including on crash/timeout before the picker could re-enable it itself).
    if (!owner_text.empty()) {
        const unsigned long long value = _wcstoui64(owner_text.c_str(), nullptr, 10);
        HWND owner = reinterpret_cast<HWND>(static_cast<ULONG_PTR>(value));
        if (owner && IsWindow(owner))
            EnableWindow(owner, TRUE);
    }

    DeleteFileW(req_path.c_str());
    DeleteFileW(ready_path.c_str());
    DeleteFileW(result_path.c_str());
    if (WaitForSingleObject(proc, kAfterResultExitMs) == WAIT_TIMEOUT)
        TerminateProcess(proc, 0);
    CloseHandle(proc);
    RemoveDirectoryW(dir.c_str());
    return outcome;
}

std::wstring hwnd_text(HWND hwnd)
{
    return hwnd ? std::to_wstring(reinterpret_cast<ULONG_PTR>(hwnd)) : std::wstring(L"0");
}

// ---------------------------------------------------------------------------
// Shell items + IFileOpenDialog / IFileSaveDialog wrapper (single-interface classes).
// ---------------------------------------------------------------------------
HRESULT create_shell_item(const std::wstring& path, REFIID riid, void** out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (path.empty())
        return E_INVALIDARG;
    return SHCreateItemFromParsingName(path.c_str(), nullptr, riid, out);
}

class PickerItemArray final : public IShellItemArray {
public:
    explicit PickerItemArray(std::vector<std::wstring> paths) : paths_(std::move(paths)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IShellItemArray) {
            *ppv = static_cast<IShellItemArray*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG refs = InterlockedDecrement(&refs_);
        if (refs == 0) delete this;
        return refs;
    }
    HRESULT STDMETHODCALLTYPE BindToHandler(IBindCtx*, REFGUID, REFIID, void** ppv) override
    {
        if (ppv) *ppv = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyStore(GETPROPERTYSTOREFLAGS, REFIID, void** ppv) override
    {
        if (ppv) *ppv = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyDescriptionList(REFPROPERTYKEY, REFIID, void** ppv) override
    {
        if (ppv) *ppv = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetAttributes(SIATTRIBFLAGS, SFGAOF, SFGAOF* attrs) override
    {
        if (attrs) *attrs = 0;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetCount(DWORD* count) override
    {
        if (!count) return E_POINTER;
        *count = static_cast<DWORD>(paths_.size());
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetItemAt(DWORD index, IShellItem** item) override
    {
        if (!item) return E_POINTER;
        *item = nullptr;
        if (index >= paths_.size()) return E_INVALIDARG;
        return create_shell_item(paths_[index], IID_IShellItem, reinterpret_cast<void**>(item));
    }
    HRESULT STDMETHODCALLTYPE EnumItems(IEnumShellItems** out) override;

private:
    LONG refs_ = 1;
    std::vector<std::wstring> paths_;
};

class PickerEnumItems final : public IEnumShellItems {
public:
    PickerEnumItems(std::vector<std::wstring> paths, UINT index) : paths_(std::move(paths)), index_(index) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumShellItems) {
            *ppv = static_cast<IEnumShellItems*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG refs = InterlockedDecrement(&refs_);
        if (refs == 0) delete this;
        return refs;
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG count, IShellItem** items, ULONG* fetched) override
    {
        if (!items && count > 0) return E_POINTER;
        ULONG done = 0;
        while (done < count && index_ < paths_.size()) {
            IShellItem* item = nullptr;
            const HRESULT hr = create_shell_item(paths_[index_], IID_IShellItem, reinterpret_cast<void**>(&item));
            ++index_;
            if (FAILED(hr)) {
                if (fetched) *fetched = done;
                return hr;
            }
            items[done++] = item;
        }
        if (fetched) *fetched = done;
        return done == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG count) override
    {
        index_ = std::min<UINT>(static_cast<UINT>(paths_.size()), index_ + count);
        return index_ < paths_.size() ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Reset() override { index_ = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE Clone(IEnumShellItems** out) override
    {
        if (!out) return E_POINTER;
        *out = new PickerEnumItems(paths_, index_);
        return S_OK;
    }

private:
    LONG refs_ = 1;
    std::vector<std::wstring> paths_;
    UINT index_ = 0;
};

HRESULT STDMETHODCALLTYPE PickerItemArray::EnumItems(IEnumShellItems** out)
{
    if (!out) return E_POINTER;
    *out = new PickerEnumItems(paths_, 0);
    return S_OK;
}

using CoCreateInstanceFn = HRESULT(STDMETHODCALLTYPE*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
CoCreateInstanceFn g_orig_co = nullptr;
bool chain_in_hook_guard();

struct HookScope {
    HookScope() { ++g_in_hook; }
    ~HookScope() { --g_in_hook; }
};

class PickerCore {
public:
    explicit PickerCore(bool save) : save_(save) {}

    HRESULT set_file_types(UINT count, const COMDLG_FILTERSPEC* specs)
    {
        names_.clear();
        patterns_.clear();
        if (specs && count > 0) {
            for (UINT i = 0; i < count; ++i) {
                names_.push_back(specs[i].pszName ? specs[i].pszName : L"");
                patterns_.push_back(specs[i].pszSpec ? specs[i].pszSpec : L"*.*");
            }
        }
        return S_OK;
    }
    HRESULT set_file_type_index(UINT index) { file_type_index_ = index ? index : 1; return S_OK; }
    HRESULT get_file_type_index(UINT* index)
    {
        if (!index) return E_POINTER;
        *index = file_type_index_;
        return S_OK;
    }
    HRESULT advise(DWORD* cookie)
    {
        if (cookie) *cookie = 1;
        return S_OK;
    }
    HRESULT set_options(FILEOPENDIALOGOPTIONS options) { options_ = options; return S_OK; }
    HRESULT get_options(FILEOPENDIALOGOPTIONS* options)
    {
        if (!options) return E_POINTER;
        *options = options_;
        return S_OK;
    }
    HRESULT set_default_folder(IShellItem* item) { return copy_item_path(item, default_folder_); }
    HRESULT set_folder(IShellItem* item) { return copy_item_path(item, folder_); }
    HRESULT get_folder(IShellItem** item)
    {
        const std::wstring& path = !folder_.empty() ? folder_ : default_folder_;
        return create_shell_item(path, IID_IShellItem, reinterpret_cast<void**>(item));
    }
    HRESULT get_current_selection(IShellItem** item)
    {
        if (!item) return E_POINTER;
        *item = nullptr;
        if (last_result_.empty()) return E_FAIL;
        return create_shell_item(last_result_[0], IID_IShellItem, reinterpret_cast<void**>(item));
    }
    HRESULT set_file_name(LPCWSTR name) { file_name_ = name ? name : L""; return S_OK; }
    HRESULT get_file_name(LPWSTR* name)
    {
        if (!name) return E_POINTER;
        const std::wstring n = last_result_.empty() ? file_name_ : core::file_name(last_result_[0]);
        *name = static_cast<LPWSTR>(CoTaskMemAlloc((n.size() + 1) * sizeof(wchar_t)));
        if (!*name) return E_OUTOFMEMORY;
        memcpy(*name, n.c_str(), (n.size() + 1) * sizeof(wchar_t));
        return S_OK;
    }
    HRESULT set_title(LPCWSTR title) { title_ = title ? title : L""; return S_OK; }
    HRESULT set_ok_button_label(LPCWSTR label) { ok_label_ = label ? label : L""; return S_OK; }
    HRESULT set_file_name_label(LPCWSTR label) { filename_label_ = label ? label : L""; return S_OK; }
    HRESULT get_result(IShellItem** item)
    {
        if (fallback_) return fallback_->GetResult(item);
        if (!item) return E_POINTER;
        *item = nullptr;
        if (last_result_.empty()) return E_UNEXPECTED;
        return create_shell_item(last_result_[0], IID_IShellItem, reinterpret_cast<void**>(item));
    }
    HRESULT set_default_extension(LPCWSTR ext) { default_ext_ = ext ? ext : L""; return S_OK; }
    HRESULT close()
    {
        if (fallback_) {
            fallback_->Release();
            fallback_ = nullptr;
        }
        return S_OK;
    }
    HRESULT get_results(IShellItemArray** results)
    {
        if (!results) return E_POINTER;
        *results = nullptr;
        if (!last_result_.empty()) {
            *results = new PickerItemArray(last_result_);
            return S_OK;
        }
        return E_UNEXPECTED;
    }
    HRESULT show(HWND owner);
    HRESULT show_fallback(HWND owner);

private:
    HRESULT copy_item_path(IShellItem* item, std::wstring& out)
    {
        if (!item) return E_INVALIDARG;
        PWSTR path = nullptr;
        const HRESULT hr = item->GetDisplayName(SIGDN_FILESYSPATH, &path);
        if (FAILED(hr) || !path) {
            if (path) CoTaskMemFree(path);
            return FAILED(hr) ? hr : E_FAIL;
        }
        out = path;
        CoTaskMemFree(path);
        return S_OK;
    }
    bool apply_stored_state(IFileDialog* dlg);

    bool save_ = false;
    FILEOPENDIALOGOPTIONS options_ = 0;
    UINT file_type_index_ = 1;
    std::vector<std::wstring> names_, patterns_;
    std::wstring title_, ok_label_, filename_label_, file_name_, default_ext_;
    std::wstring folder_, default_folder_;
    std::vector<std::wstring> last_result_;
    IFileDialog* fallback_ = nullptr;
};

bool PickerCore::apply_stored_state(IFileDialog* dlg)
{
    if (!dlg) return false;
    if (!title_.empty()) dlg->SetTitle(title_.c_str());
    if (!ok_label_.empty()) dlg->SetOkButtonLabel(ok_label_.c_str());
    if (!filename_label_.empty()) dlg->SetFileNameLabel(filename_label_.c_str());
    if (!file_name_.empty()) dlg->SetFileName(file_name_.c_str());
    if (!default_ext_.empty()) dlg->SetDefaultExtension(default_ext_.c_str());
    if (options_) dlg->SetOptions(options_);
    if (!names_.empty()) {
        std::vector<COMDLG_FILTERSPEC> specs;
        specs.reserve(names_.size());
        for (size_t i = 0; i < names_.size(); ++i)
            specs.push_back(COMDLG_FILTERSPEC{ names_[i].c_str(), patterns_[i].c_str() });
        dlg->SetFileTypes(static_cast<UINT>(specs.size()), specs.data());
        dlg->SetFileTypeIndex(file_type_index_);
    }
    if (!folder_.empty()) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(create_shell_item(folder_, IID_IShellItem, reinterpret_cast<void**>(&item))) && item) {
            dlg->SetFolder(item);
            item->Release();
        }
    }
    if (!default_folder_.empty()) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(create_shell_item(default_folder_, IID_IShellItem, reinterpret_cast<void**>(&item))) && item) {
            dlg->SetDefaultFolder(item);
            item->Release();
        }
    }
    return true;
}

HRESULT PickerCore::show_fallback(HWND owner)
{
    if (!g_orig_co)
        return E_FAIL;
    const CLSID clsid = save_ ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
    IFileDialog* dlg = nullptr;
    HRESULT hr = g_orig_co(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_IFileDialog, reinterpret_cast<void**>(&dlg));
    if (FAILED(hr) || !dlg)
        return FAILED(hr) ? hr : E_FAIL;
    apply_stored_state(dlg);
    hr = dlg->Show(owner);
    if (hr == S_OK) {
        fallback_ = dlg;
        return S_OK;
    }
    dlg->Release();
    return hr;
}

HRESULT PickerCore::show(HWND owner)
{
    if (!owner)
        owner = GetActiveWindow();
    if (chain_in_hook_guard() || hook_disabled())
        return show_fallback(owner);

    core::PickerRequest request;
    if (save_)
        request.mode = static_cast<int>(core::PickerMode::SaveFile);
    else if (options_ & FOS_PICKFOLDERS)
        request.mode = static_cast<int>(core::PickerMode::PickFolder);
    else
        request.mode = static_cast<int>(core::PickerMode::OpenFiles);
    request.title = title_.empty() ? core::picker_default_title(request.mode) : title_;
    request.ok_label = ok_label_;
    request.initial_dir = !folder_.empty() ? folder_ : default_folder_;
    request.filename = file_name_;
    request.default_extension = default_ext_;
    // Only a multi-file Open dialog opts into multiple results; Save and folder pickers are
    // always single-select and IFileDialog defaults to single selection.
    const bool folder_mode = !save_ && (options_ & FOS_PICKFOLDERS) != 0;
    const bool want_multi = !save_ && !folder_mode && (options_ & FOS_ALLOWMULTISELECT) != 0;
    request.multi_select = want_multi;
    request.overwrite_prompt = (options_ & FOS_OVERWRITEPROMPT) != 0;
    for (size_t i = 0; i < names_.size(); ++i)
        request.filters.push_back(core::PickerFilter{ names_[i], patterns_[i] });

    std::vector<std::wstring> paths;
    std::wstring error;
    const BridgeOutcome outcome = run_bridge(hwnd_text(owner), std::move(request), paths, error);
    if (outcome == BridgeOutcome::Ok) {
        if (!want_multi && paths.size() > 1)
            paths.resize(1);
        last_result_ = std::move(paths);
        if (!last_result_.empty())
            file_name_ = core::file_name(last_result_[0]);
        return S_OK;
    }
    if (outcome == BridgeOutcome::Cancel)
        return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    return show_fallback(owner);
}

#define PICKER_COMMON_FORWARDS \
    HRESULT STDMETHODCALLTYPE Show(HWND owner) override { return core_.show(owner); } \
    HRESULT STDMETHODCALLTYPE SetFileTypes(UINT c, const COMDLG_FILTERSPEC* s) override { return core_.set_file_types(c, s); } \
    HRESULT STDMETHODCALLTYPE SetFileTypeIndex(UINT i) override { return core_.set_file_type_index(i); } \
    HRESULT STDMETHODCALLTYPE GetFileTypeIndex(UINT* i) override { return core_.get_file_type_index(i); } \
    HRESULT STDMETHODCALLTYPE Advise(IFileDialogEvents*, DWORD* cookie) override { return core_.advise(cookie); } \
    HRESULT STDMETHODCALLTYPE Unadvise(DWORD) override { return S_OK; } \
    HRESULT STDMETHODCALLTYPE SetOptions(FILEOPENDIALOGOPTIONS o) override { return core_.set_options(o); } \
    HRESULT STDMETHODCALLTYPE GetOptions(FILEOPENDIALOGOPTIONS* o) override { return core_.get_options(o); } \
    HRESULT STDMETHODCALLTYPE SetDefaultFolder(IShellItem* i) override { return core_.set_default_folder(i); } \
    HRESULT STDMETHODCALLTYPE SetFolder(IShellItem* i) override { return core_.set_folder(i); } \
    HRESULT STDMETHODCALLTYPE GetFolder(IShellItem** i) override { return core_.get_folder(i); } \
    HRESULT STDMETHODCALLTYPE GetCurrentSelection(IShellItem** i) override { return core_.get_current_selection(i); } \
    HRESULT STDMETHODCALLTYPE SetFileName(LPCWSTR n) override { return core_.set_file_name(n); } \
    HRESULT STDMETHODCALLTYPE GetFileName(LPWSTR* n) override { return core_.get_file_name(n); } \
    HRESULT STDMETHODCALLTYPE SetTitle(LPCWSTR t) override { return core_.set_title(t); } \
    HRESULT STDMETHODCALLTYPE SetOkButtonLabel(LPCWSTR l) override { return core_.set_ok_button_label(l); } \
    HRESULT STDMETHODCALLTYPE SetFileNameLabel(LPCWSTR l) override { return core_.set_file_name_label(l); } \
    HRESULT STDMETHODCALLTYPE GetResult(IShellItem** i) override { return core_.get_result(i); } \
    HRESULT STDMETHODCALLTYPE AddPlace(IShellItem*, FDAP) override { return S_OK; } \
    HRESULT STDMETHODCALLTYPE SetDefaultExtension(LPCWSTR e) override { return core_.set_default_extension(e); } \
    HRESULT STDMETHODCALLTYPE Close(HRESULT) override { return core_.close(); } \
    HRESULT STDMETHODCALLTYPE SetClientGuid(REFGUID) override { return S_OK; } \
    HRESULT STDMETHODCALLTYPE ClearClientData() override { return S_OK; } \
    HRESULT STDMETHODCALLTYPE SetFilter(IShellItemFilter*) override { return E_NOTIMPL; }

const GUID kIID_IFileDialog2 = { 0x61744fc7, 0x85b5, 0x4791,
                                 { 0xa9, 0xb0, 0x27, 0x22, 0x76, 0x30, 0x9b, 0x13 } };

bool iid_is_file_dialog2(REFIID riid)
{
    return IsEqualGUID(riid, kIID_IFileDialog2) != 0;
}

// Optional IFileDialog2 surface (cancel label / navigation root). Shares the owner's
// PickerCore state so options set through either interface drive single/multi select.
class PickerDialog2Tearoff final : public IFileDialog2 {
public:
    PickerDialog2Tearoff(PickerCore* core, IUnknown* owner) : core_(*core), owner_(owner)
    {
        if (owner_)
            owner_->AddRef();
    }
    ~PickerDialog2Tearoff()
    {
        if (owner_)
            owner_->Release();
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (iid_is_file_dialog2(riid)) {
            *ppv = static_cast<IFileDialog2*>(this);
            AddRef();
            return S_OK;
        }
        return owner_ ? owner_->QueryInterface(riid, ppv) : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG refs = InterlockedDecrement(&refs_);
        if (refs == 0)
            delete this;
        return refs;
    }
    PICKER_COMMON_FORWARDS
    HRESULT STDMETHODCALLTYPE SetCancelButtonLabel(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetNavigationRoot(IShellItem*) override { return S_OK; }

private:
    PickerCore& core_;
    IUnknown* owner_ = nullptr;
    LONG refs_ = 1;
};

class PickerOpenDialog final : public IFileOpenDialog {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IModalWindow || riid == IID_IFileDialog)
            *ppv = static_cast<IFileDialog*>(this);
        else if (riid == IID_IFileOpenDialog)
            *ppv = static_cast<IFileOpenDialog*>(this);
        else if (iid_is_file_dialog2(riid)) {
            *ppv = new PickerDialog2Tearoff(&core_, static_cast<IUnknown*>(static_cast<IFileDialog*>(this)));
            return *ppv ? S_OK : E_OUTOFMEMORY;
        } else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG refs = InterlockedDecrement(&refs_);
        if (refs == 0) delete this;
        return refs;
    }
    PICKER_COMMON_FORWARDS
    HRESULT STDMETHODCALLTYPE GetResults(IShellItemArray** results) override { return core_.get_results(results); }
    HRESULT STDMETHODCALLTYPE GetSelectedItems(IShellItemArray** items) override { return core_.get_results(items); }

private:
    PickerCore core_{ false };
    LONG refs_ = 1;
};

class PickerSaveDialog final : public IFileSaveDialog {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IModalWindow || riid == IID_IFileDialog)
            *ppv = static_cast<IFileDialog*>(this);
        else if (riid == IID_IFileSaveDialog)
            *ppv = static_cast<IFileSaveDialog*>(this);
        else if (iid_is_file_dialog2(riid)) {
            *ppv = new PickerDialog2Tearoff(&core_, static_cast<IUnknown*>(static_cast<IFileDialog*>(this)));
            return *ppv ? S_OK : E_OUTOFMEMORY;
        } else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG refs = InterlockedDecrement(&refs_);
        if (refs == 0) delete this;
        return refs;
    }
    PICKER_COMMON_FORWARDS
    HRESULT STDMETHODCALLTYPE SetSaveAsItem(IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetProperties(IPropertyStore*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetCollectedProperties(IPropertyDescriptionList*, BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetProperties(IPropertyStore** store) override
    {
        if (store) *store = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ApplyProperties(IShellItem*, IPropertyStore*, HWND, IFileOperationProgressSink*) override
    {
        return S_OK;
    }

private:
    PickerCore core_{ true };
    LONG refs_ = 1;
};

#undef PICKER_COMMON_FORWARDS

// ---------------------------------------------------------------------------
// Legacy comdlg32 OPENFILENAME hooks.
// ---------------------------------------------------------------------------
using GetOpenFileNameWFn = BOOL(WINAPI*)(LPOPENFILENAMEW);
using GetOpenFileNameAFn = BOOL(WINAPI*)(LPOPENFILENAMEA);
using GetSaveFileNameWFn = BOOL(WINAPI*)(LPOPENFILENAMEW);
using GetSaveFileNameAFn = BOOL(WINAPI*)(LPOPENFILENAMEA);
constexpr DWORD kErrBufferTooSmall = 0x3003;  // FNERR_BUFFERTOOSMALL
GetOpenFileNameWFn g_orig_gofnw = nullptr;
GetOpenFileNameAFn g_orig_gofna = nullptr;
GetSaveFileNameWFn g_orig_gsfnw = nullptr;
GetSaveFileNameAFn g_orig_gsfna = nullptr;
DWORD g_legacy_error = 0;

std::vector<core::PickerFilter> parse_legacy_filter(const wchar_t* filter)
{
    std::vector<core::PickerFilter> out;
    if (!filter)
        return out;
    const wchar_t* p = filter;
    while (*p) {
        const std::wstring name = p;
        p += name.size() + 1;
        if (!*p)
            break;
        const std::wstring pattern = p;
        p += pattern.size() + 1;
        out.push_back(core::PickerFilter{ name, pattern });
    }
    return out;
}

bool legacy_request_from_ofn(const OPENFILENAMEW& ofn, bool save, core::PickerRequest& req)
{
    req.mode = save ? static_cast<int>(core::PickerMode::SaveFile)
                    : static_cast<int>(core::PickerMode::OpenFiles);
    req.title = ofn.lpstrTitle ? ofn.lpstrTitle : L"";
    req.ok_label.clear();
    req.default_extension = ofn.lpstrDefExt ? ofn.lpstrDefExt : L"";
    req.multi_select = !save && (ofn.Flags & OFN_ALLOWMULTISELECT) != 0;
    req.overwrite_prompt = (ofn.Flags & OFN_OVERWRITEPROMPT) != 0;
    req.owner = hwnd_text(ofn.hwndOwner);
    std::wstring file = ofn.lpstrFile ? ofn.lpstrFile : L"";
    const size_t slash = file.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 0) {
        req.initial_dir = file.substr(0, slash);
        req.filename = file.substr(slash + 1);
    } else {
        req.filename = file;
    }
    if (ofn.lpstrInitialDir && *ofn.lpstrInitialDir)
        req.initial_dir = ofn.lpstrInitialDir;
    req.filters = parse_legacy_filter(ofn.lpstrFilter);
    if (req.filters.empty() && core::picker_mode_allows_filters(req.mode))
        req.filters.push_back(core::PickerFilter{ L"All files (*.*)", L"*.*" });
    if (ofn.nFilterIndex > 1 && ofn.nFilterIndex <= req.filters.size()) {
        const core::PickerFilter chosen = req.filters[ofn.nFilterIndex - 1];
        req.filters.erase(req.filters.begin() + (ofn.nFilterIndex - 1));
        req.filters.insert(req.filters.begin(), chosen);
    }
    return true;
}

bool write_legacy_file_buffer(const std::vector<std::wstring>& paths, LPWSTR buffer, DWORD cap,
                              DWORD* file_offset, DWORD* file_ext)
{
    if (!buffer || cap == 0)
        return false;
    *file_offset = 0;
    *file_ext = 0;
    if (paths.size() == 1) {
        const std::wstring& p = paths[0];
        if (p.size() + 1 > cap) {
            g_legacy_error = kErrBufferTooSmall;
            return false;
        }
        memcpy(buffer, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
        const size_t slash = p.find_last_of(L"\\/");
        *file_offset = slash == std::wstring::npos ? 0 : static_cast<DWORD>(slash + 1);
        const size_t dot = p.find_last_of(L'.');
        if (dot != std::wstring::npos && dot >= *file_offset)
            *file_ext = static_cast<DWORD>(dot);
        return true;
    }
    const std::wstring dir = core::parent_path(paths[0]);
    std::vector<std::wstring> names;
    for (const auto& p : paths)
        names.push_back(core::file_name(p));
    size_t need = dir.size() + 1;
    for (const auto& n : names)
        need += n.size() + 1;
    need += 1;
    if (need > cap) {
        g_legacy_error = kErrBufferTooSmall;
        return false;
    }
    size_t pos = 0;
    auto push = [&](const std::wstring& s) {
        memcpy(buffer + pos, s.c_str(), (s.size() + 1) * sizeof(wchar_t));
        pos += s.size() + 1;
    };
    push(dir);
    *file_offset = static_cast<DWORD>(pos);
    for (const auto& n : names)
        push(n);
    buffer[pos++] = L'\0';
    return true;
}

BOOL WINAPI HookGetOpenFileNameW(LPOPENFILENAMEW ofn);
BOOL WINAPI HookGetSaveFileNameW(LPOPENFILENAMEW ofn);
BOOL WINAPI HookGetOpenFileNameA(LPOPENFILENAMEA ofn);
BOOL WINAPI HookGetSaveFileNameA(LPOPENFILENAMEA ofn);

BOOL WINAPI handle_legacy_w(LPOPENFILENAMEW ofn, bool save)
{
    auto original = save ? g_orig_gsfnw : g_orig_gofnw;
    if (!ofn || !original)
        return original ? original(ofn) : FALSE;
    if (ofn->lStructSize != sizeof(OPENFILENAMEW))
        return original(ofn);
    if (g_in_hook || hook_disabled())
        return original(ofn);

    HookScope scope;
    core::PickerRequest req;
    legacy_request_from_ofn(*ofn, save, req);
    std::vector<std::wstring> paths;
    std::wstring error;
    const bool multi = req.multi_select;
    const BridgeOutcome outcome = run_bridge(req.owner, std::move(req), paths, error);
    if (outcome == BridgeOutcome::Ok) {
        if (!multi && paths.size() > 1)
            paths.resize(1);
        DWORD offset = 0, ext = 0;
        if (!write_legacy_file_buffer(paths, ofn->lpstrFile, ofn->nMaxFile, &offset, &ext))
            return FALSE;
        ofn->nFileOffset = static_cast<WORD>(offset);
        ofn->nFileExtension = static_cast<WORD>(ext);
        g_legacy_error = 0;
        return TRUE;
    }
    if (outcome == BridgeOutcome::Cancel) {
        g_legacy_error = 0;
        return FALSE;
    }
    return original(ofn);
}

std::wstring ansi_to_wide(const char* s)
{
    if (!s || !*s) return L"";
    const int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
    if (n <= 1) return L"";
    std::wstring out(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_ACP, 0, s, -1, out.data(), n);
    return out;
}

std::string wide_to_ansi(const std::wstring& s)
{
    if (s.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(std::max(0, n)), '\0');
    if (n > 0) WideCharToMultiByte(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

BOOL WINAPI handle_legacy_a(LPOPENFILENAMEA ofn, bool save)
{
    auto original = save ? g_orig_gsfna : g_orig_gofna;
    if (!ofn || !original)
        return original ? original(ofn) : FALSE;
    if (ofn->lStructSize != sizeof(OPENFILENAMEA))
        return original(ofn);
    if (g_in_hook || hook_disabled())
        return original(ofn);

    // Convert to a wide OPENFILENAME, run the shared legacy handler, convert back.
    HookScope scope;
    OPENFILENAMEW w{};
    w.lStructSize = sizeof(w);
    w.hwndOwner = ofn->hwndOwner;
    w.hInstance = ofn->hInstance;
    std::wstring filter_w;
    if (ofn->lpstrFilter) {
        const char* p = ofn->lpstrFilter;
        while (*p) {
            filter_w += ansi_to_wide(p);
            filter_w.push_back(L'\0');
            p += strlen(p) + 1;
            if (!*p) break;
            filter_w += ansi_to_wide(p);
            filter_w.push_back(L'\0');
            p += strlen(p) + 1;
        }
        filter_w.push_back(L'\0');
        w.lpstrFilter = filter_w.c_str();
    }
    std::wstring custom_w = ansi_to_wide(ofn->lpstrCustomFilter);
    w.nMaxCustFilter = ofn->nMaxCustFilter;
    w.lpstrCustomFilter = custom_w.empty() ? nullptr : custom_w.data();
    w.nFilterIndex = ofn->nFilterIndex;
    std::wstring file_w = ansi_to_wide(ofn->lpstrFile);
    file_w.resize(static_cast<size_t>(ofn->nMaxFile > 0 ? ofn->nMaxFile : 260), L'\0');
    w.lpstrFile = file_w.data();
    w.nMaxFile = static_cast<DWORD>(file_w.size());
    std::wstring init_w = ansi_to_wide(ofn->lpstrInitialDir);
    if (!init_w.empty()) w.lpstrInitialDir = init_w.c_str();
    std::wstring title_w = ansi_to_wide(ofn->lpstrTitle);
    if (!title_w.empty()) w.lpstrTitle = title_w.c_str();
    w.Flags = ofn->Flags;
    w.nFileOffset = ofn->nFileOffset;
    w.nFileExtension = ofn->nFileExtension;
    std::wstring defext_w = ansi_to_wide(ofn->lpstrDefExt);
    if (!defext_w.empty()) w.lpstrDefExt = defext_w.c_str();
    w.FlagsEx = ofn->FlagsEx;

    core::PickerRequest req;
    legacy_request_from_ofn(w, save, req);
    std::vector<std::wstring> paths;
    std::wstring error;
    const bool multi = req.multi_select;
    const BridgeOutcome outcome = run_bridge(req.owner, std::move(req), paths, error);
    if (outcome == BridgeOutcome::Ok) {
        if (!multi && paths.size() > 1)
            paths.resize(1);
        std::string data;
        if (paths.size() == 1) {
            data = wide_to_ansi(paths[0]);
        } else {
            const std::wstring dir = core::parent_path(paths[0]);
            data = wide_to_ansi(dir);
            data.push_back('\0');
            for (const auto& p : paths) {
                data += wide_to_ansi(core::file_name(p));
                data.push_back('\0');
            }
        }
        const size_t need = data.size() + 1;
        if (need > ofn->nMaxFile) {
            g_legacy_error = kErrBufferTooSmall;
            return FALSE;
        }
        memcpy(ofn->lpstrFile, data.data(), data.size());
        ofn->lpstrFile[data.size()] = '\0';
        if (paths.size() == 1) {
            const size_t slash = data.find_last_of("\\/");
            ofn->nFileOffset = slash == std::string::npos ? 0 : static_cast<WORD>(slash + 1);
            const size_t dot = data.find_last_of('.');
            ofn->nFileExtension = (dot != std::string::npos && dot >= ofn->nFileOffset) ? static_cast<WORD>(dot) : 0;
        }
        g_legacy_error = 0;
        return TRUE;
    }
    if (outcome == BridgeOutcome::Cancel) {
        g_legacy_error = 0;
        return FALSE;
    }
    return original(ofn);
}

BOOL WINAPI HookGetOpenFileNameW(LPOPENFILENAMEW ofn) { return handle_legacy_w(ofn, false); }
BOOL WINAPI HookGetSaveFileNameW(LPOPENFILENAMEW ofn) { return handle_legacy_w(ofn, true); }
BOOL WINAPI HookGetOpenFileNameA(LPOPENFILENAMEA ofn) { return handle_legacy_a(ofn, false); }
BOOL WINAPI HookGetSaveFileNameA(LPOPENFILENAMEA ofn) { return handle_legacy_a(ofn, true); }

// COM interception for Common Item Dialogs. Every creation path fails open to the original.
using CoCreateInstanceExFn = HRESULT(STDMETHODCALLTYPE*)(REFCLSID, LPUNKNOWN, DWORD, COSERVERINFO*, DWORD, MULTI_QI*);
using CoCreateInstanceFromAppFn = HRESULT(STDMETHODCALLTYPE*)(REFCLSID, LPUNKNOWN, DWORD, PVOID, DWORD, MULTI_QI*);
using CoGetClassObjectFn = HRESULT(STDMETHODCALLTYPE*)(REFCLSID, DWORD, LPVOID, REFIID, LPVOID*);
CoCreateInstanceExFn g_orig_co_ex = nullptr;
CoCreateInstanceFromAppFn g_orig_co_app = nullptr;
CoGetClassObjectFn g_orig_cgco = nullptr;

bool chain_in_hook_guard()
{
    return g_in_hook != 0;
}

bool is_picker_clsid(REFCLSID clsid, bool& save)
{
    if (IsEqualCLSID(clsid, CLSID_FileOpenDialog) != 0) {
        save = false;
        return true;
    }
    if (IsEqualCLSID(clsid, CLSID_FileSaveDialog) != 0) {
        save = true;
        return true;
    }
    return false;
}

IUnknown* create_picker_object(bool save)
{
    if (save)
        return static_cast<IUnknown*>(static_cast<IFileDialog*>(new PickerSaveDialog()));
    return static_cast<IUnknown*>(static_cast<IFileDialog*>(new PickerOpenDialog()));
}

// IClassFactory returned by CoGetClassObject for the file dialog CLSIDs.
class PickerClassFactory final : public IClassFactory {
public:
    explicit PickerClassFactory(bool save) : save_(save) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory)
            *ppv = static_cast<IClassFactory*>(this);
        else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG refs = InterlockedDecrement(&refs_);
        if (refs == 0) delete this;
        return refs;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        if (g_in_hook || hook_disabled())
            return E_FAIL;
        HookScope scope;
        IUnknown* dialog = create_picker_object(save_);
        if (!dialog) return E_OUTOFMEMORY;
        const HRESULT hr = dialog->QueryInterface(riid, ppv);
        dialog->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }

private:
    bool save_ = false;
    LONG refs_ = 1;
};

HRESULT STDMETHODCALLTYPE HookCoCreateInstance(REFCLSID rclsid, LPUNKNOWN outer, DWORD ctx, REFIID riid, LPVOID* ppv)
{
    if (!g_orig_co)
        return E_FAIL;
    if (!ppv)
        return g_orig_co(rclsid, outer, ctx, riid, ppv);
    *ppv = nullptr;
    if (g_in_hook || hook_disabled())
        return g_orig_co(rclsid, outer, ctx, riid, ppv);
    bool save = false;
    if (!is_picker_clsid(rclsid, save) || outer || !(ctx & CLSCTX_INPROC_SERVER))
        return g_orig_co(rclsid, outer, ctx, riid, ppv);

    HookScope scope;
    IUnknown* dialog = create_picker_object(save);
    if (!dialog)
        return g_orig_co(rclsid, outer, ctx, riid, ppv);
    void* out = nullptr;
    const HRESULT hr = dialog->QueryInterface(riid, &out);
    dialog->Release();
    if (FAILED(hr) || !out)
        return g_orig_co(rclsid, outer, ctx, riid, ppv);
    *ppv = out;
    return S_OK;
}

bool fill_multi_qi(IUnknown* dialog, DWORD cmq, MULTI_QI* results)
{
    bool any_ok = false;
    for (DWORD i = 0; i < cmq; ++i) {
        results[i].pItf = nullptr;
        results[i].hr = E_NOINTERFACE;
        if (!dialog || !results[i].pIID)
            continue;
        void* out = nullptr;
        const HRESULT hr = dialog->QueryInterface(*results[i].pIID, &out);
        results[i].hr = hr;
        if (SUCCEEDED(hr) && out) {
            results[i].pItf = static_cast<IUnknown*>(out);
            any_ok = true;
        }
    }
    return any_ok;
}

HRESULT STDMETHODCALLTYPE HookCoCreateInstanceEx(REFCLSID rclsid, LPUNKNOWN outer, DWORD ctx,
                                                 COSERVERINFO* server, DWORD cmq, MULTI_QI* results)
{
    if (!g_orig_co_ex)
        return E_FAIL;
    bool save = false;
    if (!results || cmq == 0 || server || g_in_hook || hook_disabled() || !is_picker_clsid(rclsid, save) ||
        outer || !(ctx & CLSCTX_INPROC_SERVER))
        return g_orig_co_ex(rclsid, outer, ctx, server, cmq, results);
    HookScope scope;
    IUnknown* dialog = create_picker_object(save);
    if (!dialog)
        return g_orig_co_ex(rclsid, outer, ctx, server, cmq, results);
    const bool any_ok = fill_multi_qi(dialog, cmq, results);
    dialog->Release();
    if (!any_ok)
        return g_orig_co_ex(rclsid, outer, ctx, server, cmq, results);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE HookCoCreateInstanceFromApp(REFCLSID rclsid, LPUNKNOWN outer, DWORD ctx, PVOID reserved,
                                                      DWORD cmq, MULTI_QI* results)
{
    if (!g_orig_co_app)
        return E_FAIL;
    bool save = false;
    if (!results || cmq == 0 || reserved || g_in_hook || hook_disabled() || !is_picker_clsid(rclsid, save) ||
        outer || !(ctx & CLSCTX_INPROC_SERVER))
        return g_orig_co_app(rclsid, outer, ctx, reserved, cmq, results);
    HookScope scope;
    IUnknown* dialog = create_picker_object(save);
    if (!dialog)
        return g_orig_co_app(rclsid, outer, ctx, reserved, cmq, results);
    const bool any_ok = fill_multi_qi(dialog, cmq, results);
    dialog->Release();
    if (!any_ok)
        return g_orig_co_app(rclsid, outer, ctx, reserved, cmq, results);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE HookCoGetClassObject(REFCLSID rclsid, DWORD ctx, LPVOID reserved, REFIID riid, LPVOID* ppv)
{
    if (!g_orig_cgco)
        return E_FAIL;
    if (!ppv)
        return g_orig_cgco(rclsid, ctx, reserved, riid, ppv);
    *ppv = nullptr;
    bool save = false;
    if (g_in_hook || hook_disabled() || reserved || !is_picker_clsid(rclsid, save) ||
        !(ctx & CLSCTX_INPROC_SERVER))
        return g_orig_cgco(rclsid, ctx, reserved, riid, ppv);
    HookScope scope;
    auto* factory = new PickerClassFactory(save);
    if (!factory)
        return g_orig_cgco(rclsid, ctx, reserved, riid, ppv);
    void* out = nullptr;
    const HRESULT hr = factory->QueryInterface(riid, &out);
    factory->Release();
    if (FAILED(hr) || !out)
        return g_orig_cgco(rclsid, ctx, reserved, riid, ppv);
    *ppv = out;
    return S_OK;
}

// ---------------------------------------------------------------------------
// Minimal conservative x64 inline detour (absolute indirect jump, 14 bytes).
// ---------------------------------------------------------------------------
struct DecodedInsn {
    int len = 0;
    bool bad = false;
};

int decode_modrm(const unsigned char* p, int pos, bool& rip_relative)
{
    const unsigned char modrm = p[pos++];
    const int mod = modrm >> 6;
    const int rm = modrm & 7;
    if (mod != 3) {
        if (rm == 4) {
            const unsigned char sib = p[pos++];
            const int base = sib & 7;
            if (mod == 0 && base == 5)
                pos += 4;
        } else if (mod == 0 && rm == 5) {
            rip_relative = true;
            pos += 4;
        }
        if (mod == 1) pos += 1;
        else if (mod == 2) pos += 4;
    }
    return pos;
}

DecodedInsn decode_insn(const unsigned char* p)
{
    DecodedInsn d;
    int pos = 0;
    bool op16 = false;
    bool rex_w = false;
    for (int i = 0; i < 6; ++i) {
        const unsigned char b = p[pos];
        if (b == 0x66) { op16 = true; ++pos; continue; }
        if (b == 0x67 || b == 0xF0 || b == 0xF2 || b == 0xF3 || b == 0x2E || b == 0x36 || b == 0x3E ||
            b == 0x26 || b == 0x64 || b == 0x65) { ++pos; continue; }
        if (b >= 0x40 && b <= 0x4F) { rex_w = (b & 8) != 0; ++pos; continue; }
        break;
    }
    if (pos >= 15) { d.bad = true; return d; }
    const unsigned char op = p[pos++];
    bool rip = false;
    auto modrm_with_imm = [&](int imm) -> DecodedInsn {
        pos = decode_modrm(p, pos, rip);
        pos += imm;
        d.len = pos;
        d.bad = rip;
        return d;
    };
    if (op == 0x0F) {
        const unsigned char op2 = p[pos++];
        if (op2 == 0x05 || op2 == 0x0B || op2 == 0x31 || op2 == 0x77 || (op2 >= 0xC8 && op2 <= 0xCF)) {
            d.len = pos;
            return d;
        }
        if (op2 >= 0x80 && op2 <= 0x8F) { d.bad = true; return d; }
        return modrm_with_imm(0);
    }
    if ((op >= 0x70 && op <= 0x7F) || op == 0xE0 || op == 0xE1 || op == 0xE2 || op == 0xE3 ||
        op == 0xE8 || op == 0xE9 || op == 0xEB) {
        d.bad = true;
        return d;
    }
    if ((op >= 0x50 && op <= 0x5F) || (op >= 0x90 && op <= 0x9F) || op == 0xC3 || op == 0xC9 ||
        op == 0xCB || op == 0xCC || op == 0xF4 || op == 0xF5 || op == 0xF8 || op == 0xF9 ||
        op == 0xFC || op == 0xFD || op == 0x98 || op == 0x99 || (op >= 0xA4 && op <= 0xA7) ||
        (op >= 0xA8 && op <= 0xAF)) {
        if (op == 0xA8 || op == 0xA9) pos += (op16 ? 2 : 4);
        d.len = pos;
        return d;
    }
    if (op >= 0xB0 && op <= 0xB7) { d.len = pos + 1; return d; }
    if (op >= 0xB8 && op <= 0xBF) { d.len = pos + (rex_w ? 8 : (op16 ? 2 : 4)); return d; }
    if (op == 0x6A) { d.len = pos + 1; return d; }
    if (op == 0x68) { d.len = pos + (op16 ? 2 : 4); return d; }
    if (op == 0xC2) { d.len = pos + 2; return d; }
    if ((op <= 0x3B && (op & 7) <= 3) || op == 0x63 || op == 0x84 || op == 0x85 || op == 0x86 || op == 0x87 ||
        op == 0x88 || op == 0x89 || op == 0x8A || op == 0x8B || op == 0x8D || op == 0x8F ||
        op == 0xD0 || op == 0xD1 || op == 0xD2 || op == 0xD3 || op == 0xFE || op == 0xFF) {
        return modrm_with_imm(0);
    }
    if (op == 0x69) return modrm_with_imm(op16 ? 2 : 4);
    if (op == 0x6B) return modrm_with_imm(1);
    if (op == 0x80 || op == 0x83 || op == 0xC0 || op == 0xC1 || op == 0xC6) return modrm_with_imm(1);
    if (op == 0x81 || op == 0xC7) return modrm_with_imm(op16 ? 2 : 4);
    if (op == 0xF6) {
        const unsigned char modrm = p[pos];
        return modrm_with_imm(((modrm >> 3) & 7) <= 1 ? 1 : 0);
    }
    if (op == 0xF7) {
        const unsigned char modrm = p[pos];
        return modrm_with_imm(((modrm >> 3) & 7) <= 1 ? (op16 ? 2 : 4) : 0);
    }
    if (op >= 0xD8 && op <= 0xDF) return modrm_with_imm(0);
    if (op == 0xEC || op == 0xED || op == 0xEE || op == 0xEF || op == 0xCD) {
        d.len = pos + (op == 0xCD ? 1 : 0);
        return d;
    }
    if (op == 0xE4 || op == 0xE5 || op == 0xE6 || op == 0xE7) { d.len = pos + 1; return d; }
    d.bad = true;
    return d;
}

void* alloc_rwx(size_t size)
{
    return VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
}

bool install_detour(void* target, void* hook, void** orig_out)
{
    if (!target || !hook || !orig_out)
        return false;
    unsigned char* t = static_cast<unsigned char*>(target);
    if (t[0] == 0xFF && t[1] == 0x25 && *reinterpret_cast<void* const*>(t + 6) == hook)
        return true;
    constexpr int kPatchLen = 14;
    int copied = 0;
    unsigned char saved[64]{};
    while (copied < kPatchLen) {
        const DecodedInsn ins = decode_insn(t + copied);
        if (ins.bad || ins.len <= 0 || copied + ins.len > 64)
            return false;
        memcpy(saved + copied, t + copied, static_cast<size_t>(ins.len));
        copied += ins.len;
    }
    unsigned char* tramp = static_cast<unsigned char*>(alloc_rwx(static_cast<size_t>(copied) + kPatchLen));
    if (!tramp)
        return false;
    memcpy(tramp, saved, static_cast<size_t>(copied));
    unsigned char* jmp = tramp + copied;
    jmp[0] = 0xFF;
    jmp[1] = 0x25;
    *reinterpret_cast<uint32_t*>(jmp + 2) = 0;
    void* back = static_cast<void*>(t + copied);
    memcpy(jmp + 6, &back, sizeof(back));

    DWORD old_protect = 0;
    if (!VirtualProtect(t, kPatchLen, PAGE_EXECUTE_READWRITE, &old_protect))
        return false;
    t[0] = 0xFF;
    t[1] = 0x25;
    *reinterpret_cast<uint32_t*>(t + 2) = 0;
    void* hook_addr = hook;
    memcpy(t + 6, &hook_addr, sizeof(hook_addr));
    VirtualProtect(t, kPatchLen, old_protect, &old_protect);
    FlushInstructionCache(GetCurrentProcess(), t, kPatchLen);
    *orig_out = tramp;
    return true;
}

// Resolve an export directly from the module PE image (safe under the loader lock; skips
// forwarder strings, which are resolved by their target module instead).
void* find_export_in_module(HMODULE mod, const char* name)
{
    if (!mod || !name)
        return nullptr;
    auto* base = reinterpret_cast<const unsigned char*>(mod);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return nullptr;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return nullptr;
    const IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (dir.VirtualAddress == 0 || dir.Size == 0)
        return nullptr;
    auto* exp = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
    if (exp->NumberOfNames == 0 || exp->AddressOfNames == 0 || exp->AddressOfNameOrdinals == 0 ||
        exp->AddressOfFunctions == 0)
        return nullptr;
    auto* names = reinterpret_cast<const DWORD*>(base + exp->AddressOfNames);
    auto* ords = reinterpret_cast<const WORD*>(base + exp->AddressOfNameOrdinals);
    auto* funcs = reinterpret_cast<const DWORD*>(base + exp->AddressOfFunctions);
    for (DWORD i = 0; i < exp->NumberOfNames; ++i) {
        const char* candidate = reinterpret_cast<const char*>(base + names[i]);
        if (strcmp(candidate, name) != 0)
            continue;
        const WORD ordinal = ords[i];
        if (ordinal >= exp->NumberOfFunctions)
            return nullptr;
        const DWORD rva = funcs[ordinal];
        if (rva == 0)
            return nullptr;
        if (rva >= dir.VirtualAddress && rva < dir.VirtualAddress + dir.Size)
            return nullptr;
        return const_cast<unsigned char*>(base + rva);
    }
    return nullptr;
}

bool patch_export(HMODULE mod, const char* name, void* hook, void** orig_slot, bool allow_getproc)
{
    if (!mod)
        return false;
    void* target = find_export_in_module(mod, name);
    if (!target && allow_getproc)
        target = reinterpret_cast<void*>(GetProcAddress(mod, name));
    if (!target)
        return false;
    return install_detour(target, hook, orig_slot);
}

bool patch_combase_exports(HMODULE mod, bool allow_getproc)
{
    if (!mod)
        return false;
    bool ok = false;
    ok |= patch_export(mod, "CoCreateInstance", reinterpret_cast<void*>(&HookCoCreateInstance),
                       reinterpret_cast<void**>(&g_orig_co), allow_getproc);
    ok |= patch_export(mod, "CoCreateInstanceEx", reinterpret_cast<void*>(&HookCoCreateInstanceEx),
                       reinterpret_cast<void**>(&g_orig_co_ex), allow_getproc);
    ok |= patch_export(mod, "CoCreateInstanceFromApp",
                       reinterpret_cast<void*>(&HookCoCreateInstanceFromApp),
                       reinterpret_cast<void**>(&g_orig_co_app), allow_getproc);
    ok |= patch_export(mod, "CoGetClassObject", reinterpret_cast<void*>(&HookCoGetClassObject),
                       reinterpret_cast<void**>(&g_orig_cgco), allow_getproc);
    return ok;
}

bool patch_comdlg_exports(HMODULE mod, bool allow_getproc)
{
    if (!mod)
        return false;
    bool ok = false;
    ok |= patch_export(mod, "GetOpenFileNameW", reinterpret_cast<void*>(&HookGetOpenFileNameW),
                       reinterpret_cast<void**>(&g_orig_gofnw), allow_getproc);
    ok |= patch_export(mod, "GetOpenFileNameA", reinterpret_cast<void*>(&HookGetOpenFileNameA),
                       reinterpret_cast<void**>(&g_orig_gofna), allow_getproc);
    ok |= patch_export(mod, "GetSaveFileNameW", reinterpret_cast<void*>(&HookGetSaveFileNameW),
                       reinterpret_cast<void**>(&g_orig_gsfnw), allow_getproc);
    ok |= patch_export(mod, "GetSaveFileNameA", reinterpret_cast<void*>(&HookGetSaveFileNameA),
                       reinterpret_cast<void**>(&g_orig_gsfna), allow_getproc);
    return ok;
}

// Late-loaded modules (delay-load comdlg32/combase, lazily loaded plugins) are patched as
// soon as the loader reports them, without touching the loader lock by calling loader APIs.
struct LdrUnicodeString {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
};
struct LdrDllNotificationData {
    ULONG Flags;
    const LdrUnicodeString* FullDllName;
    const LdrUnicodeString* BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
};
using LdrDllNotificationFn = VOID(WINAPI*)(ULONG, const LdrDllNotificationData*, PVOID);
using LdrRegisterDllNotificationFn = LONG(WINAPI*)(ULONG, LdrDllNotificationFn, PVOID, PVOID*);
bool g_notify_registered = false;

void patch_loaded_target_dll(PVOID dll_base, const wchar_t* base_name)
{
    if (!dll_base || !base_name)
        return;
    if (_wcsicmp(base_name, L"combase.dll") == 0) {
        patch_combase_exports(static_cast<HMODULE>(dll_base), false);
    } else if (_wcsicmp(base_name, L"ole32.dll") == 0) {
        // Forwarders in ole32 resolve to combase; direct exports (older layouts) are patched too.
        patch_combase_exports(static_cast<HMODULE>(dll_base), false);
    } else if (_wcsicmp(base_name, L"comdlg32.dll") == 0) {
        patch_comdlg_exports(static_cast<HMODULE>(dll_base), false);
    }
}

VOID WINAPI on_dll_notification(ULONG reason, const LdrDllNotificationData* data, PVOID)
{
    if (!data || !reason || !data->BaseDllName || !data->BaseDllName->Buffer || data->BaseDllName->Length == 0)
        return;
    const size_t chars = data->BaseDllName->Length / sizeof(wchar_t);
    if (chars == 0 || chars >= 64)
        return;
    wchar_t name[64]{};
    memcpy(name, data->BaseDllName->Buffer, chars * sizeof(wchar_t));
    name[chars] = L'\0';
    patch_loaded_target_dll(data->DllBase, name);
}

void register_dll_notifications()
{
    if (g_notify_registered)
        return;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll)
        return;
    auto fn = reinterpret_cast<LdrRegisterDllNotificationFn>(
        reinterpret_cast<void*>(GetProcAddress(ntdll, "LdrRegisterDllNotification")));
    if (!fn)
        return;
    PVOID cookie = nullptr;
    if (fn(0, &on_dll_notification, nullptr, &cookie) == 0)
        g_notify_registered = true;
}

void pin_module_loaded()
{
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(reinterpret_cast<void*>(&HookCoCreateInstance)), &self);
}

bool is_module_name(const char* name, const char* want)
{
    return name && _stricmp(name, want) == 0;
}

bool is_com_api_set(const char* dll)
{
    return dll && _strnicmp(dll, "api-ms-win-core-com-", 20) == 0;
}

void patch_iat_in_module(HMODULE mod)
{
    if (!mod || mod == GetModuleHandleW(nullptr))
        return;
    auto* base = reinterpret_cast<unsigned char*>(mod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return;
    const IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.Size == 0)
        return;
    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    for (; desc->Name; ++desc) {
        const char* dll = reinterpret_cast<const char*>(base + desc->Name);
        const bool is_comdlg = is_module_name(dll, "comdlg32.dll");
        const bool is_ole = is_module_name(dll, "ole32.dll") || is_module_name(dll, "combase.dll") ||
                            is_com_api_set(dll);
        if (!is_comdlg && !is_ole)
            continue;
        auto* orig_thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(
            base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto* iat_thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + desc->FirstThunk);
        for (; orig_thunk->u1.AddressOfData; ++orig_thunk, ++iat_thunk) {
            if (orig_thunk->u1.Ordinal & IMAGE_ORDINAL_FLAG64)
                continue;
            auto* by_name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + orig_thunk->u1.AddressOfData);
            const char* fname = reinterpret_cast<const char*>(by_name->Name);
            void* hook = nullptr;
            void** orig_slot = nullptr;
            if (is_comdlg && strcmp(fname, "GetOpenFileNameW") == 0) {
                hook = reinterpret_cast<void*>(&HookGetOpenFileNameW);
                orig_slot = reinterpret_cast<void**>(&g_orig_gofnw);
            } else if (is_comdlg && strcmp(fname, "GetOpenFileNameA") == 0) {
                hook = reinterpret_cast<void*>(&HookGetOpenFileNameA);
                orig_slot = reinterpret_cast<void**>(&g_orig_gofna);
            } else if (is_comdlg && strcmp(fname, "GetSaveFileNameW") == 0) {
                hook = reinterpret_cast<void*>(&HookGetSaveFileNameW);
                orig_slot = reinterpret_cast<void**>(&g_orig_gsfnw);
            } else if (is_comdlg && strcmp(fname, "GetSaveFileNameA") == 0) {
                hook = reinterpret_cast<void*>(&HookGetSaveFileNameA);
                orig_slot = reinterpret_cast<void**>(&g_orig_gsfna);
            } else if (is_ole && strcmp(fname, "CoCreateInstance") == 0) {
                hook = reinterpret_cast<void*>(&HookCoCreateInstance);
                orig_slot = reinterpret_cast<void**>(&g_orig_co);
            } else if (is_ole && strcmp(fname, "CoCreateInstanceEx") == 0) {
                hook = reinterpret_cast<void*>(&HookCoCreateInstanceEx);
                orig_slot = reinterpret_cast<void**>(&g_orig_co_ex);
            } else if (is_ole && strcmp(fname, "CoCreateInstanceFromApp") == 0) {
                hook = reinterpret_cast<void*>(&HookCoCreateInstanceFromApp);
                orig_slot = reinterpret_cast<void**>(&g_orig_co_app);
            } else if (is_ole && strcmp(fname, "CoGetClassObject") == 0) {
                hook = reinterpret_cast<void*>(&HookCoGetClassObject);
                orig_slot = reinterpret_cast<void**>(&g_orig_cgco);
            }
            if (!hook || !orig_slot || !iat_thunk->u1.Function)
                continue;
            if (*orig_slot == nullptr)
                *orig_slot = reinterpret_cast<void*>(iat_thunk->u1.Function);
            DWORD old_protect = 0;
            if (VirtualProtect(&iat_thunk->u1.Function, sizeof(void*), PAGE_READWRITE, &old_protect)) {
                iat_thunk->u1.Function = reinterpret_cast<ULONG_PTR>(hook);
                VirtualProtect(&iat_thunk->u1.Function, sizeof(void*), old_protect, &old_protect);
            }
        }
    }
}

void patch_all_imports()
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE)
        return;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            patch_iat_in_module(reinterpret_cast<HMODULE>(me.modBaseAddr));
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
}

std::wstring process_image_path()
{
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return n == 0 ? L"" : std::wstring(buf, n);
}

bool token_bool_information(TOKEN_INFORMATION_CLASS cls)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    DWORD value = 0, size = 0;
    const bool ok = GetTokenInformation(token, cls, &value, sizeof(value), &size) != 0;
    CloseHandle(token);
    return ok && value != 0;
}

bool is_process_elevated()
{
    return token_bool_information(TokenElevation);
}

bool is_process_app_container()
{
    // TokenIsAppContainer is value 29 in TOKEN_INFORMATION_CLASS.
    return token_bool_information(static_cast<TOKEN_INFORMATION_CLASS>(29));
}

void ensure_process_patched()
{
    if (g_state == 2)
        return;
    if (InterlockedCompareExchange(&g_state, 1, 0) != 0)
        return;
    do {
        g_config = load_config();
        if (!g_config.valid || GetFileAttributesW(g_config.disabled_file.c_str()) != INVALID_FILE_ATTRIBUTES)
            break;
        const std::wstring path = process_image_path();
        core::HookPolicyInput in;
        in.image_path = path;
        in.image_name = core::file_name(path);
        in.elevated = is_process_elevated();
        in.app_container = is_process_app_container();
        in.dev_test_mode = g_config.dev_test;
        in.dev_allow_list = g_config.dev_allow;
        const core::HookPolicyDecision decision = core::hook_target_decision(in);
        if (!decision.inject)
            break;

        // Keep the DLL mapped after the hook host unhooks or updates: patched exports jump
        // into this image for the lifetime of the target process.
        pin_module_loaded();
        register_dll_notifications();

        if (HMODULE combase = GetModuleHandleW(L"combase.dll"))
            patch_combase_exports(combase, true);
        if (HMODULE ole32 = GetModuleHandleW(L"ole32.dll"))
            patch_combase_exports(ole32, true);
        if (HMODULE comdlg = GetModuleHandleW(L"comdlg32.dll"))
            patch_comdlg_exports(comdlg, true);
        patch_all_imports();
    } while (false);
    InterlockedExchange(&g_state, 2);
}

}  // namespace

extern "C" __declspec(dllexport) LRESULT CALLBACK LightExplorerHookGetMsgProc(int code, WPARAM wparam, LPARAM lparam)
{
    if (code == HC_ACTION && g_state != 2)
        ensure_process_patched();
    return CallNextHookEx(nullptr, code, wparam, lparam);
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(instance);
    return TRUE;
}
