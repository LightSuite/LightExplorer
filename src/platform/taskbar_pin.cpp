#include "platform/taskbar_pin.h"

#include <iterator>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "core/taskbar_pin.h"

namespace platform {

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
    wchar_t appdata[1024]{};
    const DWORD len = GetEnvironmentVariableW(L"APPDATA", appdata, static_cast<DWORD>(std::size(appdata)));
    if (len == 0 || len >= std::size(appdata))
        return false;
    const std::wstring path = std::wstring(appdata, len) +
                              L"\\Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar\\"
                              L"LightExplorer.lnk";
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool use_explicit_taskbar_aumid()
{
    return core::taskbar_pin_uses_explicit_aumid(read_taskband_favorites_blob(),
                                                pinned_taskbar_shortcut_exists());
}

}  // namespace platform
