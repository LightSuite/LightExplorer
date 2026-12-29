# LightExplorer

Ultra-light native Windows 10/11 file manager. Single C++17 Win32 executable: no Electron, no runtime, no telemetry.

![Windows 11 File Explorer vs LightExplorer](docs/screenshots/demo.gif)

Windows 11 File Explorer (left) vs LightExplorer 0.1.21 (right), independent cold starts on the same PC/HDD, real time:

| Test | Explorer | LightExplorer |
|---|---|---|
| First window (This PC) | 1.70 s | **0.23 s** |
| Heavy folder (304 items) | 2.39 s | **0.30 s** |
| Search `evanescence` in `F:\SoulseekQt` | 4.98 s | **1.75 s** |

Frames captured per window with `PrintWindow`. Windows Search indexing is disabled on this PC (Explorer's yellow warning is hidden in the GIF); LightExplorer searches without an index.

## Features

- **Win11 look & feel**: Mica Alt backdrop, custom tabs/caption buttons, light/dark theme, PerMonitorV2 DPI, Fluent icons, system font.
- **Explorer workflow**: tabs with history and session restore, breadcrumbs + editable address bar (`Ctrl+L`), command bar, navigation pane, details/preview panes, 7 views.
- **Fast by design**: async directory enumeration, virtualized views, async shell icons/thumbnails, bounded caches; stays responsive in large folders.
- **Search without indexing**: type the query, press `Enter` or click the magnifier; recursive file-name search, `Esc` clears.
- **Real file operations**: new folder/shortcut/document/image, inline rename (`F2`), Recycle Bin delete (`Shift+Delete` = permanent), cut/copy/paste, Properties, rotate image, set wallpaper, native file picker.
- **Reversible HKCU integration**: Open in LightExplorer / default file manager ON-OFF shortcuts and menu toggles, show/hide taskbar button, uninstall restores Windows Explorer defaults.
- **Portable & private**: no network in normal use, no telemetry; settings in `%LOCALAPPDATA%\LightExplorer\settings.ini`; explicit GitHub update check only.

## Install

Download `LightExplorer-v<version>-win64-setup.exe` (per-user, no admin) or the portable zip from [Releases](https://github.com/LightSuite/LightExplorer/releases). Optional setup steps: desktop/Start Menu shortcuts, default file manager, replace Explorer taskbar shortcut; uninstall is reversible.

## Screenshots

Fresh renders from the current build with a neutral fixture (`build\LightExplorerRender.exe --render`):

| This PC | Large icons |
|---|---|
| ![This PC](docs/screenshots/thispc.png) | ![Folder](docs/screenshots/folder-large-icons.png) |

| Pictures + Preview pane | Details view + Details pane |
|---|---|
| ![Preview](docs/screenshots/pictures-preview.png) | ![Details](docs/screenshots/details-pane.png) |

| Context menu | Options submenu |
|---|---|
| ![Context menu](docs/screenshots/context-menu.png) | ![Options](docs/screenshots/more-options.png) |

| Dark theme | Home / folder previews |
|---|---|
| ![Dark folder](docs/screenshots/folder-dark.png) | ![Home](docs/screenshots/home.png) |

Also in `docs/screenshots/`: `picker.png` (native file picker), `settings.png` (settings overlay).

## CLI

```powershell
LightExplorer.exe --path <folder>                    # open at folder
LightExplorer.exe --navigate <folder>               # navigate an existing window
LightExplorer.exe --explorer-on|--explorer-off [--silent]
LightExplorer.exe --pick-folder|--pick-files <out>   # windowless picker for other apps
LightExplorer.exe --version
```

## Build & test

Requires MinGW-w64 UCRT64 (`g++`, `windres`, `objdump` on `PATH`).

```powershell
cmd /c scripts\build.bat                 # tests + app + DEV + setup + render harness
build\LightExplorer-tests.exe            # core + FakePlatform tests
build\LightExplorerRender.exe --render build\qa\renders [screen|all]
build\LightExplorerRender.exe --flows  build\qa\flows   [flow|all]
powershell -ExecutionPolicy Bypass -File scripts\release-local.ps1
```

## Technical

- **Core**: `src/core/` pure C++17 model/helpers/settings/selection/integration (`Platform` seam, no Win32 UI).
- **Platform**: `src/platform/` Win32 enumeration, `IFileOperation`, clipboard, shell icons/thumbnails, WIC/GDI+, HKCU integration, worker threads.
- **UI**: `src/ui/` single-source layout (`explorer_layout.cpp`), state/actions/menus (`explorer_app.*`), paint/input/hit-test, Win32 host; theme and metrics centralized.
- **Tests**: `LightExplorer-tests.exe` 253 checks; flows 16 flows / 436 checks; windowless PNG renders + `scripts\make-fixtures.py` for DEV smoke.
- **DEV**: `LightExplorer-DEV.exe` / `--dev` uses isolated data/AUMID/mutex/class, fails closed if elevated or misconfigured, blocks shell/background side effects.
- **Docs**: `AGENTS.md` (invariants/hot paths), `SECURITY.md`, `docs/qa-coverage.md`, `docs/pending.md`.
