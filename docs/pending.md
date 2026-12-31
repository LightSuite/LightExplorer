# LightExplorer — Pending / Known Gaps

## Active / unverified
- Terminal pane: only embedded non-admin PowerShell/Terminal entries (admin options removed from menu in v0.1.67; elevated terminal helper code remains inert/unexposed). Verified embedded persistent sessions across switches/Preview, X kills all, Cascadia Mono.
- Global integration live limits: Win10 not tested on real Win10 machine; elevated apps UAC not live-tested (HKCU COM only); legacy comdlg32 apps (Paint Open/7-Zip/WinRAR) not re-tested app-by-app; Intel UWP-only graphics app without Start Menu .lnk may not appear; real Recycle Bin restore/delete/empty not live-tested; Windows Terminal external font untouched; locked old hook DLLs remain mapped by system/third-party processes until exit/reboot (RunOnce cleanup handles uninstall leftovers conditionally).
- Contracts beta gate files (`scripts/contracts.txt`, `verify-contracts.ps1`, `contract_driver.h`, build.ps1 step) are deprecated per user unless another agent removed them.
- Known visual/feature gaps: command-bar glyph approximations vs capture; Settings overlay legacy font ramp; Details select-all assumes Name leftmost; curated context menu subset (third-party verbs/Send to not exposed); Share only notice; zip browse/drag not wired; Office New disabled; Network opens shell folder.

## How to iterate cheaply (DEV)
- `scripts\build.bat skip-tests` -> targeted `LightExplorerRender.exe --flows build\qa\flows <flow>` / `--render build\qa\renders <screen>`; `skip-tests` + `--leaks quick|process` available; full build only at delivery.
- DEV diagnostics: `LIGHTEXPLORER_DEVDIAG=1` or `--dev-diag[=path]` -> `%LOCALAPPDATA%\LightExplorer-DEV\devdiag.log` (rotated); `LightExplorer-DEV.exe --dev --dev-diag-dump` prints health; DEV walls block system/network/updater/integration changes.
