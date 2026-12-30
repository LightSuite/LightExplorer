#include "platform/taskbar_pin.h"

#include <cstdio>
#include <iterator>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propsys.h>

#include "core/taskbar_pin.h"

namespace platform {
namespace {

std::wstring env_path(const wchar_t* name)
{
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD len = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    return (len > 0 && len < std::size(buf)) ? std::wstring(buf, len) : std::wstring();
}

std::wstring join(const std::wstring& a, const std::wstring& b)
{
    if (a.empty())
        return b;
    if (a.back() == L'\\')
        return a + b;
    return a + L"\\" + b;
}

bool file_exists(const std::wstring& path)
{
    return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring pinned_dir()
{
    const std::wstring appdata = env_path(L"APPDATA");
    if (appdata.empty())
        return std::wstring();
    return join(appdata,
                L"Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar");
}

std::wstring backup_dir()
{
    const std::wstring local = env_path(L"LOCALAPPDATA");
    if (local.empty())
        return std::wstring();
    return join(join(local, L"LightExplorer"), L"TaskbarBackup");
}

std::wstring explorer_exe_path()
{
    const std::wstring windir = env_path(L"WINDIR");
    return windir.empty() ? L"C:\\Windows\\explorer.exe" : join(windir, L"explorer.exe");
}

std::wstring read_text_file(const std::wstring& path)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return {};
    char buf[4096]{};
    DWORD read = 0;
    std::wstring out;
    if (ReadFile(file, buf, sizeof(buf) - 1, &read, nullptr) && read > 0) {
        buf[read] = 0;
        const std::string text(buf);
        out.assign(text.begin(), text.end());
    }
    CloseHandle(file);
    return out;
}

bool write_text_file(const std::wstring& path, const std::wstring& text)
{
    const size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        SHCreateDirectoryExW(nullptr, path.substr(0, slash).c_str(), nullptr);
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    const std::string narrow(text.begin(), text.end());
    DWORD written = 0;
    const BOOL ok = WriteFile(file, narrow.data(), static_cast<DWORD>(narrow.size()), &written,
                              nullptr);
    CloseHandle(file);
    return ok && written == narrow.size();
}

struct OwnedState {
    bool own_owned = false;
    bool synthesized_explorer = false;
    std::wstring mode;
};

OwnedState read_state(const std::wstring& path)
{
    OwnedState s;
    const std::wstring text = read_text_file(path);
    if (text.find(L"own_owned=1") != std::wstring::npos)
        s.own_owned = true;
    if (text.find(L"synthesized=1") != std::wstring::npos)
        s.synthesized_explorer = true;
    const size_t pos = text.find(L"mode=");
    if (pos != std::wstring::npos) {
        size_t end = text.find(L'\n', pos);
        s.mode = text.substr(pos + 5, end == std::wstring::npos ? std::wstring::npos : end - pos - 5);
    }
    return s;
}

bool write_state(const std::wstring& path, const OwnedState& s)
{
    std::wstring text;
    if (!s.mode.empty())
        text += L"mode=" + s.mode + L"\n";
    if (s.own_owned)
        text += L"own_owned=1\n";
    if (s.synthesized_explorer)
        text += L"synthesized=1\n";
    return write_text_file(path, text);
}

bool write_shortcut(const std::wstring& lnk_path, const std::wstring& target,
                    const std::wstring& args, const wchar_t* description, bool with_aumid,
                    const wchar_t* aumid)
{
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                reinterpret_cast<void**>(&link))) ||
        !link)
        return false;
    link->SetPath(target.c_str());
    if (!args.empty())
        link->SetArguments(args.c_str());
    const size_t slash = target.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        link->SetWorkingDirectory(target.substr(0, slash).c_str());
    link->SetDescription(description ? description : L"LightExplorer");
    link->SetIconLocation(target.c_str(), 0);
    link->SetShowCmd(SW_SHOWNORMAL);
    if (with_aumid) {
        static const IID kPropertyStoreIid = {
            0x886d8eeb, 0x8cf2, 0x4446, { 0x8d, 0x02, 0xcd, 0xba, 0x1d, 0xbd, 0xcf, 0x99 } };
        static const PROPERTYKEY kAppUserModelIdKey = {
            { 0x9F4C2855, 0x9F79, 0x4B23, { 0xA4, 0x8E, 0xE2, 0xE1, 0xD0, 0x4C, 0xA3, 0xB1 } }, 5 };
        IPropertyStore* store = nullptr;
        if (SUCCEEDED(link->QueryInterface(kPropertyStoreIid, reinterpret_cast<void**>(&store))) &&
            store) {
            PROPVARIANT pv{};
            pv.vt = VT_LPWSTR;
            pv.pwszVal = const_cast<wchar_t*>(aumid && *aumid ? aumid : L"Light.LightExplorer");
            if (SUCCEEDED(store->SetValue(kAppUserModelIdKey, pv)))
                store->Commit();
            store->Release();
        }
    }
    IPersistFile* file = nullptr;
    HRESULT hr = link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file));
    if (SUCCEEDED(hr) && file)
        hr = file->Save(lnk_path.c_str(), TRUE);
    if (file)
        file->Release();
    link->Release();
    return SUCCEEDED(hr);
}

// Supported shell API for removing a pin (works on Windows 11 where Pin/Unpin verbs are no-ops).
bool unpin_shell_item(const std::wstring& parsing_name)
{
    if (parsing_name.empty())
        return false;
    IShellItem* item = nullptr;
    if (FAILED(SHCreateItemFromParsingName(parsing_name.c_str(), nullptr, IID_IShellItem,
                                           reinterpret_cast<void**>(&item))) ||
        !item)
        return false;
    IStartMenuPinnedList* pinned = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_StartMenuPin, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IStartMenuPinnedList,
                                  reinterpret_cast<void**>(&pinned));
    if (SUCCEEDED(hr) && pinned) {
        hr = pinned->RemoveFromList(item);
        pinned->Release();
    } else {
        hr = E_FAIL;
    }
    item->Release();
    return SUCCEEDED(hr);
}

bool invoke_taskbar_verb(const std::wstring& path, const wchar_t* verb)
{
    if (path.empty() || !file_exists(path))
        return false;
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = verb;
    sei.lpFile = path.c_str();
    sei.nShow = SW_HIDE;
    return ShellExecuteExW(&sei) != FALSE;
}

void notify_shell(const std::wstring& path)
{
    if (!path.empty())
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSH, path.c_str(), nullptr);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSH, nullptr, nullptr);
}

}  // namespace

std::vector<uint8_t> read_taskband_favorites_blob()
{
    static const wchar_t* const kKey =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Taskband";
    DWORD size = 0;
    LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, kKey, L"Favorites", RRF_RT_REG_BINARY,
                                  nullptr, nullptr, &size);
    if (status != ERROR_SUCCESS || size == 0 || size > 4u * 1024u * 1024u)
        return {};
    std::vector<uint8_t> data(size);
    status = RegGetValueW(HKEY_CURRENT_USER, kKey, L"Favorites", RRF_RT_REG_BINARY, nullptr,
                          data.data(), &size);
    if (status != ERROR_SUCCESS)
        return {};
    data.resize(size);
    return data;
}

bool pinned_taskbar_shortcut_exists()
{
    const std::wstring dir = pinned_dir();
    if (dir.empty())
        return false;
    const std::wstring path = join(dir, L"LightExplorer.lnk");
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool use_explicit_taskbar_aumid()
{
    return core::taskbar_pin_uses_explicit_aumid(read_taskband_favorites_blob(),
                                                pinned_taskbar_shortcut_exists());
}

TaskbarPinResult apply_explorer_taskbar_pin(const std::wstring& app_exe,
                                            const std::wstring& shortcut_hint)
{
    TaskbarPinResult result;
    const std::wstring dir = pinned_dir();
    const std::wstring bdir = backup_dir();
    if (dir.empty() || bdir.empty() || app_exe.empty() || !file_exists(app_exe)) {
        result.manual_needed = true;
        result.message = L"Could not locate the taskbar pinned folder. Right-click LightExplorer in "
                         L"Start and choose Pin to taskbar.";
        return result;
    }
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    const std::wstring explorer_pin = join(dir, L"File Explorer.lnk");
    const std::wstring own_pin = join(dir, L"LightExplorer.lnk");
    const std::wstring backup_pin = join(bdir, L"File Explorer.lnk");
    const std::wstring state_path = join(bdir, L"state.txt");
    const std::vector<uint8_t> blob = read_taskband_favorites_blob();
    OwnedState state = read_state(state_path);

    core::TaskbarPinSnapshot snapshot;
    snapshot.explorer_pin_file = file_exists(explorer_pin);
    snapshot.explorer_backup = file_exists(backup_pin);
    snapshot.explorer_in_favorites = core::taskbar_favorites_has_explorer_pin(blob);
    snapshot.own_pin_file = file_exists(own_pin);
    snapshot.own_owned = state.own_owned;
    const core::TaskbarPinMode mode = core::plan_taskbar_pin(snapshot);

    if (mode == core::TaskbarPinMode::HijackExplorer ||
        mode == core::TaskbarPinMode::RepairExplorer) {
        const bool hijack = mode == core::TaskbarPinMode::HijackExplorer;
        if (hijack && !file_exists(backup_pin)) {
            SHCreateDirectoryExW(nullptr, bdir.c_str(), nullptr);
            if (!CopyFileW(explorer_pin.c_str(), backup_pin.c_str(), FALSE)) {
                result.manual_needed = true;
                result.message = L"Could not back up the Explorer taskbar shortcut; taskbar pin "
                                 L"left unchanged. Right-click LightExplorer in Start and choose "
                                 L"Pin to taskbar.";
                return result;
            }
        }
        if (!write_shortcut(explorer_pin, app_exe, L"--explorer-pin --new-window", L"LightExplorer",
                            true, core::kExplorerPinAumid)) {
            result.manual_needed = true;
            result.message = L"Could not update the Explorer taskbar shortcut. Right-click "
                             L"LightExplorer in Start and choose Pin to taskbar.";
            return result;
        }
        state.mode = hijack ? L"hijack" : L"repair";
        state.synthesized_explorer = !hijack && !snapshot.explorer_backup;
        if (state.synthesized_explorer)
            SHCreateDirectoryExW(nullptr, bdir.c_str(), nullptr);
        write_state(state_path, state);
        if (!hijack && snapshot.own_pin_file &&
            !core::taskbar_favorites_contains(blob, L"LightExplorer.lnk")) {
            // Stale LightExplorer.lnk left by old installers that was never in the Taskband cache.
            if (state.own_owned || !core::taskbar_favorites_has_own_pin(blob))
                DeleteFileW(own_pin.c_str());
        }
        notify_shell(explorer_pin);
        result.ok = true;
        result.hijacked_explorer = hijack;
        result.repaired_explorer = !hijack;
        result.message = hijack
                             ? L"The taskbar File Explorer icon now opens LightExplorer."
                             : L"Repaired the taskbar File Explorer shortcut to open LightExplorer.";
        return result;
    }

    if (mode == core::TaskbarPinMode::RefreshOwn ||
        mode == core::TaskbarPinMode::CreateOwn) {
        const bool create = mode == core::TaskbarPinMode::CreateOwn;
        if (create) {
            if (!shortcut_hint.empty())
                invoke_taskbar_verb(shortcut_hint, L"taskbarpin");
            else
                invoke_taskbar_verb(app_exe, L"taskbarpin");
            for (int i = 0; i < 6 && !file_exists(own_pin); ++i)
                Sleep(40);
        }
        const bool explicit_aumid = core::taskbar_pin_uses_explicit_aumid(blob, true);
        const bool written =
            write_shortcut(own_pin, app_exe, L"--new-window", L"LightExplorer", explicit_aumid,
                           L"Light.LightExplorer");
        if (!written) {
            result.manual_needed = true;
            result.message = L"Could not create the LightExplorer taskbar shortcut. Right-click "
                             L"LightExplorer in Start and choose Pin to taskbar.";
            return result;
        }
        if (create) {
            state.mode = L"create";
            state.own_owned = true;
            SHCreateDirectoryExW(nullptr, bdir.c_str(), nullptr);
            write_state(state_path, state);
        }
        const std::vector<uint8_t> after = read_taskband_favorites_blob();
        const bool visible = core::taskbar_favorites_contains(after, L"LightExplorer.lnk");
        notify_shell(own_pin);
        result.own_pin = true;
        if (visible) {
            result.ok = true;
            result.message = L"LightExplorer is pinned to the taskbar.";
        } else {
            result.manual_needed = true;
            result.ok = false;
            result.message =
                L"Windows blocked programmatic taskbar pinning. Right-click LightExplorer in Start "
                L"and choose \"Pin to taskbar\" (then unpin File Explorer if it is still there).";
        }
        return result;
    }

    result.manual_needed = true;
    result.message = L"Taskbar pin was not changed.";
    return result;
}

void restore_explorer_taskbar_pin(const std::wstring& app_exe, bool uninstall)
{
    (void)app_exe;
    const std::wstring dir = pinned_dir();
    const std::wstring bdir = backup_dir();
    if (dir.empty() || bdir.empty())
        return;
    const std::wstring explorer_pin = join(dir, L"File Explorer.lnk");
    const std::wstring own_pin = join(dir, L"LightExplorer.lnk");
    const std::wstring backup_pin = join(bdir, L"File Explorer.lnk");
    const std::wstring state_path = join(bdir, L"state.txt");
    const OwnedState state = read_state(state_path);

    core::TaskbarRestoreSnapshot snapshot;
    snapshot.backup_file = file_exists(backup_pin);
    snapshot.synthesized_explorer = state.synthesized_explorer;
    snapshot.own_owned = state.own_owned;
    snapshot.own_pin_file = file_exists(own_pin);
    snapshot.uninstall = uninstall;
    const core::TaskbarRestorePlan plan = core::plan_taskbar_restore(snapshot);

    if (plan.restore_explorer_from_backup) {
        CopyFileW(backup_pin.c_str(), explorer_pin.c_str(), FALSE);
    } else if (plan.recreate_explorer_pin ||
               (uninstall && !file_exists(explorer_pin))) {
        const std::wstring explorer_exe = explorer_exe_path();
        if (file_exists(explorer_exe)) {
            SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
            write_shortcut(explorer_pin, explorer_exe, L"", L"File Explorer", true,
                           core::kExplorerPinAumid);
        }
    }
    if (plan.remove_own_pin) {
        if (file_exists(own_pin))
            unpin_shell_item(own_pin);
        if (file_exists(own_pin))
            DeleteFileW(own_pin.c_str());
    }
    if (plan.delete_backup || uninstall) {
        DeleteFileW(backup_pin.c_str());
        DeleteFileW(state_path.c_str());
        RemoveDirectoryW(bdir.c_str());
    }
    notify_shell(explorer_pin);
}

}  // namespace platform
