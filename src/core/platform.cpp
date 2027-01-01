#include "core/platform.h"

#include "core/explorer_integration.h"

namespace core {

bool parse_explorer_cli_flag(const std::wstring& arg, ExplorerCliFlags& flags)
{
    if (arg == kExplorerOnFlag) {
        flags.on = true;
        return true;
    }
    if (arg == kExplorerOffFlag) {
        flags.off = true;
        return true;
    }
    if (arg == kExplorerSilentFlag) {
        flags.silent = true;
        return true;
    }
    if (arg == L"--no-taskbar-pin") {
        flags.no_taskbar = true;
        return true;
    }
    if (arg == L"--no-folder-verb") {
        flags.folder_verb = 0;
        return true;
    }
    if (arg == L"--folder-verb") {
        flags.folder_verb = 1;
        return true;
    }
    return false;
}

const ExplorerShortcutSpec* explorer_start_menu_shortcuts(size_t& count)
{
    static const ExplorerShortcutSpec kSpecs[] = {
        // The primary Start Menu shortcut starts a new window; Windows also uses it as the
        // template when pinning to the taskbar, so taskbar middle-click / relaunch opens a new
        // window while a bare exe launch keeps the taskbar-click toggle/restore behavior.
        { L"LightExplorer.lnk", L"--new-window", L"LightExplorer" },
        { L"LightExplorer (ON).lnk", kExplorerOnFlag,
          L"Use LightExplorer as the default file manager" },
        { L"LightExplorer (OFF).lnk", kExplorerOffFlag,
          L"Restore Windows Explorer as the default file manager" },
    };
    count = sizeof(kSpecs) / sizeof(kSpecs[0]);
    return kSpecs;
}

const wchar_t* explorer_desktop_shortcut_name()
{
    return L"LightExplorer.lnk";
}

IntegrationResult run_explorer_integration(Platform& platform, bool enable, bool taskbar,
                                           int folder_verb)
{
    IntegrationResult result;
    if (platform.is_dev()) {
        result.exit_code = kExplorerCliDevBlocked;
        result.error = true;
        result.message = L"Explorer integration changes are blocked in the LightExplorer DEV sandbox.";
        return result;
    }
    // Once the user turned the optional folder-menu verb off, unqualified enable/rebuilds
    // (--explorer-on without --folder-verb) must preserve that choice instead of re-adding it.
    bool want_folder_verb;
    if (folder_verb >= 0)
        want_folder_verb = folder_verb != 0;
    else if (!enable)
        want_folder_verb = false;
    else
        want_folder_verb = platform.shell_integration_active()
                               ? platform.shell_folder_verb_registered()
                               : true;
    const OpResult op = platform.set_shell_integration(want_folder_verb, enable);
    if (!op.ok) {
        result.exit_code = kExplorerCliError;
        result.error = true;
        result.message = op.error.empty() ? L"Could not update the Explorer integration." : op.error;
        return result;
    }
    std::wstring extra;
    if (taskbar) {
        const OpResult pin = platform.set_taskbar_integration(enable);
        if (!pin.ok && !pin.error.empty())
            extra = L"\n" + pin.error;
        else if (pin.ok && !pin.info.empty())
            extra = L"\n" + pin.info;
    }
    result.exit_code = kExplorerCliOk;
    result.error = false;
    result.message = (enable ? L"LightExplorer is now your default file manager."
                             : L"Windows Explorer is restored as the default file manager.") +
                     extra;
    return result;
}

}  // namespace core
