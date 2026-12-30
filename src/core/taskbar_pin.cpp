#include "core/taskbar_pin.h"

#include <cwchar>

namespace core {
namespace {

bool contains_utf16_ci(const std::vector<uint8_t>& blob, const wchar_t* needle)
{
    if (!needle || !*needle)
        return false;
    const size_t needle_len = std::wcslen(needle);
    if (blob.size() < needle_len * 2)
        return false;
    auto lower_u16 = [](uint16_t c) -> uint16_t {
        return (c >= 'A' && c <= 'Z') ? static_cast<uint16_t>(c + 32) : c;
    };
    for (size_t off = 0; off + needle_len * 2 <= blob.size(); ++off) {
        bool match = true;
        for (size_t i = 0; i < needle_len; ++i) {
            const uint16_t want = static_cast<uint16_t>(needle[i]);
            const uint16_t have = static_cast<uint16_t>(
                blob[off + i * 2] | (static_cast<uint16_t>(blob[off + i * 2 + 1]) << 8));
            if (lower_u16(have) != lower_u16(want)) {
                match = false;
                break;
            }
        }
        if (match)
            return true;
    }
    return false;
}

}  // namespace

bool taskbar_favorites_contains(const std::vector<uint8_t>& favorites_blob, const wchar_t* name)
{
    return contains_utf16_ci(favorites_blob, name);
}

bool taskbar_favorites_has_explorer_pin(const std::vector<uint8_t>& favorites_blob)
{
    return contains_utf16_ci(favorites_blob, L"File Explorer.lnk") ||
           contains_utf16_ci(favorites_blob, L"Microsoft.Windows.Explorer");
}

bool taskbar_favorites_has_own_pin(const std::vector<uint8_t>& favorites_blob)
{
    return contains_utf16_ci(favorites_blob, L"LightExplorer.lnk") ||
           contains_utf16_ci(favorites_blob, L"Light.LightExplorer") ||
           contains_utf16_ci(favorites_blob, L"Microsoft.Windows.Explorer");
}

bool taskbar_pin_uses_explicit_aumid(const std::vector<uint8_t>& favorites_blob,
                                     bool pinned_shortcut_exists)
{
    if (!pinned_shortcut_exists)
        return true;
    const bool has_pinned_entry = contains_utf16_ci(favorites_blob, L"LightExplorer.lnk");
    const bool has_explicit_id = contains_utf16_ci(favorites_blob, L"Light.LightExplorer");
    // A cached pinned item without our explicit AUMID is a legacy (implicit-identity) pin.
    return !(has_pinned_entry && !has_explicit_id);
}

TaskbarPinMode plan_taskbar_pin(const TaskbarPinSnapshot& snapshot)
{
    if (snapshot.explorer_pin_file)
        return TaskbarPinMode::HijackExplorer;
    if (snapshot.explorer_in_favorites)
        return TaskbarPinMode::RepairExplorer;
    if (snapshot.own_pin_file)
        return TaskbarPinMode::RefreshOwn;
    return TaskbarPinMode::CreateOwn;
}

TaskbarRestorePlan plan_taskbar_restore(const TaskbarRestoreSnapshot& snapshot)
{
    TaskbarRestorePlan plan;
    if (snapshot.backup_file)
        plan.restore_explorer_from_backup = true;
    else if (snapshot.synthesized_explorer)
        plan.recreate_explorer_pin = true;
    plan.remove_own_pin = snapshot.own_owned || (snapshot.uninstall && snapshot.own_pin_file);
    plan.delete_backup = snapshot.backup_file || snapshot.synthesized_explorer || snapshot.own_owned;
    return plan;
}

}  // namespace core
