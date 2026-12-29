# LightExplorer 0.1.0 — Implementation Plan

Living checklist. Work top to bottom; read this file before each chunk and tick items as they
complete. Add newly discovered items here before doing them.

## 1. Scaffold and conventions
- [x] Create repo docs: `AGENTS.md`, `README.md`, `SECURITY.md`, `docs/agents/memory.md`, `docs/playbook.md`, `docs/qa-coverage.md`, `docs/pending.md`, `.gitignore`.
- [x] Create `src/app_version.h` (0.1.0), `resources/app.manifest`, `resources/LightExplorer.rc`, `.ico`, `scripts/no-default-manifest.specs`, `scripts/make-icon.ps1`, `scripts/build.ps1`, `scripts/build.bat`, `scripts/release-local.ps1`.

## 2. Pure core (`src/core`)
- [x] `core/model.h/.cpp`: entry/drive/tab/settings types, view/sort/group enums, labels.
- [x] Pure helpers: natural sort, folders-first ordering, filter, grouping, size/date/type formatting, breadcrumbs, parent/join/display-name helpers, unique child name, settings INI serialize/parse, dev data dir validation, selection range math.
- [x] `core/platform.h`: `Platform`/`IconProvider` seams + async request tokens/results.

## 3. Platform layer (`src/platform`)
- [x] `win32_platform.*`: DEV identity, known folders, settings load/save (atomic), directory enumeration (`FindFirstFileExW`), drives (`GetLogicalDrives`/`GetDriveTypeW`/`GetDiskFreeSpaceExW`), file ops (new folder/text/bmp/shortcut, rename, recycle/permanent delete, copy/move paste via `IFileOperation`), clipboard `CF_HDROP` + Preferred DropEffect, shell open/properties/open-with/show-in-explorer, GDI+ image rotation, WIC thumbnails, async enum/drives/thumb workers with cancellation, HKCU shell integration + DEV walls.
- [x] `shell_icons.*`: shell icon cache (`SHGetFileInfoW` + `SHGetImageList` -> premultiplied BGRA, extension-keyed, bounded cache).
- [x] LightCompressor Archive entry is shown disabled (no CLI contract wired).

## 4. UI foundation (`src/ui`)
- [x] `theme.h/.cpp`: Win11 Explorer light/dark tokens, system theme + accent, DWM dark/backdrop/corners.
- [x] `text.h/.cpp`, `gfx.h/.cpp` copied from LightSuite (DirectWrite over Canvas).
- [x] `fonts.h`: centralized font roles (Segoe UI Variable fallback, Fluent Icons/MDL2).
- [x] `icons.h/.cpp`, `metrics.h`: glyph codepoints, vector icon fallback, shared logical geometry.

## 5. Explorer state, layout and paint (`src/ui/explorer_app.*`)
- [x] Geometry single source: tab strip, caption buttons, nav row, command bar, nav pane, content layer, status bar, pane split, menu rects, dialog rects.
- [x] Paint chrome: tab strip + tabs + `+`, caption buttons, nav buttons, breadcrumbs, search box, command bar (+ contextual image actions, Preview toggle), nav pane (pinned quick access, home, This PC + drives, Network, Recycle Bin), status bar.
- [x] Paint content: This PC drive cards, grid views (XL/Large/Medium/Small), List, Details with headers, Tiles, Content; selection, hover, group headers, thin scrollbar; virtualized visible range.
- [x] Paint overlays: dropdown menus (View, Sort, New, More, context, submenus), inline rename edit, address edit, confirm dialog, status notice.
- [x] Hit-testing for every interactive rect from shared geometry; mouse down/up/move/wheel, double-click, hover.

## 6. Behavior
- [x] Tabs: new/close/switch, independent path/history/view/search/scroll; session save/restore.
- [x] Navigation: back/forward/up/refresh, breadcrumb clicks, address edit (Ctrl+L, replace-on-type), double-click/Enter, async enumeration with cancel; drive navigation (drives in letter order).
- [x] Search: focus (Ctrl+F), incremental current-folder filter, Esc clear, placeholder `Search <name>`.
- [x] View/Sort/Group/Show toggles + commands (radios/checks, submenus, More sort); Details header click sort.
- [x] Selection: click, Ctrl, Shift range, Ctrl+A, arrows/Home/End/PageUp/PageDown; status count/size; show hidden/extensions.
- [x] Keyboard shortcuts: Ctrl+C/X/V/A, F2, F5, Delete, Enter, Alt+Left/Right/Up, Ctrl+L, Ctrl+F, Ctrl+T/W, Escape.
- [x] File ops through Platform seam: new folder, new text doc, new bitmap, shortcut, rename inline, delete to Recycle Bin with confirm, copy/cut/paste, open, open with, properties, show in Explorer, set as background (blocked in DEV), rotate image left/right (GDI+), LightCompressor archive (disabled when CLI absent).
- [x] Preview pane (image via async WIC thumbs, text preview, fallback icon/basic info) and Details pane.
- [x] Icons for files/folders via provider cache; thumbnail cache keyed by path+size.
- [x] Drives enumeration off the UI thread (`request_drives`), so This PC/nav never blocks on slow/removable drives.
- [x] More menu shell integration: "Add 'Open in LightExplorer' to folder context menu" and "Use LightExplorer as default file manager" (HKCU only, DEV-walled, reversible from setup/uninstall).

## 7. Win32 host (`src/ui/main_window.*`, `src/main.cpp`)
- [x] Custom-frame window: per-monitor DPI, WM_NCCALCSIZE/NCHITTEST resize+caption, DWM Mica + rounded + dark, min/max/close hover, theme change (`WM_SETTINGCHANGE`), keyboard/mouse/wheel/char routing, async dispatcher via PostMessage with shared channel, single-instance/DEV identity, `--path`, settings save/restore.
- [x] DEV smoke: `LightExplorer-DEV.exe --version` exit 0; DEV `C:\Windows` launch visible with title `LightExplorer DEV`, PrintWindow capture shows 96 items, `WM_CLOSE` exit 0 and DEV settings written.

## 8. Tests and windowless harness (`src/tests`)
- [x] `test_main.cpp`: pure core tests + FakePlatform ops -> `TEST_OK 144 checks`.
- [x] `render_main.cpp`: neutral in-memory fixture, vector fallback icons + procedural photos; `--render <dir> [screen|all]` PNGs (`RENDER_OK`, `RENDER_DONE`); `--flows <dir> [flow|all]` real handlers -> `FLOWS_DONE flows=6 checks=128 failures=0`.

## 9. Packaging and docs
- [x] `src/setup/setup.cpp` + `resources/LightExplorerSetup.rc`: per-user install/uninstall, shortcuts, folder context verb, uninstall registry entry, `--dir/--no-shortcuts/--no-shell/--no-launch/--silent`.
- [x] `scripts/release-local.ps1`: build + tests + portable zip + setup + sha256 (no install/relaunch; parent reserves delivery).
- [x] QA: full build (`TEST_OK 144 checks`, flows 128/128), lean light-96 renders + full matrix (24 images) + extra views inspected; fixed command-bar Y overlap, drive order, Details Type column width; curated 17 PNGs copied to `docs/screenshots/`; README links; `qa-coverage.md`, `memory.md`, `playbook.md`, `pending.md`, `AGENTS.md` finalized.

## Verification
- [x] `scripts\build.bat` -> `TEST_OK 144 checks`, `BUILD_OK` (zero warnings at final code build).
- [x] `build\LightExplorerRender.exe --render build\qa\renders` (6 primary images) and `--flows build\qa\flows` (`FLOWS_DONE flows=6 checks=128 failures=0`).
- [x] `scripts\release-local.ps1` once at close: packaged `dist\LightExplorer-v0.1.0-win64.zip` (1.22 MB, sha256 `460856a2…1130`), `dist\LightExplorer-v0.1.0-win64-setup.exe` (2.67 MB, sha256 `527b3e4b…fb65`) + `.sha256` sidecars; installation/delivery left to the parent.

## 10. Fidelity pass (v0.1.1, references `expref/02..36` + `EXPLORER_UI_SPEC.md`)
- [x] Theme: measured reference light palette (title gradient, `#CDD0D3` nav row, `#D9D9D9` content, `#B5C5D2` selections, gray inactive, `#25689C` accent, menu `#D6D6D6`/`#CCCCCE`) + coherent dark equivalents; new tokens for fields, command bar, menu chrome, drive bar, group header.
- [x] Fonts: reference roles (tab 12, nav 14, breadcrumb 14, command 13, item 13, menu 13, group 15 Display, drive title 13, sub 12).
- [x] Icons: vector view/show/new/more icons, command bar (New circle-plus, Sort arrows, View, More dots, Preview split, contextual set-background/rotate/extract), colored quick-access nav icons, PC monitor, dark drive box + Windows badge, folder/zip/pdf/md/excel/word/ppt/access/exe/txt fallback art.
- [x] Layout: 240 px tab slots merging into nav row, 48 h nav row with 48 px button pitch, address left 201 with leading PC icon + chevron rhythm, search max 334 with right magnifier/clear, command bar 47 h / 36 px buttons with contextual replacement, preview pane 275, nav pane 222 (32 px rows + divider), This PC cards 250x52, Tiles cells 250x52, status right view toggles.
- [x] Menu engine: mark/icon/text columns, bold defaults, 32 px rows (28 context), inset hover, separators (full/inset), 2 px submenu overlap, panel border/shadow/colors, per-menu `MenuStyle`.
- [x] Menu content: View (icons + radio), Show (Navigation pane, Compact view, Item check boxes, File name extensions, Hidden items), Sort (no icons, full separators, chevrons), Group by (8 rows, no marks), New (Folder, Shortcut, Access*, Bitmap, Word*, PowerPoint*, Excel*, Compressed folder, Text, LightCompressor Archive*; * disabled rows), More (Compress to ZIP, Add to favorites, Copy path, Select all/none/invert, Properties, Options submenu with Refresh/Explorer/integration).
- [x] Behavior: functional Navigation pane / Compact view / Item check boxes toggles, zip folder, Compress to ZIP + Extract all (tar.exe + fake seam), Add to favorites, Copy path (text clipboard), Select none/invert, Options, context ordering/bold per type, selection single/multi/inactive/none on address/search focus.
- [x] Preview pane states: centered "Select a file to preview." / "No preview available.", centered image without caption, text preview retained; This PC steel-blue group header + card focus/selection.
- [x] Version bump 0.1.1 (header + both manifests); tests 156, flows 145 checks; new fake op checks.
- [x] QA: full build, tests, flows, light-96 primary + `all` matrix (24) + extras rendered; inspected light-96 captures and refreshed `docs/screenshots/` + docs. Partial: dark/144 rendered OK, inspected only earlier pass; Office New rows disabled; context menus curated subset (see `docs/pending.md`).
- [x] `release-local.ps1` once -> `dist\LightExplorer-v0.1.1-win64.zip` (1.38 MB, sha256 `d7a3904c…58b8`), `dist\LightExplorer-v0.1.1-win64-setup.exe` (2.77 MB, sha256 `458058ae…aeae`) + `.sha256`; no install/commit/push (parent delivers).

## 11. Final readiness polish (v0.1.2)
- [x] Core: cache-key + path-icon helpers (`path_icon_cache_key`, `ext_icon_cache_key`, `thumb_cache_key`, `icon_path_based`), tests.
- [x] Platform `shell_image.*`: premultiplied HBITMAP/HICON conversion, `IShellItemImageFactory` icon/thumbnail (folder content previews, `SIIGBF_THUMBNAILONLY`/`ICONONLY`), `.lnk` link overlay, extension fallback.
- [x] Platform `shell_icons.cpp`: async path-based `IconProvider` worker + UI-thread completion, path|px|mtime LRU cache, dedup, fallback to vector icons; wire dispatch from `MainWindow`.
- [x] Platform `win32_platform.cpp`: shell thumbnails (files + folders) with WIC fallback; fix HKCU default-manager verb keys + setup uninstaller cleanup.
- [x] UI marquee selection: state, mouse capture, live selection across views, Ctrl/Shift additive, Esc cancel, alpha fill + 1px border, no marquee on item drag; harness flow `marquee`.
- [x] UI theme: white `#FFFFFF` light content, light-gray command/status bands, subtle nav/dividers, `#CCE8FF` active selection with border, gray inactive, dark equivalents; flow `theme`.
- [x] UI command bar: shared label+chevron gap/size metrics for New/Sort/View, vertical centering.
- [x] UI thumbnails: entry+mtime cache key, folder previews in grid/tiles/content, rounded thumbnail blit; fake folder preview + dedup; flow `icons`.
- [x] Harness/render docs screenshots (white bg, chevrons, icons, folder previews, marquee, dark), update README/pending/memory/qa/AGENTS.
- [x] Version 0.1.2 (app_version.h + both manifests + setup cleanup), full build `TEST_OK 184 checks` + `BUILD_OK`, flows `FLOWS_DONE flows=9 checks=184 failures=0`, lean renders 6 + extra + matrix 24 inspected (white bg/chevrons/icons/folder previews/marquee/dark), real DEV smoke with `.lnk`/`.exe`/image folders + PrintWindow (882 ms fixture, 160 ms Photos; clean close), no DEV process left; `release-local.ps1` once -> `dist\LightExplorer-v0.1.2-win64.zip` (1.48 MB, sha256 `c4bc8ba3f23be06970a8be289ca6d81d1182b902499c9f9195a98bad4c7c19b5`), `dist\LightExplorer-v0.1.2-win64-setup.exe` (2.81 MB, sha256 `015517c4b410325ce0e7738f3a34b10ab5ec13bce4acd6ce27e98723df1c02b0`) + `.sha256`; no install/commit/push (parent delivers).

## 12. Caption polish + real fixture validation (v0.1.3)
- [x] Caption buttons: 46x32 logical hit rects centered in 40 px title bar (close rightmost), Win11-sized glyphs (close X ~10-11 px at 1-1.2 px stroke, minimize ~10 px line, maximize ~10 px square at 1 px stroke, DPI-scaled), subtle min/max hover/pressed, `#C42B1C` close hover with white X + pressed variant, capture-safe press/release; harness checks + `caption_hover` render inspected (expref image absent; metrics matched to transcription).
- [x] Copy/adapt fixture generator into `scripts\make-fixtures.py` (argparse `--out` default `build\qa\fixtures`, no personal paths, documented in README; ran clean with Pillow/ffmpeg/zip fallbacks).
- [x] Real DEV smoke on parent fixture tree (`01-shortcuts` .. `10-folder-previews`) with PrintWindow captures: fixed concurrent shell-call race dropping shortcut arrows (serialized shell calls), added `.url` overlay, audio album-art thumbnails + preview; verified hidden toggle via real View>Show>Hidden click, marquee drag + Ctrl multi-select, 300-item folder virtualization (158 ms warm), all clean exit 0.
- [x] Native ON/OFF integration CLI + setup shortcuts: `--explorer-on/--explorer-off` (optional `--silent`; exit 0/2/3, DEV blocked, windowless), Start Menu `LightExplorer (ON)` / `LightExplorer (OFF)` + cleanup from shared specs; unit tests cover flags/idempotence/DEV/error/spec names+args (FakePlatform only, no real HKCU).
- [x] Version 0.1.3 (app_version.h + both manifests), docs/qa/memory/pending/plan + screenshots refreshed, full `build.bat` (`TEST_OK 200 checks`, `BUILD_OK`), flows `FLOWS_DONE flows=9 checks=187 failures=0`, lean renders 6 + extras + matrix 24, CLI smoke (DEV on/off exit 3, prod conflict exit 2), `release-local.ps1` once -> `dist\LightExplorer-v0.1.3-win64.zip` (1,561,038 B, sha256 `c5435bb1a8cd82a18bd356e1fcc9a49945dc4278e0c008d08dcf276335978d19`), `dist\LightExplorer-v0.1.3-win64-setup.exe` (3,150,502 B, sha256 `92d29d1d6bd60feee395442615c7a5aa2389e2fd39fd9038084991dfa97d70a1`) + `.sha256`; no commit/push/tag/install (parent delivers).
