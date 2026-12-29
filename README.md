# LightExplorer

Ultra-light native Win32 (C++17) file manager with Windows 11 File Explorer look and feel.
No Electron, no runtime, no installer dependencies: a single static executable built with
MinGW-w64 UCRT64.

> **0.1.7 highlights**: system-tinted Mica-style title/tab strip derived at runtime from the
> user's wallpaper and colorization, native Win11 context menu contour/palette
> (1 px hairline border, 6 px radius, accent chevrons, `Undo Delete Ctrl+Z`), resizable
> navigation pane with persisted width, Win11-style window (minimize/maximize/restore/close)
> and menu/submenu open animations, and a background `--navigate <path>` helper used by the
> demo recording. Earlier 0.1.3-0.1.6 details follow.
>
> **0.1.3 caption + real-fixture readiness**: Win11-sized DPI-scaled caption buttons
> (46x32 logical hit rects, ~10 px close/minimize/maximize glyphs, subtle min/max hover,
> `#C42B1C` close hover with white X + pressed states), serialized shell icon/thumbnail
> extraction so shortcut arrows never drop under concurrent first loads, audio album-art
> thumbnails and preview-pane art, native `--explorer-on` / `--explorer-off` CLI flags and
> `LightExplorer (ON)` / `LightExplorer (OFF)` Start Menu shortcuts, plus a reproducible
> `scripts\make-fixtures.py` generator and real DEV smoke validation across the fixture tree.
> Includes 0.1.2 polish: white `#FFFFFF` content area, subtle light-gray command/status bands,
> `#CCE8FF` active selection with border, rubber-band marquee across all views, real shell
> icons/folder previews with async LRU caches, aligned command-bar chevrons, fixed HKCU
> default-manager verb registration.

- **Native Win11 chrome**: custom tab strip + caption buttons, DWM Mica Alt backdrop
  (`DWMWA_SYSTEMBACKDROP_TYPE`), dark mode attribute, rounded corners, Segoe UI Variable
  (falls back to Segoe UI), Fluent Icons/MDL2 glyphs, PerMonitorV2 DPI, light/dark following
  the system theme (`WM_SETTINGCHANGE`); white content area, subtle chrome bands, Win11-style
  hover/selection states, and rubber-band marquee selection in every view.
- **Explorer workflow**: tabs with independent history and session restore, back/forward/up/
  refresh, breadcrumbs + editable address bar (Ctrl+L), command bar with contextual image
  actions, left navigation pane (pinned quick access, home, This PC + drives, Network,
  Recycle Bin), search box with incremental filtering, status bar with selection size.
- **All views**: Extra large / Large / Medium / Small icons, List, Details (sortable columns),
  Tiles, Content; virtualized painting (only visible cells are drawn) that stays smooth in
  10k+ item folders.
- **Sort & group**: Name, Date modified, Type, Size, More (Size, Date created), Ascending/
  Descending, Group by (None, Name, Date modified, Type, Size).
- **Panes**: Preview pane (images via async shell/WIC thumbnails, text files, fallback icon)
  and Details pane (metadata); Show submenu for hidden items and file name extensions.
- **Icons & previews**: real shell icons for `.lnk` shortcuts (target icon + arrow), `.exe`
  programs, folders, drives and archives, resolved asynchronously by path + mtime + size with
  a bounded LRU cache and vector fallback; shell thumbnails for images/audio album art and
  folder content previews (rounded corners, transparent background) in grid, tiles and
  content views; audio files with embedded art (MP3/M4A) also show art in the Preview pane.
- **Real file operations**: New > Folder / Shortcut / Text Document / Bitmap image
  (LightCompressor Archive is shown disabled unless a CLI contract is wired), inline rename
  (F2), delete to Recycle Bin with confirmation (`IFileOperation`, Shift+Delete = permanent
  with its own confirmation), cut/copy/paste with `CF_HDROP` + Preferred DropEffect,
  Open / Open with / Properties / Show in File Explorer, Set as background, Rotate left/right.
- **Fast & low footprint**: async directory enumeration, drives snapshot, path icons and
  thumbnails on worker threads with cancellation tokens and generation checks; paint only
  reads caches and queues background work; bounded icon/thumbnail caches; no network, no
  telemetry, no updater.
- **Reversible Explorer integration**: More (`...`) menu can add "Open in LightExplorer" to the
  folder context menu or make LightExplorer the default file manager (HKCU only, disabled in
  DEV); the default manager registers `Directory\shell\LightExplorer.Open` and
  `Drive\shell\LightExplorer.Open` verbs and selects them as the per-user defaults; the
  per-user setup registers the folder verb by default and the uninstaller restores Windows
  Explorer's defaults. Native CLI toggles `--explorer-on` / `--explorer-off` (optional
  `--silent`) run without opening the window (exit codes 0 ok/idempotent, 2 conflict/error,
  3 blocked in DEV) and are exposed as `LightExplorer (ON)` / `LightExplorer (OFF)` Start
  Menu shortcuts.

## Side-by-side demo

![Windows 11 File Explorer vs LightExplorer](docs/screenshots/demo.gif)

Real Windows 11 File Explorer (left) and LightExplorer (right) opening and navigating the same
synthetic, neutral 1,200-file folders on a mechanical HDD (`Music Library\All Tracks`,
`Torrent Downloads\Completed`, `Photo Archive\All Photos`, `Music Library`, `Documents`).
The fixture is generated locally (no personal files); the navigation pane and breadcrumb
prefix are masked in the capture to keep machine/user names private. Frames are captured per
window (`PrintWindow`), with navigation driven programmatically (no desktop recording, no
keyboard/mouse injection).

## Screenshots

All screenshots below are rendered by the windowless harness from a neutral in-memory
fixture (`build\LightExplorerRender.exe --render ...`); no real user files or personal data
are involved.

| This PC (drives) | Folder view (Large icons) |
|---|---|
| ![This PC](docs/screenshots/thispc.png) | ![Folder view](docs/screenshots/folder-large-icons.png) |

| View menu + Show submenu | Sort menu |
|---|---|
| ![View menu](docs/screenshots/view-menu.png) | ![Sort menu](docs/screenshots/sort-menu.png) |

| Pictures + Preview pane | New menu |
|---|---|
| ![Pictures preview](docs/screenshots/pictures-preview.png) | ![New menu](docs/screenshots/new-menu.png) |

| Details view + Details pane | Group by name (grid) |
|---|---|
| ![Details](docs/screenshots/details-pane.png) | ![Group by name](docs/screenshots/group-by-name.png) |

| Context menu | Delete confirmation |
|---|---|
| ![Context menu](docs/screenshots/context-menu.png) | ![Delete confirmation](docs/screenshots/delete-confirm.png) |

| Dark theme (folder) | Dark theme (Pictures + Preview) |
|---|---|
| ![Dark folder](docs/screenshots/folder-dark.png) | ![Dark preview](docs/screenshots/pictures-preview-dark.png) |

| 144 DPI (This PC) | Search filter |
|---|---|
| ![This PC 144 DPI](docs/screenshots/thispc-144dpi.png) | ![Search filter](docs/screenshots/search-filter.png) |

| Folder content previews (home) | Rubber-band marquee selection |
|---|---|
| ![Folder previews](docs/screenshots/folder-previews.png) | ![Marquee selection](docs/screenshots/marquee-selection.png) |

More captures live in `docs/screenshots/` (`tiles-view.png`, `more-menu.png`,
`show-submenu.png`).

## Keyboard shortcuts

| Keys | Action |
|---|---|
| `Ctrl+C` / `Ctrl+X` / `Ctrl+V` | Copy / cut / paste files (internal + `CF_HDROP` clipboard) |
| `Ctrl+A` | Select all |
| `F2` | Rename the selected item inline (first keystroke replaces the name) |
| `F5` | Refresh (keeps selection) |
| `Delete` / `Shift+Delete` | Recycle Bin / permanent delete, both confirmed in-app |
| `Enter` | Open selected folder/file (or confirm the active dialog) |
| `Alt+Left` / `Alt+Right` / `Alt+Up` | Back / forward / up |
| `Ctrl+L` | Edit the address bar (typing replaces the path) |
| `Ctrl+F` | Focus search (incremental filter; `Esc` clears) |
| `Ctrl+T` / `Ctrl+W` | New tab / close tab (last tab closes the window) |
| Arrows, `Home`, `End`, `PageUp`, `PageDown` | Move selection (`Shift` extends, grid-aware) |
| `Esc` | Close menu / cancel edit / clear search or notice |

## Build, tests, and harness

Requires MinGW-w64 UCRT64 (`g++`, `windres`, `objdump` on `PATH`).

```powershell
cmd /c scripts\build.bat            # tests + app + DEV copy + setup + render harness
cmd /c scripts\build.bat skip-tests # compile only (fast iteration)

build\LightExplorer-tests.exe       # pure core + FakePlatform tests -> TEST_OK 200 checks

build\LightExplorerRender.exe --render build\qa\renders [screen|all]
build\LightExplorerRender.exe --flows  build\qa\flows   [flow|all]

python scripts\make-fixtures.py [--out <dir>]   # reproducible dev fixture tree
powershell -ExecutionPolicy Bypass -File scripts\release-local.ps1
```

- `--render <dir>` renders the six primary screens at light-96; pass a screen name
  (`thispc`, `folder`, `view_menu`, `sort_menu`, `pictures_preview`, `new_menu`, `details`,
  `details_group`, `group_grid`, `context`, `delete_confirm`, `more_menu`, `show_sub`,
  `tiles`, `list`, `content`, `medium`, `small`, `xl`, `search`, `rename`, `home`,
  `marquee`, `caption_hover`) for one capture, or `all` for the light/dark x 96/144 matrix.
  Prints `RENDER_OK`, `RENDER_DONE`.
- `--flows <dir>` runs the windowless flows (`nav`, `menus`, `tabs`, `selection`, `marquee`,
  `icons`, `theme`, `fileops`, `context`; default all) against FakePlatform and prints
  `ASSERT <flow>.<check> PASS|FAIL` and `FLOWS_DONE flows=9 checks=187 failures=0`.
- `python scripts\make-fixtures.py` writes a neutral reproducible fixture tree to
  `build\qa\fixtures` (default `--out`): 01 shortcuts (.lnk/.url), 02 photos, 03 music,
  04 documents, 05 mixed (hidden/read-only/unicode/long names), 06 deep nesting, 07 300-item
  folder, 08 empty, 09 hidden, 10 folder-previews. Optional deps: Pillow (PNG/BMP fallback
  without it), ffmpeg (WAV stored under audio names without it), python-docx/openpyxl/
  python-pptx (minimal zip fallbacks without them). Dev-only; never packaged into the zip.
- `scripts\release-local.ps1` builds/tests once and packages
  `dist\LightExplorer-v<version>-win64.zip`, `-win64-setup.exe` and their `.sha256` files.
  Installation/relaunch is handled by the parent delivery flow.

## Run and DEV sandbox

```powershell
build\LightExplorer-DEV.exe --dev [C:\some\folder]
build\LightExplorer.exe --path C:\some\folder
build\LightExplorer.exe --explorer-on [--silent]   # default file manager + verbs (HKCU only)
build\LightExplorer.exe --explorer-off [--silent]  # restore Windows Explorer defaults, remove verbs
```

- Settings and the last session (tabs, active tab, view/sort/group, panes, window placement,
  pinned quick-access folders) live in `%LOCALAPPDATA%\LightExplorer\settings.ini`
  (`settings.ini` written atomically through a temp file + `MoveFileExW`).
- DEV is selected by an executable name ending in `-DEV` or `--dev`, before data/AUMID/mutex
  setup. It uses `LightExplorer-DEV` data folder, AUMID, mutex, window class and title, aborts
  fail-closed when elevated, when the isolated data path cannot be proven, or when its mutex
  cannot be created. DEV blocks global side effects inside the platform layer: desktop
  background changes and shell integration changes are rejected; the More menu items are
  disabled. Normal file operations remain available because they are the product itself.
- Delete always asks first (Recycle Bin by default, `IFileOperation` with `FOF_ALLOWUNDO`).
  Permanent delete never uses the Recycle Bin and has its own confirmation text.

## Explorer integration and setup

`LightExplorerSetup.exe` is a per-user installer (no admin rights, `asInvoker`):

- Copies the embedded `LightExplorer.exe` to `%LOCALAPPDATA%\Programs\LightExplorer`.
- Creates Start Menu shortcuts `LightExplorer`, **`LightExplorer (ON)`** (runs
  `--explorer-on`) and **`LightExplorer (OFF)`** (runs `--explorer-off`), a Desktop
  `LightExplorer` shortcut, an HKCU uninstall entry, and the `Open in LightExplorer`
  folder/background/drive context-menu verbs in HKCU.
- `--uninstall` removes the files, all Start Menu/Desktop shortcuts (including ON/OFF),
  verbs and uninstall entry, restores the Directory/Drive shell defaults when LightExplorer
  was set as default manager, and keeps the user's settings.
- Optional flags: `--dir <path>`, `--no-shortcuts`, `--no-launch`, `--no-shell`, `--silent`.

How to toggle: run the `LightExplorer (ON)` Start Menu shortcut (or
`LightExplorer.exe --explorer-on`) to register the verbs and make LightExplorer the default
file manager; run `LightExplorer (OFF)` (or `--explorer-off`) to restore Windows Explorer
defaults and remove the LightExplorer shell verbs. Both are idempotent, HKCU-only, need no
admin rights, exit without opening the main window (0 ok/idempotent, 2 conflict/error, 3 DEV
blocked) and show a console line or brief message box (suppressed by `--silent`). The same
integration can be toggled at runtime from the More (`...`) menu (DEV-disabled). The setup
binary is compiled and packaged in this pass; its install/uninstall runtime is reserved for
the parent delivery flow.

## Architecture

| Area | Files | Notes |
|---|---|---|
| Pure core | `src/core/model.*`, `src/core/platform.*`, `src/core/explorer_integration.h` | Types, natural sort, filter, grouping, formatting, path helpers, settings INI, selection math, icon/thumb cache keys, audio detection, DEV identity validation; `Platform`/`IconProvider` seams + Explorer CLI/integration + Start Menu shortcut specs |
| Platform | `src/platform/win32_platform.*`, `shell_icons.*`, `shell_image.*` | `FindFirstFileExW` enumeration, drives, `IFileOperation` ops, clipboard, shell verbs, shell/WIC thumbnails + folder previews, GDI+ rotation, worker threads, registry integration, HKCU-only, serialized shell calls for async path-based icons + extension image-list icons |
| Shell UI | `src/ui/theme.*`, `fonts.h`, `icons.*`, `text.*`, `gfx.*`, `metrics.h` | Win11 tokens, DWM attributes, font roles, vector icon fallback, DirectWrite-over-Canvas, shared logical geometry |
| Explorer app | `src/ui/explorer_app.h`, `explorer_app.cpp`, `explorer_layout.cpp`, `explorer_input.cpp`, `explorer_paint.cpp` | Headless state, layout, paint, hit-test and input handlers; driven by both the Win32 host and the harness |
| Win32 host | `src/ui/main_window.*`, `src/main.cpp` | Custom frame (`WM_NCCALCSIZE`/`WM_NCHITTEST`), DPI, DWM, message routing, single instance, DEV fail-closed startup |
| Tests/harness | `src/tests/test_main.cpp`, `render_main.cpp`, `fake_platform.*` | 200 pure checks, 187 flow checks (9 flows), windowless PNG renders with neutral fixture; `scripts\make-fixtures.py` for real-file DEV smoke tree |
| Setup | `src/setup/setup.cpp`, `resources/LightExplorerSetup.rc` | Per-user install/uninstall, embeds the app as RCDATA 501 |

Settings: `%LOCALAPPDATA%\LightExplorer\settings.ini` (DEV: `LightExplorer-DEV`). No secrets,
no network, no telemetry. See `AGENTS.md` for invariants and hot paths, `SECURITY.md` for the
security posture, `docs/qa-coverage.md` for what is verified, and `docs/pending.md` for known
gaps.
