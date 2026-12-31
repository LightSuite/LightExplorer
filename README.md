<div align="center">

<img src="docs/screenshots/icon.png" alt="LightExplorer icon" width="96">

<h1>LightExplorer</h1>

<p><strong>A fast, native file manager for Windows 11</strong></p>

<p>LightExplorer replaces Windows 11 File Explorer with a lighter, faster window that looks and behaves like the one you already know. Tabs, previews, details, real file operations and a reversible Explorer integration are built in.</p>

<p>It is a single C++17 Win32 executable: no Electron, no runtime to install, and no telemetry.</p>

<p>
  <a href="https://github.com/LightSuite/LightExplorer/releases/latest"><img src="https://img.shields.io/github/v/release/LightSuite/LightExplorer?style=flat&label=release&color=08C" alt="Latest release"></a>
  <a href="#notes"><img src="https://img.shields.io/badge/Windows%2010%2022H2%20%7C%2011%20x64-4493F8?style=flat-square&logo=windows&logoColor=white" alt="Windows 10 22H2 and Windows 11 x64"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/LightSuite/LightExplorer?style=flat&color=08C" alt="MIT License"></a>
</p>

<p>
  <a href="https://github.com/LightSuite/LightExplorer/releases/latest">Download</a> ·
  <a href="#features">Features</a> ·
  <a href="#screenshots">Screenshots</a> ·
  <a href="#installation">Installation</a> ·
  <a href="#usage">Usage</a> ·
  <a href="#building-from-source">Build from source</a> ·
  <a href="#notes">Notes</a>
</p>

</div>

<p align="center"><img src="docs/screenshots/demo.gif" alt="Windows 11 File Explorer and LightExplorer cold start side by side" width="100%"></p>

## Why LightExplorer

Windows 11 File Explorer is familiar, but it is slow to open, slow on large folders, and slow to search. LightExplorer keeps the layout and shortcuts you already use while starting faster and staying responsive on big directories.

The numbers below were measured as independent cold starts on the same PC and hard drive:

| | LightExplorer | Windows 11 File Explorer |
|---|---|---|
| First window (This PC) | **0.23 s** | 1.70 s |
| Heavy folder (304 items) | **0.30 s** | 2.39 s |
| Search `evanescence` in `F:\SoulseekQt` | **1.75 s** | 4.98 s |

<sub>Cold-start benchmark on the same PC and HDD. Your own results depend on your hardware and folder contents.</sub>

## Table of contents

- [Why LightExplorer](#why-lightexplorer)
- [Features](#features)
- [Screenshots](#screenshots)
- [Installation](#installation)
- [Usage](#usage)
- [Building from source](#building-from-source)
- [Notes](#notes)
- [Contributing](#contributing)
- [License](#license)
- [Acknowledgements](#acknowledgements)

## Features

**Navigation & tabs**

- **Tabs that remember:** each tab keeps its own history and comes back on the next launch.
- **Familiar navigation:** breadcrumbs, an editable address bar (`Ctrl+L`), the command bar and the navigation pane work like Explorer.
- **Search without an index:** type a query, press `Enter` or click the magnifier to search, and `Esc` clears it.
- **Seven view layouts:** from small icons and details to large icons and tiles.

**Views & previews**

- **Preview pane:** see pictures, PDFs, Office documents, audio tags and text files right beside the list.
- **Details pane:** check type, size, dates and location for the selected item.
- **Image actions:** rotate pictures or set one as your desktop wallpaper straight from the command bar.
- **Responsive by design:** async directory listing, virtualized views, background shell icons and thumbnails, and bounded caches keep large folders usable.

**File operations**

- **Create anything common:** new folders, shortcuts, documents and images.
- **Rename inline:** press `F2` on the selected item.
- **Delete safely:** `Delete` sends items to the Recycle Bin through the native Windows dialog; `Shift+Delete` is permanent and warns first.
- **Cut, copy, paste and Properties:** standard clipboard actions plus the Properties dialog.
- **Real shell menus:** the context menu comes from the actual Windows shell, so the verbs you expect are there.
- **Multi-select:** click, drag a selection box, or use the keyboard.

**Windows integration**

- **Reversible Explorer integration:** optionally add "Open in LightExplorer" to folder menus, make it your default file manager, or show its taskbar button. Every switch is an HKCU-only on/off toggle, and uninstalling restores the Windows Explorer defaults.
- **Native file picker for other apps:** `--pick-folder` and `--pick-files` open a windowless picker and return the chosen path.
- **Command-line control:** `--path`, `--navigate`, `--explorer-on` and `--explorer-off`, with optional `--silent`.
- **Windows 11 look:** Mica Alt backdrop, rounded custom chrome, tab strip, Fluent icons and the system font in light or dark theme, scaled per-monitor with PerMonitorV2 DPI.

**Portable & private**

- **No network in normal use:** no telemetry, and settings live in `%LOCALAPPDATA%\LightExplorer\settings.ini`.
- **Updates only when you ask:** an explicit GitHub check, verified with SHA-256, per-user install, and restart when done.
- **Single executable:** one C++17 Win32 binary with no runtime to install.

## Screenshots

<p align="center"><img src="docs/screenshots/thispc.png" alt="This PC view with drives and storage usage" width="100%"></p>

<p align="center"><img src="docs/screenshots/pictures-preview.png" alt="Pictures folder with thumbnails and the preview pane open" width="100%"></p>

<p align="center"><img src="docs/screenshots/context-menu.png" alt="Native shell context menu on a document" width="100%"></p>

## Installation

Download the latest release from [GitHub Releases](https://github.com/LightSuite/LightExplorer/releases/latest).

| Asset | What it is |
|---|---|
| `LightExplorer-v<version>-win64-setup.exe` | Per-user install, no admin rights needed. Optional steps: desktop and Start Menu shortcuts, default file manager, replace the Explorer taskbar shortcut. Uninstall is reversible. |
| `LightExplorer-v<version>-win64.zip` | Portable build. Unzip and run. |

Settings are stored in `%LOCALAPPDATA%\LightExplorer\settings.ini`.

<details>
<summary>What the installer changes</summary>

The installer runs per-user as the current user. Explorer integration keys are written under `HKCU` only, and uninstalling restores the Windows Explorer defaults when LightExplorer owned them. Your settings file is not deleted.

</details>

## Usage

| To… | Do this |
|---|---|
| Open a folder | Run `LightExplorer.exe --path <folder>` |
| Navigate an open window | Run `LightExplorer.exe --navigate <folder>` |
| Focus the address bar | Press `Ctrl+L` |
| Rename the selected item | Press `F2` |
| Delete to the Recycle Bin | Press `Delete` |
| Delete permanently | Press `Shift+Delete` |
| Search the current folder | Type a query, then press `Enter` or click the magnifier |
| Clear the search | Press `Esc` |
| Turn Explorer integration on or off | Use the **More** menu, or run `LightExplorer.exe --explorer-on` / `--explorer-off` with optional `--silent` |
| Pick a folder or files for another app | `LightExplorer.exe --pick-folder <out>` or `LightExplorer.exe --pick-files <out>` |
| Restore your last session | Just open LightExplorer; tabs, history, panes and view settings come back |
| Check for updates | Open Settings and run the explicit update check |
| Print the version | `LightExplorer.exe --version` |

## Building from source

Requires MinGW-w64 UCRT64 with `g++`, `windres` and `objdump` on `PATH`.

```powershell
cmd /c scripts\build.bat                 # tests + app + DEV + setup + render harness
build\LightExplorer-tests.exe            # core + FakePlatform tests
build\LightExplorerRender.exe --render build\qa\renders [screen|all]
build\LightExplorerRender.exe --flows  build\qa\flows   [flow|all]
powershell -ExecutionPolicy Bypass -File scripts\release-local.ps1
```

To build, install, verify and launch the current production version locally:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\release-local-run.ps1
```

This closes the running app, runs the local release build and tests, packages the artifacts, installs the production build (showing UAC when needed), verifies the installed executable's SHA-256, and leaves the installed app running.


<details>
<summary>Under the hood</summary>

- **Core:** `src/core/` pure C++17 model, helpers, settings, selection and integration over a `Platform` seam with no Win32 UI.
- **Platform:** `src/platform/` Win32 enumeration, `IFileOperation`, clipboard, shell icons and thumbnails, WIC/GDI+, HKCU integration and worker threads.
- **UI:** `src/ui/` single-source layout (`explorer_layout.cpp`), state, actions and menus, paint, input and hit-testing, and the Win32 host; theme and metrics are centralized.
- **Testing:** `LightExplorer-tests.exe` (290 checks), 17 flow scenarios (504 checks), a real-file preview harness (`LightExplorerPreview.exe`) and windowless PNG renders.
- **DEV sandbox:** `LightExplorer-DEV.exe` / `--dev` uses isolated data, AUMID, mutex and window class, fails closed if elevated or misconfigured, and blocks shell and background side effects.

</details>

## Notes

- **Compatibility:** Windows 10 22H2 and Windows 11, x64. No runtime and no administrator rights are required to run.
- **Explorer integration is reversible:** all switches live under `HKCU` and can be turned off from the More menu or with `--explorer-off`. Uninstall restores the Explorer defaults.
- **Previews depend on the format:** most common image, PDF, Office and text formats are handled directly; some formats rely on installed Windows shell providers.
- **Updates are opt-in:** nothing is checked or downloaded until you start an update, and the downloaded installer is verified with SHA-256 first.
- **DEV sandbox:** `LightExplorer-DEV.exe` / `--dev` uses `%LOCALAPPDATA%\LightExplorer-DEV`, fails closed if elevated, and blocks wallpaper and shell integration changes.

## Contributing

Found a bug or have an idea? Open an issue on [LightExplorer issues](https://github.com/LightSuite/LightExplorer/issues).

## License

MIT License. Created by Daniel Khadour. See [LICENSE](LICENSE).

## Acknowledgements

Created and maintained by Daniel Khadour. Built on the native Windows shell APIs and Win32 tooling.
