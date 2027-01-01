#pragma once

#include <cwctype>
#include <string>
#include <vector>

// Shared origin-aware rules for the cross-Explorer context menu entry and the unified
// Explorer-context toggle. Pure logic so LightExplorer, the injected shell hook and tests use
// exactly the same labels/filters/migration decisions.

namespace core {

inline constexpr const wchar_t* kOpenInWindowsExplorerLabel = L"Open in Windows Explorer";
inline constexpr const wchar_t* kOpenInLightExplorerLabel = L"Open in LightExplorer";

enum class MenuOrigin {
    LightExplorer,    // menu built/owned by LightExplorer (in-app modern/classic)
    WindowsExplorer,  // stock Explorer / desktop / My PC / hook-drawn shell menu
};

enum class ExplorerEntryKind {
    None,
    ShowInWindowsExplorer,
    ShowInLightExplorer,
};

inline std::wstring normalize_menu_label(const std::wstring& raw)
{
    std::wstring out;
    out.reserve(raw.size());
    bool last_space = true;
    for (wchar_t ch : raw) {
        if (ch == L'&')
            continue;
        const bool space = ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
        if (space) {
            if (!last_space)
                out.push_back(L' ');
            last_space = true;
            continue;
        }
        out.push_back(static_cast<wchar_t>(std::towlower(ch)));
        last_space = false;
    }
    while (!out.empty() && out.back() == L' ')
        out.pop_back();
    return out;
}

inline bool menu_label_equals(const std::wstring& raw, const wchar_t* expected)
{
    return normalize_menu_label(raw) == normalize_menu_label(expected);
}

inline ExplorerEntryKind classify_explorer_entry_label(const std::wstring& raw)
{
    const std::wstring n = normalize_menu_label(raw);
    if (n == L"show in lightexplorer" || n == L"open in lightexplorer" ||
        n == L"view in lightexplorer")
        return ExplorerEntryKind::ShowInLightExplorer;
    if (n == L"show in windows explorer" || n == L"open in windows explorer" ||
        n == L"view in windows explorer" || n == L"show in file explorer" ||
        n == L"open in file explorer" || n == L"view in file explorer")
        return ExplorerEntryKind::ShowInWindowsExplorer;
    return ExplorerEntryKind::None;
}

inline bool is_cross_explorer_entry_label(const std::wstring& raw)
{
    return classify_explorer_entry_label(raw) != ExplorerEntryKind::None;
}

// Opposite entry for the menu's owner: LightExplorer menus offer Windows Explorer and
// Windows Explorer menus offer LightExplorer. Never the same target twice.
inline const wchar_t* opposite_explorer_entry_label(MenuOrigin origin)
{
    return origin == MenuOrigin::LightExplorer ? kOpenInWindowsExplorerLabel
                                               : kOpenInLightExplorerLabel;
}

inline ExplorerEntryKind opposite_explorer_entry_kind(MenuOrigin origin)
{
    return origin == MenuOrigin::LightExplorer ? ExplorerEntryKind::ShowInWindowsExplorer
                                               : ExplorerEntryKind::ShowInLightExplorer;
}

// Shell-provided menus are stripped of every cross-Explorer entry (legacy/duplicate labels
// included); the owner then appends exactly one opposite entry when enabled.
inline std::vector<std::wstring> resolve_explorer_menu_labels(
    MenuOrigin origin, bool enabled, const std::vector<std::wstring>& shell_labels)
{
    std::vector<std::wstring> out;
    out.reserve(shell_labels.size() + 1);
    for (const auto& label : shell_labels) {
        if (is_cross_explorer_entry_label(label))
            continue;
        out.push_back(label);
    }
    if (enabled)
        out.emplace_back(opposite_explorer_entry_label(origin));
    return out;
}

// Unified toggle migration: INI key -> registry mirror (older branch) -> legacy folder verb
// registration state.
struct ShowInExplorerMigration {
    bool has_ini_key = false;
    bool ini_value = true;
    bool has_registry_value = false;
    bool registry_value = true;
    bool legacy_folder_verbs_registered = false;
};

inline bool resolve_show_in_explorer_entry(const ShowInExplorerMigration& m)
{
    if (m.has_ini_key)
        return m.ini_value;
    if (m.has_registry_value)
        return m.registry_value;
    return m.legacy_folder_verbs_registered;
}

inline bool is_this_pc_folder_path(const std::wstring& raw)
{
    const std::wstring n = normalize_menu_label(raw);
    return n == L"::thispc" || n == L"shell:mycomputerfolder" ||
           n == L"::{20d04fe0-3aea-1069-a2d8-08002b30309d}" ||
           n.find(L"20d04fe0-3aea-1069-a2d8-08002b30309d") != std::wstring::npos;
}

inline std::wstring quoted_command_arg(const std::wstring& path)
{
    return L"\"" + path + L"\"";
}

// Launch args for the hook's synthetic "Open in LightExplorer" action. My PC opens the My PC
// shell root; a normal folder opens that folder; desktop opens the Desktop folder.
inline std::wstring light_explorer_launch_args_for_target(const std::wstring& target_folder)
{
    if (target_folder.empty() || is_this_pc_folder_path(target_folder))
        return L"\"::thispc\"";
    return quoted_command_arg(target_folder);
}

inline std::wstring windows_explorer_args_for_target(const std::wstring& target_folder)
{
    if (target_folder.empty() || is_this_pc_folder_path(target_folder))
        return L"shell:MyComputerFolder";
    return quoted_command_arg(target_folder);
}

}  // namespace core
