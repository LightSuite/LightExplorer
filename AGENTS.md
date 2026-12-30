# LightExplorer — Repo Agent Rules

Extends global (`~/.config/opencode/AGENTS.md`) and workspace (`windows_tools/AGENTS.md`).
Read `docs/agents/memory.md` first and update it at task close.

## UI look (mandatory)

**UI look**: read `windows_tools/UI-STANDARD.md` before any UI edit; it overrides older style wording.
**Contours/shadow rule (hard, all in-window surfaces):** never use the old symmetric 3-step halo
(`menu_shadow_far/outer/inner`) on menus, flyouts, dialogs or panels — zoomed Win11 comparisons
show it as a hard gray band/double outline on the left/right edges. Every popup/dialog uses the
diffuse downward shadow language: 0–1 px lateral spread, soft falloff below (menus: modern/classic
layer arrays in `draw_menu_content`; dialogs: `draw_diffuse_panel_shadow` in `explorer_paint.cpp`).
Keep a single helper/token source; when adding any new overlay, reuse it and inspect a 400% zoom
render/capture of the left and bottom edges, not only the 1x screenshot.
Known visual gaps (confirmed in code; fix only when that view is in scope):
- Command bar glyphs are monochrome Segoe Fluent Icons where the capture shows two-tone system
  icons (View/Preview/Extract use the closest Fluent glyphs to the newer SVG icon set).
- Settings overlay still uses the legacy 16 px header + 12 px body roles instead of the full
  App ramp subtitle/title scale (out of the Lote 1 scope).
- Details header select-all checkbox/first-column shift assumes Name stays the leftmost column.
- Context menu (curated classic popup) reads a few px shorter/squashed than real Win11 and its
  hover fill is more rounded (our radius vs tighter Win11 corner); compare
  `docs/ui-ref/explorer-context-menu-win11.png` vs `docs/ui-ref/lightexplorer-context-menu.png`
  (Daniel feedback 2026-12-29). Note UI-STANDARD still lists classic context rows 24/12px —
  reconcile with the real capture before changing menu metrics.

## UI layout & columns contract (mandatory)

Follow the workspace contract in `windows_tools/AGENTS.md` ("UI layout & columns contract")
verbatim for this repo. Summary of non-negotiables:
- Pure single-source layout in `explorer_layout.cpp` (`layout_columns`/relayout) returns every
  header/cell/divider/scrollbar rect; paint, hit-test, menus and tests only read them (no extra
  offsets/widths, metrics from `metrics.h`, DPI-scaled).
- One ordered persisted list `{id, width_logical, visible}` used by id (never index) for header,
  rows, sort, resize, reorder and visibility; `Name` always present; order/widths/visibility survive
  refresh/view/DPI/window resize and restart (validated on load).
- **No auto-fill**: last column keeps its own width; empty space to its right is allowed; if
  columns overflow use horizontal scroll with header+rows moving together. Never assert/align
  `last_column.right == pane.right`. Dragging a divider changes only the left column (min clamp);
  window/splitter resize never changes stored widths. `Size Column to Fit` = widest header/cell text
  + margins; `Size All Columns to Fit` fits all visible columns including the last; `Default (fit
  all columns)` resets order/visibility + fits all.
- Classic file context menus: items/actions come from real shell `IContextMenu`, custom-drawn only
  with classic metrics (24px rows, ~36px text start, subtle 1px dividers); no "Show more options"
  wrapper; no hardcoded third-party verbs. Native-first elsewhere: `IFileOperation`,
  `IProgressDialog`, `IFileOpenDialog`/`IFileSaveDialog`, `TaskDialogIndirect`,
  `IShellItemImageFactory`, Segoe Fluent Icons (+ MDL2 fallback), system font.
- Before claiming done: extend `render_main.cpp` tests for move/resize/autofit columns at
  100/150/200% DPI (header/cell same x/width, persistence, fit-all includes last, stable after
  relayout/restart, no clipping); report failures/could-not-run and show actual test output.

## Purpose and architecture

- Native Win32 C++17 file manager with Windows 11 File Explorer look & feel (Mica Alt
  backdrop, rounded custom chrome, Segoe UI Variable, tabs, nav/command bars, all views,
  menus, preview/details panes, real file operations, HKCU-only Explorer integration).
- `src/core/`: pure model and helpers (`model.*`: entries/drives/tabs/settings, sorting,
  grouping, filtering, formatting, path helpers, icon/thumb cache keys, audio detection, INI,
  selection math, DEV validation), `explorer_integration.h` + `platform.cpp` (Explorer CLI
  flags, integration result/exit codes, Start Menu shortcut specs) and the UI-free seams
  (`platform.h`: `Platform`, `IconProvider`). No Win32 UI; tested by `src/tests/test_main.cpp`.
- `src/platform/`: real `Platform` (`win32_platform.*`: settings, enumeration, drives, file
  operations, clipboard, shell launch, async enum/drives/thumbnail workers, shell/WIC
  thumbnails + folder previews, GDI+ rotation, HKCU shell integration), `shell_image.*`
  (serialized IShellItemImageFactory / SHGetFileInfoW / system image list -> premultiplied
  BGRA; shared mutex because concurrent first shell calls drop shortcut overlays/fail) and
  real `IconProvider` (`shell_icons.*`: cache-only paint lookup + async worker resolution for
  extension-keyed system image list icons and path|mtime|size LRU shell icons; `.lnk`/`.url`
  use `SHGFI_LINKOVERLAY`; vector fallback draws while pending).
- `src/ui/`: `theme.*`, `fonts.h`, `icons.*`, `text.*`, `gfx.*`, `metrics.h` plus
  `explorer_app.h` / `explorer_app.cpp` (state, actions, menus, thumbnails) /
  `explorer_layout.cpp` (single-source geometry + visuals) / `explorer_input.cpp`
  (hit-test, mouse/keyboard/char) / `explorer_paint.cpp` (all painting), and the Win32 host
  `main_window.*` + `src/main.cpp`.
- `src/tests/`: `test_main.cpp` (core + FakePlatform), `render_main.cpp` (windowless render
  and flow harness), `fake_platform.*` (neutral in-memory fixture; vector fallback icons).
- `src/setup/`: per-user installer/uninstaller embedding `LightExplorer.exe` as RCDATA 501.

## Build, tests, and harness

- Fast iteration: `scripts\build.bat skip-tests` (compile only; app + DEV copy + setup).
- Full gate: `cmd /c scripts\build.bat` -> `TEST_OK 241 checks`, builds
  `LightExplorer.exe`, `LightExplorer-DEV.exe`, `LightExplorerSetup.exe`,
  `LightExplorerRender.exe`, prints `BUILD_OK`. MinGW-w64 UCRT64 required.
- Harness: `build\LightExplorerRender.exe --render build\qa\renders [screen|all]` (default
  light-96 primary screens; `all` = light/dark x 96/144 matrix; extras incl. `home`,
  `marquee`, `caption_hover`, `settings*`, `submenu`, `zip_actions`, `known_folder`,
  `details_columns`, `details_hover`, `details_drag`, `column_menu`, `columns_more`,
  `shell_context`, `caption_hover{_min,_max,_restore}`);
  `--flows build\qa\flows [flow|all]` (nav, menus, tabs, selection, marquee, icons, theme,
  fileops, context, delete, settings, lightlink, columns -> `ASSERT`,
  `FLOWS_DONE flows=13 checks=354`). No `--qa` flag.
- Real-file DEV fixtures: `python scripts\make-fixtures.py [--out <dir>]` (default
  `build\qa\fixtures`; dev-only, never packaged). Use it + `LightExplorer-DEV.exe --dev
  --path <folder>` for PrintWindow smoke of real icons/thumbnails/previews/toggles.
- Micro benchmark (DEV-only): `python scripts\bench_fixtures.py`
  (synthetic tree under `build\qa\bench\fixtures`), then
  `powershell -NoProfile -ExecutionPolicy Bypass -File scripts\bench.ps1 [-Focus]
  [-FixturesDir <HDD>:\LightExplorerBench\<tree>] [-Runs N]` -> `build\LightExplorerBench.exe`
  prints per-scenario p50/p95 + counters (items, first items/content ready, paints, icon/thumb
  requests, UI stalls, bytes) using the real platform workers; never user folders/settings.
  Optional process-level DEV open/close/reopen timing backs up/restores DEV settings and skips
  if another DEV window exists; HDD runs use a fresh safe `<HDD>:\LightExplorerBench\<tree>`.
- `scripts\release-local.ps1` builds/tests once and packages `dist\LightExplorer-v<ver>-win64.zip`,
  `-win64-setup.exe` and `.sha256`. Installing/relaunching is left to the parent delivery flow.
- Real-fixture preview harness (dev-only, never packaged): `python scripts\make-preview-fixtures.py`
  then `build\LightExplorerPreview.exe --fixtures build\qa\preview-fixtures --out build\qa\preview`
  decodes 57 real fixtures (incl. native Office OOXML and ZIP listing) through
  `platform::decode_preview_file`, asserts kind/dims/aspect/sample colours/Office+ZIP content/
  large sharpness/corrupt fallback, runs the `COST_PROBE` preview-off/on RAM+CPU check and
  renders preview-pane PNG captures under `build\qa\preview\` (matrix prints `PREVIEW_OK`).
  See `docs\qa-coverage.md` for results and documented limitations (Adobe shell providers/real
  INDD/legacy Office shell unverified; PSD/PSB ZIP/CMYK/16-bit fall back to thumbnail/shell;
  INDD preview is XMP/embedded-JPEG only; ZIP listing is central-directory only, no extraction).

## DEV sandbox and safety

- DEV is detected once in `WinMain` (`*-DEV.*` exe name or `--dev`) before data/AUMID/mutex
  setup. Identity (`LightExplorer-DEV`, AUMID `Light.LightExplorer.DEV`, class
  `LightExplorerDevWindow`, data `%LOCALAPPDATA%\LightExplorer-DEV`) comes from
  `core::app_identity(dev)`.
- DEV fails closed: aborts if elevated, if the data dir is not an absolute
  `...\LightExplorer-DEV` leaf under `%LOCALAPPDATA%`, or if the DEV mutex cannot be created.
  Never falls back to productive settings.
- DEV walls live in the platform layer (`is_dev()` checks, not only UI): desktop wallpaper
  changes (`set_as_background`) and shell integration changes (`set_shell_integration`) are
  rejected; More menu integration rows are disabled. Normal file operations stay available
  because they are the product itself. The harness uses `FakePlatform` and never touches real
  files, registry, clipboard or shell.
- Delete in production uses native `IFileOperation` UI (`delete_items`: owner window,
  Recycle Bin default `FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD`, Shift+Delete
  permanent with `FOF_WANTNUKEWARNING`, no `FOF_NOCONFIRMATION`); Windows shows its own single
  Win11 "Delete File/Folder/Multiple Items" dialog. There is NO in-app delete confirmation
  overlay/state in `ExplorerApp`: `request_delete` always calls `delete_items` once.
  `FakePlatform` keeps deterministic `cancel_next_delete` / `fail_delete` / `delete_calls`
  seams; operation failures go to `Platform::show_error_dialog` (Win32 `TaskDialogIndirect`,
  Fake logs `error_dialog:`).
- Shell integration is HKCU-only and reversible: folder/background/drive verb keys and
  `LightExplorer.Open` for the default manager; uninstall restores `none` defaults when
  LightExplorer owned them, and never deletes user settings. Setup is per-user `asInvoker`.
- Explicit user-requested updater only (GitHub Releases: `releases/latest`, setup/zip + `.sha256`
  to `%TEMP%\LightExplorer-update`, BCrypt SHA-256, silent per-user setup `--wait-pid ...
  --relaunch`); no telemetry/background checks, and all network/download/install actions are
  blocked in DEV. LightLink (`explorer` key) state publishing and `show_window` command polling
  are no-ops in DEV and cleared on shutdown. Never write another app's config.

## Invariants

- Geometry single source: `ExplorerApp::relayout()` fills `Layout` (physical pixels from logical
  `S()` / `metrics.h`); paint, `hit_test()` and `visuals_` read the same rects, including
  overlay menu rows. Selection/state changes that alter command-bar buttons call `relayout()`.
- Theme tokens live in `src/ui/theme.*`; views use tokens and `blend_color` only (raw RGB
  literals only in theme.cpp and vector icon artwork). Fonts come from `src/ui/fonts.h`.
- Every interactive element updates paint/hover, hit-test, mouse move/down/up/leave and
  keyboard focus in the same edit. Hover/press resets on menu close and navigation.
- Async work: enum, drives and thumbnail requests carry a generation/cancel token; stale
  results are ignored and pending thumbnails are cancelled on navigation/DPI change/shutdown
  (queued shell thumbnail calls check cancellation after acquiring the serialized shell slot).
  Enumeration streams progressive partial batches (`EnumResult::partial`, first 12 then 64
  entries or 50 ms) arranged once per paint; `entries_dirty` coalesces queued batches into a
  single rebuild. Worker threads capture only `shared_ptr` state/values, never the window or
  platform `this`. Paint never blocks on disk/network/shell: path and extension icons plus
  thumbnails resolve on workers (LRU caches keyed by path + mtime + px / ext + px), and the
  vector fallback draws while requests are pending. Async completions use `invalidate_async`
  (host coalesces into ~15 ms leading-edge frames) instead of repainting per item.
- Marquee: `marquee_rect()` and `update_marquee_selection()` are the single source for paint
  and hit consistency; the Win32 host captures/releases the mouse around it and cancels on
  `WM_CAPTURECHANGED`; navigation resets it in `load_tab()`. Left-drag selects; right-button
  hold/drag on empty content selects the same way and right release opens the context menu
  for the current selection (item menu if any, background if none); Esc cancels without menu.
- Settings/updates: one adaptive primary button + progress bar + Cancel during download; fake
  updates stay pending in `FakePlatform` so each state is deterministic; DEV blocks requests,
  downloads, installs and LightLink writes in both UI and platform layers.
- Integration: default file manager uses HKCU `Directory\shell\LightExplorer.Open` and
  `Drive\shell\LightExplorer.Open` verbs selected as the `Directory\shell`/`Drive\shell`
  defaults; uninstall restores `none` when LightExplorer owned them (DEV rejects changes).
  CLI `--explorer-on` / `--explorer-off` (optional `--silent`) run without a window via
  `core::run_explorer_integration` (0 ok/idempotent, 2 conflict/error, 3 DEV blocked) and
  setup creates Start Menu `LightExplorer (ON)` / `LightExplorer (OFF)` shortcuts from the
  shared `core::explorer_start_menu_shortcuts` specs (same list drives uninstall cleanup).
- Caption buttons: 46x32 logical hit/fill rects flush to window top/right edges (y=0..32,
  close rightmost at client_w, max at -2w, min at -3w), full-rect hover/pressed fills reaching
  top/right (no inset pill), close `#C42B1C` / pressed `#AA2216` with white X clipped only by
  the outer top-right rounded window corner (`kWindowCornerRadius=8`, square when maximized),
  neutral min/max hover/pressed tokens, ~10 px dark-neutral/white glyphs optically centered on
  the 32 px band (restore pair = two overlapping squares); pressed caption uses mouse capture
  and activates on release over the same button.
- Version: single source `src\app_version.h`; keep `resources\app.manifest` and
  `src\setup\setup.manifest` synchronized (`X.Y.Z.0`).
- Docs: one line per task in `docs/agents/memory.md`; reusable lessons only in
  `docs/playbook.md`; update `docs/qa-coverage.md` only when checks/controls change.

## Hot paths

| Flow | Symbols | Files | Harness |
|---|---|---|---|
| Window layout / hit test | `ExplorerApp::relayout`, `layout_visuals`, `hit_test` | `explorer_layout.cpp`, `explorer_input.cpp` | `--flows selection` |
| Paint chrome / views / overlays | `paint`, `paint_tab_strip`, `paint_nav_row`, `paint_command_bar`, `paint_content`, `paint_pane`, `paint_menus`, `paint_dialog` | `explorer_paint.cpp`, `icons.cpp` | `--render` screens |
| Navigation / tabs / history | `navigate`, `go_back`, `go_forward`, `go_up`, `new_tab`, `close_tab`, `activate_tab` | `explorer_app.cpp` | `--flows nav`, `--flows tabs` |
| Menus (View/Sort/New/More/context) | `open_anchored_menu`, `open_submenu`, `build_menu_items`, `execute_command`, `menu_choose` | `explorer_app.cpp`, `explorer_input.cpp` | `--render view_menu ...`, `--flows menus` |
| Selection / sorting / grouping / search | `select_arrangement_item`, `move_selection`, `rebuild_items`, `core::arrange_entries`, `update_marquee_selection` | `explorer_app.cpp`, `explorer_input.cpp`, `core/model.cpp` | `--flows selection`, `--flows marquee`, `test_main` |
| Icons / thumbnails / theme | `ShellIconProvider`, `shell_image::*`, `decode_thumbnail`, `thumb_for`, `load_theme` | `platform/shell_icons.cpp`, `platform/shell_image.cpp`, `platform/win32_platform.cpp`, `ui/theme.*` | `--flows icons`, `--flows theme`, `test_main`, `--render` screens |
| File operations | `cmd_new_*`, `begin_rename`, `commit_rename`, `request_delete`, `perform_delete`, `copy_selection`, `paste_clipboard`, `unique_copy_name` | `explorer_app.cpp`, `core/model.cpp`, `platform/win32_platform.cpp` | `--flows fileops`, `--flows context`, `--flows delete` |
| DEV identity / walls | `app_identity`, `dev_data_dir_is_isolated`, `Win32Platform::set_as_background`, `set_shell_integration` | `core/model.*`, `platform/win32_platform.cpp`, `main.cpp` | `test_main` |
| Settings / session | `settings_serialize/parse`, `load_settings`, `save_settings`, `current_settings` | `core/model.*`, `platform/win32_platform.cpp` | `test_main`, `--flows tabs` |
| Explorer CLI / ON-OFF shortcuts | `parse_explorer_cli_flag`, `run_explorer_integration`, `explorer_start_menu_shortcuts` | `core/explorer_integration.h`, `core/platform.cpp`, `main.cpp`, `setup/setup.cpp` | `test_main` (FakePlatform; never real HKCU) |
| Settings / updater / LightLink | `open_settings`, `settings_update_action`, `on_update_*`, `lightlink_tick`, `update_check_latest`, `update_download_verified`, `update_launch_installer` | `ui/explorer_app.cpp`, `ui/explorer_input.cpp`, `ui/explorer_paint.cpp`, `ui/explorer_layout.cpp`, `core/update.*`, `platform/update.*`, `platform/lightlink.*`, `platform/win32_platform.cpp`, `setup/setup.cpp` | `--flows settings`, `--flows lightlink`, `--render settings*`, `test_main` |
| Classic shell context menu | `cmd_show_more_options`, `Win32Platform::show_classic_context_menu`, `handle_menu_message` | `ui/explorer_app.cpp`, `platform/win32_platform.cpp`, `ui/main_window.cpp` | `--flows context` (FakePlatform seam; real popup manual/DEV-blocked) |
