#pragma once

#include <cstddef>
#include <string>

namespace core {

// CLI flags for the native Explorer on/off shortcuts (no window, no admin, DEV-blocked).
constexpr wchar_t kExplorerOnFlag[] = L"--explorer-on";
constexpr wchar_t kExplorerOffFlag[] = L"--explorer-off";
constexpr wchar_t kExplorerSilentFlag[] = L"--silent";

// Exit codes of the explorer-integration CLI: 0 ok (idempotent), 2 registry/flag error,
// 3 blocked in DEV sandbox.
constexpr int kExplorerCliOk = 0;
constexpr int kExplorerCliError = 2;
constexpr int kExplorerCliDevBlocked = 3;

struct ExplorerCliFlags {
    bool on = false;
    bool off = false;
    bool silent = false;
    bool no_taskbar = false;
    int folder_verb = -1;  // -1 follow on/off, 0 remove folder menu verb, 1 force it
};

// Returns true when `arg` is one of the explorer CLI flags and records it.
bool parse_explorer_cli_flag(const std::wstring& arg, ExplorerCliFlags& flags);

struct ExplorerShortcutSpec {
    const wchar_t* file_name;
    const wchar_t* args;
    const wchar_t* description;
};

// Start Menu shortcuts created by setup (main app + ON/OFF default-file-manager toggles).
const ExplorerShortcutSpec* explorer_start_menu_shortcuts(size_t& count);
const wchar_t* explorer_desktop_shortcut_name();

struct IntegrationResult {
    int exit_code = 0;
    std::wstring message;
    bool error = false;
};

}  // namespace core
