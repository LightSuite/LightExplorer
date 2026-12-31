#include "recycle_bin.h"

#include <algorithm>
#include <cstring>
#include <vector>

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
#include <shlwapi.h>
#include <propidl.h>
#include <propsys.h>

namespace platform {

namespace {

template <typename T>
void release_com(T*& p)
{
    if (p) {
        p->Release();
        p = nullptr;
    }
}

using PSGetPropertyKeyFromNameFn = HRESULT(WINAPI*)(PCWSTR, PROPERTYKEY*);

struct PropKeys {
    HMODULE propsys = nullptr;
    PSGetPropertyKeyFromNameFn get = nullptr;
    PROPERTYKEY deleted_from{};
    PROPERTYKEY date_deleted{};
    PROPERTYKEY size{};
    PROPERTYKEY item_type{};
    PROPERTYKEY date_modified{};
    PROPERTYKEY date_created{};
    PROPERTYKEY file_attrs{};
    bool have_deleted_from = false;
    bool have_date_deleted = false;
    bool have_size = false;
    bool have_item_type = false;
    bool have_date_modified = false;
    bool have_date_created = false;
    bool have_file_attrs = false;

    PropKeys()
    {
        propsys = LoadLibraryW(L"propsys.dll");
        if (propsys)
            get = reinterpret_cast<PSGetPropertyKeyFromNameFn>(
                reinterpret_cast<void*>(GetProcAddress(propsys, "PSGetPropertyKeyFromName")));
        have_deleted_from = key(L"System.Recycle.DeletedFrom", deleted_from);
        have_date_deleted = key(L"System.Recycle.DateDeleted", date_deleted);
        have_size = key(L"System.Size", size);
        have_item_type = key(L"System.ItemTypeText", item_type);
        have_date_modified = key(L"System.DateModified", date_modified);
        have_date_created = key(L"System.DateCreated", date_created);
        have_file_attrs = key(L"System.FileAttributes", file_attrs);
    }
    ~PropKeys()
    {
        if (propsys)
            FreeLibrary(propsys);
    }
    bool key(const wchar_t* name, PROPERTYKEY& out) const
    {
        return get && SUCCEEDED(get(name, &out));
    }
};

std::wstring prop_string(IPropertyStore* store, const PROPERTYKEY& key, bool have)
{
    if (!store || !have)
        return {};
    PROPVARIANT pv;
    PropVariantInit(&pv);
    std::wstring out;
    if (SUCCEEDED(store->GetValue(key, &pv))) {
        if (pv.vt == VT_LPWSTR && pv.pwszVal)
            out = pv.pwszVal;
        else if (pv.vt == VT_BSTR && pv.bstrVal)
            out = pv.bstrVal;
        else if (pv.vt == VT_LPSTR && pv.pszVal)
            out.assign(pv.pszVal, pv.pszVal + strlen(pv.pszVal));
    }
    PropVariantClear(&pv);
    return out;
}

uint64_t prop_u64(IPropertyStore* store, const PROPERTYKEY& key, bool have)
{
    if (!store || !have)
        return 0;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    uint64_t out = 0;
    if (SUCCEEDED(store->GetValue(key, &pv))) {
        switch (pv.vt) {
        case VT_UI8: out = pv.uhVal.QuadPart; break;
        case VT_I8: out = static_cast<uint64_t>(pv.hVal.QuadPart); break;
        case VT_UI4: out = pv.ulVal; break;
        case VT_I4: out = static_cast<uint64_t>(pv.lVal); break;
        case VT_UI2: out = pv.uiVal; break;
        default: break;
        }
    }
    PropVariantClear(&pv);
    return out;
}

uint64_t prop_filetime(IPropertyStore* store, const PROPERTYKEY& key, bool have)
{
    if (!store || !have)
        return 0;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    uint64_t out = 0;
    if (SUCCEEDED(store->GetValue(key, &pv))) {
        if (pv.vt == VT_FILETIME) {
            ULARGE_INTEGER v;
            v.LowPart = pv.filetime.dwLowDateTime;
            v.HighPart = pv.filetime.dwHighDateTime;
            out = v.QuadPart;
        }
    }
    PropVariantClear(&pv);
    return out;
}

std::wstring item_string(IShellItem2* item, const PROPERTYKEY& key, bool have)
{
    if (!item || !have)
        return {};
    PWSTR value = nullptr;
    std::wstring out;
    if (SUCCEEDED(item->GetString(key, &value)) && value) {
        out = value;
        CoTaskMemFree(value);
    }
    return out;
}

bool confirm_destructive(void* owner, const wchar_t* instruction, const wchar_t* content)
{
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = static_cast<HWND>(owner);
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    cfg.pszWindowTitle = L"Recycle Bin";
    cfg.pszMainIcon = TD_WARNING_ICON;
    cfg.pszMainInstruction = instruction;
    cfg.pszContent = content;
    cfg.dwCommonButtons = TDCBF_YES_BUTTON | TDCBF_NO_BUTTON;
    cfg.nDefaultButton = IDNO;
    int pressed = 0;
    if (FAILED(TaskDialogIndirect(&cfg, &pressed, nullptr, nullptr)))
        return false;
    return pressed == IDYES;
}

HRESULT delete_shell_items(const std::vector<IShellItem*>& items)
{
    if (items.empty())
        return S_OK;
    IFileOperation* op = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_IFileOperation,
                                  reinterpret_cast<void**>(&op));
    if (FAILED(hr) || !op)
        return FAILED(hr) ? hr : E_FAIL;
    // The native TaskDialog above is the confirmation; the shell operation itself stays silent.
    op->SetOperationFlags(FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT);
    for (IShellItem* item : items) {
        hr = op->DeleteItem(item, nullptr);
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
    release_com(op);
    return hr;
}

}  // namespace

std::vector<core::FileEntry> enumerate_recycle_bin(std::wstring& error)
{
    error.clear();
    std::vector<core::FileEntry> out;
    IShellItem* bin = nullptr;
    IShellFolder* folder = nullptr;
    IEnumIDList* ids = nullptr;
    // BHID_SFObject (shlguid.h) as a local constant so initguid does not duplicate shlguid.
    static const GUID kBhIdSfObject = { 0x3981e224, 0xf559, 0x11d3,
                                        { 0x8e, 0x3a, 0x00, 0xc0, 0x4f, 0x68, 0x37, 0xd5 } };
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    PropKeys keys;
    do {
        if (FAILED(SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr,
                                        IID_PPV_ARGS(&bin))) ||
            !bin) {
            error = L"Could not open the Recycle Bin.";
            break;
        }
        if (FAILED(bin->BindToHandler(nullptr, kBhIdSfObject, IID_PPV_ARGS(&folder))) || !folder) {
            error = L"Could not enumerate the Recycle Bin.";
            break;
        }
        if (FAILED(folder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &ids)) ||
            !ids) {
            error = L"Could not enumerate the Recycle Bin.";
            break;
        }
        LPITEMIDLIST pidl = nullptr;
        while (ids->Next(1, &pidl, nullptr) == S_OK && pidl) {
            IShellItem2* item = nullptr;
            if (SUCCEEDED(SHCreateItemWithParent(nullptr, folder, pidl, IID_PPV_ARGS(&item))) && item) {
                core::FileEntry e;
                PWSTR display = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &display)) && display) {
                    e.name = display;
                    CoTaskMemFree(display);
                }
                PWSTR parsing = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &parsing)) &&
                    parsing) {
                    e.path = parsing;
                    CoTaskMemFree(parsing);
                }
                if (e.path.empty()) {
                    PWSTR desk = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_DESKTOPABSOLUTEEDITING, &desk)) &&
                        desk) {
                        e.path = desk;
                        CoTaskMemFree(desk);
                    }
                }
                IPropertyStore* store = nullptr;
                if (SUCCEEDED(item->GetPropertyStore(GPS_DEFAULT, IID_PPV_ARGS(&store))) && store) {
                    e.original_location = prop_string(store, keys.deleted_from, keys.have_deleted_from);
                    if (e.original_location.empty())
                        e.original_location = item_string(item, keys.deleted_from, keys.have_deleted_from);
                    e.deleted_time = prop_filetime(store, keys.date_deleted, keys.have_date_deleted);
                    e.size = prop_u64(store, keys.size, keys.have_size);
                    e.mtime = prop_filetime(store, keys.date_modified, keys.have_date_modified);
                    e.ctime = prop_filetime(store, keys.date_created, keys.have_date_created);
                    const uint64_t attrs = prop_u64(store, keys.file_attrs, keys.have_file_attrs);
                    e.attrs = static_cast<uint32_t>(attrs);
                    e.is_dir = (e.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
                    e.type_name = prop_string(store, keys.item_type, keys.have_item_type);
                    release_com(store);
                }
                if (e.name.empty())
                    e.name = core::file_name(e.original_location);
                if (e.type_name.empty())
                    e.type_name = core::type_name_for(e.name, e.is_dir);
                if (!e.path.empty())
                    out.push_back(std::move(e));
            }
            release_com(item);
            CoTaskMemFree(pidl);
            pidl = nullptr;
        }
    } while (false);
    release_com(ids);
    release_com(folder);
    release_com(bin);
    if (SUCCEEDED(com))
        CoUninitialize();
    return out;
}

core::OpResult restore_recycle_items(const std::vector<std::wstring>& parsing_names, void* owner)
{
    (void)owner;
    core::OpResult r;
    if (parsing_names.empty()) {
        r.ok = true;
        return r;
    }
    struct Pending {
        IShellItem* item = nullptr;
        std::wstring dest;
    };
    std::vector<Pending> pending;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    HRESULT hr = S_OK;
    {
        PropKeys keys;
        for (const std::wstring& name : parsing_names) {
            IShellItem2* item = nullptr;
            if (FAILED(SHCreateItemFromParsingName(name.c_str(), nullptr, IID_PPV_ARGS(&item))) ||
                !item)
                continue;
            std::wstring from = item_string(item, keys.deleted_from, keys.have_deleted_from);
            if (from.empty()) {
                IPropertyStore* store = nullptr;
                if (SUCCEEDED(item->GetPropertyStore(GPS_DEFAULT, IID_PPV_ARGS(&store))) && store) {
                    from = prop_string(store, keys.deleted_from, keys.have_deleted_from);
                    release_com(store);
                }
            }
            if (from.empty()) {
                release_com(item);
                continue;
            }
            Pending p;
            p.item = item;
            p.dest = core::normalize_path_lexical(from);
            pending.push_back(std::move(p));
        }
        if (!pending.empty()) {
            IFileOperation* op = nullptr;
            hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_IFileOperation,
                                  reinterpret_cast<void**>(&op));
            if (SUCCEEDED(hr) && op) {
                op->SetOperationFlags(FOF_NOCONFIRMATION | FOF_NOCONFIRMMKDIR | FOF_NOERRORUI |
                                      FOF_SILENT);
                for (auto& p : pending) {
                    IShellItem* dest = nullptr;
                    hr = SHCreateItemFromParsingName(p.dest.c_str(), nullptr, IID_IShellItem,
                                                     reinterpret_cast<void**>(&dest));
                    if (FAILED(hr) || !dest) {
                        // Original folder may have been removed: recreate it before moving back.
                        SHCreateDirectoryExW(nullptr, p.dest.c_str(), nullptr);
                        hr = SHCreateItemFromParsingName(p.dest.c_str(), nullptr, IID_IShellItem,
                                                         reinterpret_cast<void**>(&dest));
                    }
                    if (SUCCEEDED(hr) && dest)
                        hr = op->MoveItem(p.item, dest, nullptr, nullptr);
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
                release_com(op);
            }
        }
    }
    for (auto& p : pending)
        release_com(p.item);
    if (SUCCEEDED(com))
        CoUninitialize();
    if (SUCCEEDED(hr) && !pending.empty()) {
        r.ok = true;
        return r;
    }
    if (SUCCEEDED(hr) && pending.empty() && !parsing_names.empty()) {
        r.error = L"Could not find the original location for the selected items.";
        return r;
    }
    r.error = L"Could not restore the selected Recycle Bin items.";
    return r;
}

core::OpResult delete_recycle_items(const std::vector<std::wstring>& parsing_names, void* owner)
{
    core::OpResult r;
    if (parsing_names.empty()) {
        r.ok = true;
        return r;
    }
    const std::wstring instruction = parsing_names.size() == 1
        ? L"Are you sure you want to permanently delete this item?"
        : L"Are you sure you want to permanently delete these " +
              std::to_wstring(parsing_names.size()) + L" items?";
    const std::wstring content = L"You won't be able to restore them from the Recycle Bin.";
    if (!confirm_destructive(owner, instruction.c_str(), content.c_str())) {
        r.cancelled = true;
        r.error = L"The operation was canceled.";
        return r;
    }
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    std::vector<IShellItem*> items;
    for (const std::wstring& name : parsing_names) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(name.c_str(), nullptr, IID_PPV_ARGS(&item))) &&
            item)
            items.push_back(item);
    }
    const HRESULT hr = delete_shell_items(items);
    for (IShellItem* item : items)
        release_com(item);
    if (SUCCEEDED(com))
        CoUninitialize();
    if (SUCCEEDED(hr)) {
        r.ok = true;
        return r;
    }
    r.error = L"Could not permanently delete the selected Recycle Bin items.";
    return r;
}

core::OpResult empty_recycle_bin(void* owner)
{
    core::OpResult r;
    std::wstring error;
    const std::vector<core::FileEntry> items = enumerate_recycle_bin(error);
    if (!error.empty()) {
        r.error = error;
        return r;
    }
    if (items.empty()) {
        r.ok = true;
        return r;
    }
    const std::wstring instruction = L"Are you sure you want to permanently delete all items in the Recycle Bin?";
    const std::wstring content = L"You won't be able to restore these " +
        std::to_wstring(items.size()) + (items.size() == 1 ? L" item." : L" items.");
    if (!confirm_destructive(owner, instruction.c_str(), content.c_str())) {
        r.cancelled = true;
        r.error = L"The operation was canceled.";
        return r;
    }
    std::vector<std::wstring> names;
    names.reserve(items.size());
    for (const auto& e : items)
        names.push_back(e.path);
    // Reuse the deletion path without a second confirmation.
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    std::vector<IShellItem*> shell_items;
    for (const std::wstring& name : names) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(name.c_str(), nullptr, IID_PPV_ARGS(&item))) &&
            item)
            shell_items.push_back(item);
    }
    const HRESULT hr = delete_shell_items(shell_items);
    for (IShellItem* item : shell_items)
        release_com(item);
    if (SUCCEEDED(com))
        CoUninitialize();
    if (SUCCEEDED(hr)) {
        r.ok = true;
        return r;
    }
    r.error = L"Could not empty the Recycle Bin.";
    return r;
}

}  // namespace platform
