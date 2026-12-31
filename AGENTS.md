# LightExplorer — Repo Agent Rules

Extends global + workspace (`windows_tools/AGENTS.md`). Read `docs/agents/memory.md` first; update at task close (1 line).

## UI look & layout
- Read `windows_tools/UI-STANDARD.md` before UI edits; it overrides older style. Lint: `python ..\scripts\ui-lint.py <files>`. References: `docs/ui-ref/`.
- Contours/shadows: no old symmetric 3-step halo (`menu_shadow_far/outer/inner`) on menus/flyouts/dialogs/panels; use diffuse downward shadow (`draw_diffuse_panel_shadow`) or exact modern flat card + 1px border. Single token/helper source; zoom-inspect edges when adding overlay.
- Follow workspace "UI layout & columns contract": pure single-source `ExplorerApp::relayout()`/`layout_columns` returns all rects; paint/hit-test/menus/scroll/tests read them. Columns persisted `{id,width,visible}` by id; no auto-fill; fit rules; no stored width drift; Details column contract tested at 100/150/200% DPI.
- Known visual gaps (only fix when view in scope): command-bar glyphs monochrome approximations; Settings overlay legacy 16/12 fonts; Details select-all checkbox assumes Name first; context menu curated subset (third-party verbs/Send to not exposed) and slightly shorter Squashed vs capture; Share shows notice; zip browse/drag not wired; Office New items disabled; Network/Recycle Bin entries (Recycle Bin now internal `::recycle`).

## Architecture
- Native Win32 C++17 file manager (Win11 Explorer look: Mica Alt, rounded chrome, Segoe UI Variable, tabs, nav/command bars, all views, menus, preview/details, real ops, HKCU-only integration).
- `src/core/`: pure model/helpers (`model.*` entries/drives/tabs/settings/sort/filter/format/paths/INI/selection; `explorer_integration.*` CLI flags + Start Menu specs; `platform.h` seams; `diag_log.h` opt-in DEV diagnostics). Tested by `src/tests/test_main.cpp`.
- `src/platform/`: `win32_platform.*` real platform (settings, enum, drives, file ops, clipboard, shell launch, async workers, shell/WIC icons/thumbs, HKCU integration), `shell_image.*`, `shell_icons.*`, `shell_windows_host.*` (reveal), `shell_menu_host.*` (real IContextMenu helper), `recycle_bin.*`, `ole_drag.cpp` (CF_HDROP/OLE drag-out + ghost), `ole_drop.h/.cpp` (drop target), taskbar pin, update, lightlink.
- `src/ui/`: `theme.*`, `fonts.h`, `icons.*`, `text.*`, `gfx.*`, `metrics.h`, `explorer_app.*` (state/actions/menus), `explorer_layout.cpp` (single-source geometry), `explorer_input.cpp` (hit-test/mouse/keyboard), `explorer_paint.cpp` (all paint), `main_window.*`, terminal modules (`terminal_backend.h`, `terminal_console.cpp`, `terminal_vt.*`, `terminal_actions.cpp`), Win32 host `main_window.*` + `src/main.cpp`.
- `src/shell_hook/` (`file_dialog_hook.cpp` COM IFileDialog wrapper, `hook_dll.cpp` global hook DLL/desktop menu/comdlg), `src/hook_host/main.cpp` (hidden host), `src/setup/` (embedded per-user installer/uninstaller).

## Build, tests, harness
- Fast: `cmd /c scripts\build.bat skip-tests` (compile app+setup+DEV copy). Full gate: `cmd /c scripts\build.bat` -> `TEST_OK ...`, `BUILD_OK` (tests, setup, render/preview/bench exes).
- Harness: `build\LightExplorerRender.exe --render build\qa\renders [screen|all]`; `--flows build\qa\flows [flow|all]`; `--leaks build\qa\leaks [quick|full|process]`. Default lean light-96; `all` only pre-release/explicit. No `--qa` flag.
- Real DEV fixtures: `python scripts\make-fixtures.py` (output `build\qa\fixtures`); `LightExplorer-DEV.exe --dev --path <folder>` for real icon/preview smoke. Preview fixtures: `scripts\make-preview-fixtures.py` -> `LightExplorerPreview.exe`. Bench: `scripts\bench.ps1` -> `LightExplorerBench.exe`.
- `scripts\release-local.ps1`: full build/tests -> `dist\LightExplorer-v<ver>-win64.zip`, `-setup.exe`, `.sha256`; install/relaunch via delivery flow.

## DEV sandbox & safety
- DEV identity from `core::app_identity(dev)` (`*-DEV.exe`/`--dev`): `%LOCALAPPDATA%\LightExplorer-DEV`, AUMID `Light.LightExplorer.DEV`, class `LightExplorerDevWindow`. DEV fails closed if elevated, invalid data dir, or mutex fails; never fallback productive.
- DEV walls in platform/UI: `set_as_background`, `set_shell_integration`, taskbar/integration rows disabled; no installer/UAC/update/LightLink writes; harness FakePlatform never touches real FS/registry/clipboard/shell. Normal file ops remain available.
- Delete production: native `IFileOperation` UI with Recycle default (`FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD`), Shift permanent `FOF_WANTNUKEWARNING`, no custom confirmation overlay; failures -> `Platform::show_error_dialog` (`TaskDialogIndirect`). FakePlatform has deterministic seams.
- Shell integration HKCU-only reversible: folder/background/drive verbs + `LightExplorer.Open`; uninstall restores backup/defaults; never delete user settings. Updater explicit only; no telemetry/background checks; DEV blocks network/update.
- Global injection A/B: ON sets `HooksEnabled`/Run host/COM CLSID, restarts Explorer to load newest hook DLL; OFF deletes all, stops host, restores backup/defaults; `file_dialog_hook`/`hook_dll` check `HooksEnabled` and fail open to native; never break/block file open/save (fallback stock Explorer/comdlg).
- Set-as-default fallback contract: LightExplorer primary picker/file manager, native Explorer/Windows dialog fast fallback on any failure; maintain "Open in Explorer" escape hatch; Start Menu ON/OFF + uninstall cleanup; hook files content-hashed + embedded in setup.

## Invariants
- Geometry single source: `relayout()` fills `Layout` (physical px from `S()`/metrics); paint/hit_test/visuals read same rects; state changes that alter bars call relayout.
- Theme tokens in `theme.*`; only tokens/blend (raw RGB only theme.cpp/vector icons). Fonts `fonts.h`. Every interactive element updates paint/hover/hit/mouse/keyboard in same edit; reset hover/press on menu close/navigation.
- Async: enum/drives/thumb carry generation/cancel; stale ignored; pending thumbnails cancelled on nav/DPI/shutdown; progressive batches; workers capture shared state, never window/platform `this`; completions use `invalidate_async`.
- Marquee/selection: `marquee_rect()`/`update_marquee_selection()` single source; hold on empty whitespace = marquee (left/right), hold on item icon/text = drag whole selection (never marquee), click selects, drag out = OLE, drag to sidebar = pin, drag to Recycle = recycle; Esc/capture loss cancels.
- Settings/updates: one adaptive primary button + progress + Cancel; fake pending states; DEV blocks updates/LightLink.
- Terminal pane: embedded in right slot beside Preview, sessions per shell persist across Preview/mode switches (hidden alive), X kills (all) + app shutdown; cwd = active real folder else `%USERPROFILE%`; Cascadia Mono/Cascadia Code/Consolas 14 fixed cell grid; caret blink `GetCaretBlinkTime`; admin/WT external via runas/open only when non-embeddable, DEV disabled.
- Caption buttons: 46x32 logical flush top/right (y=0..32, close at client_w, max -2w, min -3w), full-rect hover/press, close `#C42B1C`/`#AA2216` white X clipped by `kWindowCornerRadius=8` (square maximized), neutral min/max tokens, ~10px glyphs optically centered, pressed activates on release.
- Version single source `src\app_version.h`; sync `resources\app.manifest` + `src\setup\setup.manifest` (`X.Y.Z.0`).
- Docs: `docs/agents/memory.md` 1 line/task; `docs/playbook.md` reusable lessons only; `docs/qa-coverage.md` one final edit when checks/controls change; `docs/pending.md` open gaps only.

## Hot paths
| Flow | Symbols | Files | Harness |
|---|---|---|---|
| Layout/hit | `relayout`, `layout_visuals`, `hit_test` | `explorer_layout.cpp`, `explorer_input.cpp` | `--flows selection` |
| Paint chrome/views/menus | `paint`, `paint_tab_strip`, `paint_nav_row`, `paint_command_bar`, `paint_content`, `paint_pane`, `paint_menus`, `paint_dialog` | `explorer_paint.cpp`, `icons.cpp` | `--render` screens |
| Nav/tabs | `navigate`, `go_back/forward/up`, `new_tab`, `close_tab`, `activate_tab` | `explorer_app.cpp` | `--flows nav`, `--flows tabs` |
| Menus | `open_anchored_menu`, `open_submenu`, `build_menu_items`, `execute_command`, `menu_choose` | `explorer_app.cpp`, `explorer_input.cpp` | `--render`, `--flows menus` |
| Selection/sort/group/search | `select_arrangement_item`, `move_selection`, `rebuild_items`, `core::arrange_entries`, `update_marquee_selection` | `explorer_app.cpp`, `explorer_input.cpp`, `core/model.cpp` | `--flows selection`, `marquee` |
| Icons/thumbs/theme | `ShellIconProvider`, `shell_image::*`, `decode_thumbnail`, `thumb_for`, `load_theme` | `platform/shell_icons.cpp`, `shell_image.cpp`, `win32_platform.cpp`, `ui/theme.*` | `--flows icons`, `theme`, `test_main` |
| File ops | `cmd_new_*`, `begin_rename`, `commit_rename`, `request_delete`, `perform_delete`, `copy_selection`, `paste_clipboard`, `unique_copy_name` | `explorer_app.cpp`, `core/model.cpp`, `win32_platform.cpp` | `--flows fileops`, `context`, `delete` |
| DEV identity/walls | `app_identity`, `dev_data_dir_is_isolated`, `set_as_background`, `set_shell_integration` | `core/model.*`, `win32_platform.cpp`, `main.cpp` | `test_main` |
| Settings/session | `settings_serialize/parse`, `load_settings`, `save_settings`, `current_settings` | `core/model.*`, `win32_platform.cpp` | `test_main`, `--flows tabs` |
| Integration CLI/hooks | `run_explorer_integration`, `parse_explorer_cli_flag`, `set_shell_integration`, hook host/DLL | `core/explorer_integration.h`, `core/platform.cpp`, `main.cpp`, `platform/win32_platform.cpp`, `shell_hook/*`, `hook_host/main.cpp`, `setup/setup.cpp` | `test_main` (FakePlatform), real/DEV checks |
| Terminal pane | `toggle_terminal_pane`, `select_terminal_mode`, `terminal_key/char`, `paint_terminal`, `TerminalVt`, `Win32TerminalBackend` | `ui/terminal_actions.cpp`, `terminal_console.cpp`, `terminal_vt.*`, `explorer_layout/paint/input/app.*` | `--flows terminal` |
| Classic shell context | `cmd_show_more_options`, `show_classic_context_menu`, `handle_menu_message` | `explorer_app.cpp`, `win32_platform.cpp`, `main_window.cpp` | `--flows context` |
