# LightExplorer - QA Coverage

- 2027-01-02 This PC hybrid views: `nav.thispc_all_views_hover_double_click_drives` switches This PC through ExtraLarge/Large/Medium/Small/List/Details/Tiles/Content and for every drive C/D/E/F checks render, hover, realistic two-click double-click navigation into the drive and return (also covers F: previously missing hover/click in Details); `nav.thispc_details_columns_rows_sort_resize_hover` checks Details rows/geometry, contextual columns `Name / Type / Total size / Free space`, drive capacity/free values, sort by Free space asc/desc + Total size asc/desc, Free space column resize persistence, and F: row hover; `nav.thispc_details_scroll_last_drive_hover_open` adds drives G..Z, scrolls Details to the last row, hovers and double-clicks Z:. Non-Details views keep the original card rendering (`paint_this_pc` + `this_pc_cards`), Details uses drive rows/columns. Renders added: `thispc_xl/large/medium/small/list/details/tiles/content` light-96 all `RENDER_OK` (details table + card views). `TEST_OK 380`, flows `28/863/0`, leaks quick `LEAK_OK 5/0`, `UI_LINT 0`. Not verified: dark/DPI variants and real-device drive letter edge cases (network/removable/empty drive).
- 2027-01-02 This PC Details-view double-click regression: `nav.thispc_details_card_double_click` performs a realistic first click + WM_LBUTTONDBLCLK sequence on the C: drive card body with the tab in Details view and asserts selection/no marquee + navigation to `C:\`; root cause was Detail-row-only `blank_in_row`/checkbox hit rules applied to This PC drive cards (which are always painted as cards and have no detail content boxes). Targeted `nav` flow `57 checks / 0 failures`; `TEST_OK 380`, `BUILD_OK`; hover-fix diff preserved.
- 2027-01-02 hover stutter fix (real-mouse path): new flow `selection.hover_repaints_only_changed_rows` captures `invalidate_rect` callbacks and asserts pure hover item0->item1 emits only old/new item bounds inside the content viewport, zero full-window invalidations, same-row micro-moves emit nothing, and `entries`/`arrangement.items` data pointers + visual count stay stable (no rebuild/relayout); `context.shell_context_hover_prefetch_hits_cache` now asserts hover prefetch delay >=500 ms and same-hover moves do not reschedule. Root cause: production-only hover shell-prefetch (`DEV` returns early, `Fake` ignored delay) armed 0 ms first prewarm + 90 ms per-row helper enumerate during real hover, stale enumerations, and `fs_stamp` under client mutex; also hover frames skipped non-dirty visual rows, O(1) `visual_for`, cached selection-prefetch key, single hit-test in `WM_SETCURSOR`. `TEST_OK 380`, flows `28/860/0`, leaks quick/full `LEAK_OK` 5/0, `RENDER_OK 6`, `UI_LINT 0`. DEV paint on the user's read-only MP3 folder baseline: details p50 0.3 ms / p95 1.58 ms / max 13.75 ms; grid p50 0.25 / p95 2.02 / max 10.23; content p50 0.27 / p95 1.7 / max 9.09; `mouse_move` p95 <=0.1 ms. Not verified: real physical mouse feel on installed production build (DEV blocks the shell-prefetch path), perceptual smoothness after longer dwell.
- 2027-01-02 idle RAM trim + cold-start stutter: pure policy tests `trim.*` (11 checks: hidden 3 s vs visible 15 s thresholds, busy blocks both, 30 s throttle, clock-regression) `TEST_OK 380`; flows unchanged `28/859/0`; leaks quick `LEAK_OK` checks=5 failures=0 (d_priv ~2.4-3.0 MB, handles/gdi/user delta 0); `UI_LINT 0`. Real DEV: visible idle trim at ~15.1 s (WS 37.5 -> 0.7 MB, private ~15.5 unchanged), minimized trim within hidden threshold, process responsive/repaint after trim; DEV warm to-visible new ~46-60 ms (median ~55) vs ~82-91 ms baseline, path ~50-63 ms (median ~59) vs ~83-88 ms; async wallpaper tint sample ~32 ms on work pool after fade. Not covered: true cold-disk/production timing, live IShellWindows registration timing on real Explorer/desktop reveal, visual check of async title-tint transition.
- 2027-01-01 v0.1.71 setup/hook stability: targeted WH_GETMESSAGE hooks only on Explorer UI-window threads (host rescans 500 ms; hook DLL no longer patches comdlg32 IAT in shell/Start/Search processes), hook host quit unhooks and exits via TerminateProcess in ~16 ms, setup/uninstaller run core work on worker thread with responsive step-by-step checklist (pending/active/done), simple progress bar/stage/elapsed, always-focused window and 1.5 s auto-close success; failed screen marks failed step, auto-copies log to clipboard, exposes Copy logs button and log path; uninstaller stops app/host gracefully, removes settings/registry/shortcuts/files without restarting Explorer, quarantines still-loaded hook DLLs and cleans them via per-user RunOnce at next sign-in; install does not restart Explorer when no old hook is loaded; full `LightExplorerSetup.log` trace; fresh settings default modern Win11 context menu (`context_menu_modern=1`, test `settings.context_menu_modern_default`). Verified `TEST_OK 369`, flows `28/859/0`, live install/uninstall on current session: Explorer PID unchanged, no hook module in Notepad, install dir/data/registry clean, install 2.31 s, uninstall 0.45 s; failure path (invalid dir) verified failed UI + clipboard log; legacy zombie host 16804 from pre-fix test build remains in process list until reboot (not spawned by v0.1.71).
- 2027-01-01 canonical context entry stabilization: `Open in LightExplorer` / `Open in Windows Explorer` labels, legacy alias stripping, single toggle, `::thispc` target, PIDL This PC detection, foreground-origin tracking for desktop hook, legacy registry cleanup across all shell scopes, setup refresh preserving choice, hook-only Explorer restart; `context_origin` 32/0, all flows 28/859/0, TEST_OK 368; live verified Windows Explorer desktop modern/classic + LightExplorer app desktop modern/classic + legacy key cleanup + toggle no-restart + hook-update single healthy Explorer restart; My PC live menu pending final user retest.
- 2027-01-01 unified Explorer context entry + origin A/B: new `context_origin` flow 31/0 covers LightExplorer modern/classic item/Desktop background/This PC background ON/OFF (exactly one `Show in Windows Explorer`, none when OFF, click dispatches `show_in_explorer` to the item/folder/This PC) plus shared hook/Windows Explorer rules modern/classic desktop/My PC ON/OFF (only `Show in LightExplorer`), action targets (Desktop folder/My PC shell root for both directions), label aliases (`Show/Open/View in ...`, `Show in File Explorer`) and toggle migration precedence (INI -> registry -> legacy folder verb); setup cleanup for new keys; all flows 28/858/0, TEST_OK 368, UI_LINT 0. Live Explorer/desktop/My PC hook injection (foreground-origin menu + custom modern menu) not live-tested on a real Explorer session.

- 2027-01-01 Win11 UX briefing pass (branch fix/ux-win11-briefing): checks added in `pin_drag` 37, `marquee` 42, `recyclebin` 9, `nav` 56: optimized-move drop from bin with effect 0 still reloads; link drop creates `.lnk` and drag-out offers LINK; ctrl-drag keeps multi-selection and ctrl-click toggles on release; right-click keeps selection; nav folder row center drops into folder vs Quick edge pin; second button during marquee cancels/restores; nav divider capture loss + Esc; ctrl marquee XOR; system item drag threshold; Shift right-click/F10 classic; Alt+dblclick Properties; UNC normalize + same-share move vs cross-share copy; no drop effect behind overlay; Ctrl+D recycle; Ctrl+Shift+E expand tree; Esc cancel cut; wheel accumulation + Ctrl zoom; context menu shows only Show in Windows Explorer (never Show in LightExplorer) with persisted Options toggle; stale submenu overlap expectation aligned to zero-overlap layout. Real-mouse OLE hooks and desktop hook menu not live-verified (windowless harness + compile only).

- 2026-12-31 embedded terminal pane: command-bar `Terminal` pill (hit/pressed/paint), right-click 4-entry menu (`PowerShell` / `PowerShell (Admin)` / `Terminal` / `Terminal (Admin)`) with check = active embedded mode when pane open and DEV-disabled admin entries; non-admin PowerShell and Terminal ALWAYS embedded (Terminal = cmd.exe, never external wt.exe even when wt.exe installed); per-mode persistent sessions kept alive while hidden/switching (same PID/history on return, exited restarts fresh); Preview/Details hides without killing; close X kills ALL embedded sessions; reopen fresh in current tab folder (profile fallback); shell exit state; shutdown kills all; right-pane header + close X + fixed monospace grid reusing Preview width/divider; hidden-console backend seam `FakeTerminalBackend` per mode in harness; **Cascadia Mono 14** regular/semibold fixed cell grid (fallback Cascadia Code/Consolas via font-file detection) + cursor blink via `GetCaretBlinkTime` override; crash 0xc0000374 fixes (persistent sessions instead of stop/start restart, title clamp, write/close lock) + real stress `STRESS_OK` (40 mode switches same PIDs, 8 close/reopen cycles handles 230→230, shutdown kills both); checks `terminal` flow 14 (`vt_emulator_core`, `terminal_button_open_paint`, `terminal_embedded_input`, `terminal_preview_toggle_keeps_session`, `terminal_resize_sync`, `terminal_cursor_blink_caret_setting`, `terminal_close_kills_reopen_fresh`, `terminal_menu_modes`, `terminal_exit_and_shutdown`, `terminal_embedded_nonadmin_admin_external`, `terminal_admin_dev_fail_closed`, `terminal_start_failure_state`, `terminal_cwd_tracks_tab_and_profile_fallback`, `terminal_cascadia_mono_font`), `contracts` flow `CONTRACT_OK terminal_pane steps=31`; renders `terminal_light-96.png` / `terminal_menu_light-96.png` inspected clean; real live smoke (real hidden-console backend + ExplorerApp + FakePlatform) verified PS start/cwd/command, Preview toggle same PID, X kill, fresh reopen, exit state, shutdown kill; Admin external UAC and Windows Terminal external launch not live-verified; hidden-console proxy is 16-color, no text selection/copy, proportional-free fixed grid.
- 2026-12-31 right-button drag + Recycle Bin drop + bin command-bar hover: right-press on item arms right-drag/right-click (release opens Context menu; >4px drags whole selection); OLE right-drag allowed COPY|MOVE|LINK with right-button QueryContinueDrag (drop on right release, cancel Esc/left click); internal/incoming right-drop menu Copy here/Move here/Create shortcut here/Cancel, sidebar Pin here/Cancel, Recycle Bin Move here/Cancel; Recycle Bin targets via sidebar row or bin view recycle through `delete_items(false)` with MOVE effect and row highlight, no pin; FakePlatform recycle mirror + drag_out_ext seams. Checks: `pin_drag` 25/0 adds `right_drag_multiselect_out_allows_link`, `right_drop_content_menu_actions`, `right_drop_sidebar_pin_menu`, `right_drop_recycle_row_recycles`; `recyclebin` 8/0 adds `recycle_drop_bin_view_external_and_right_menu`, `recycle_drop_internal_sidebar_row_single_multi`, `recycle_command_bar_hover_styles` and `recycle_empty_command_bar_hover_styles` (pixel-verified cmd_hover pill enabled/disabled states); `marquee` 37/0 updated `right_item_press_arms_drag_menu_on_release`; all flows 26/778/0; TEST_OK 365; UI_LINT 0; real-mouse OLE right-drag, external right-drop and desktop Recycle Bin drop unverified manually (DEV smoke + seams only).

- 2026-12-31 DEV deep diagnostics + leak harness: opt-in DEV structured logging (`src/core/diag_log.h`; `LIGHTEXPLORER_DEVDIAG=1` or `--dev-diag[=path]`, default `%LOCALAPPDATA%\LightExplorer-DEV\devdiag.log`, bounded/rotated 4 MiB, level/cats/slow/health env tunables, `--dev-diag-dump` health line, DEV crash filter with module offset + health) instrumented in main/main_window/explorer_app/win32_platform; new harness mode `LightExplorerRender.exe --leaks <dir> [quick|full|process]`: windowless 35-screen paint rotation + full interaction/lifecycle cycle, process PrivateUsage/WorkingSet/handles/GDI/USER/threads measured after warm-up and per batch, asserts GDI/USER/handle return to baseline and private growth under threshold (`quick` 14 iters LEAK_OK d_priv=2400256 gdi/user delta 0 handles+2; `full` 28 iters LEAK_OK d_priv=3260416 handles/gdi/user delta 0; no leaks found); optional `process` DEV open/close 3 cycles exit 0, GDI 59/USER 21 stable, DEV settings backed up/restored; TEST_OK 365; BUILD_OK.

- 2026-12-31 main-window standard drag/drop + single-click (Details/views verified): press-drag starting on an item arms item drag (never marquee) and drags the whole selection; only empty content whitespace starts marquee (left/right hold); side-drop pins, content folder drop moves (Ctrl copy, Shift move), leaving window starts native OLE drag-out; OLE drop target handles external content drops; fixed marquee cancel restoration (pre-marquee selection captured before clearing; update_marquee_selection replaces for plain marquee, adds base only for additive). Checks: `selection` 40/0 adds `details_press_threshold_keeps_multiselect`, `details_multiselect_drag_and_drag_out`, `details_multiselect_drag_pins_all`, `details_blank_row_selects_drags_not_marquee`, `details_whitespace_marquee_selects_live_keeps`, `details_whitespace_right_marquee_and_esc`, `all_views_item_drag_arms_not_marquee` (all 8 view modes + compact Details) plus `hold_drag_on_item_drags_not_marquee`; `marquee` 37/0 (`item_drag_arms_not_marquee`, right-drag Esc restores pre-marquee selection); `pin_drag` 22/0; `folder_options` 55/0; `menus.show_submenu_hover` 220ms matches 200ms timer; all flows 26/770/0; TEST_OK 365; UI_LINT 0; real physical mouse OLE drag live not manually performed (DEV smoke + harness seams only).

- 2026-12-30 disk usage drawer rework: scanner direct-files leaf now carries the parent folder name + `is_files`/`file_count` metadata (no more anonymous "N files" tiles), treemap groups >12 children into `Other (N items)`, drops sub-2px slivers, caps cells 240, hover tooltip (path/size/%/files/category), click opens folder in current tab (Ctrl+click new tab), header summary `scanned · free of total`, legend cycles Types / Extensions / Largest files from scanner top-20 largest files (worker-local bounded lists, no per-file storage); `test_main` `disk_usage.treemap_grouping_files_meta`; flow `thispc_usage` 8/0 (`thispc_usage_legend_hover_modes`, `thispc_usage_cell_click_navigates`); renders `thispc_usage`, `thispc_usage_hover`, `thispc_usage_largest` light-96 inspected; TEST_OK 365; UI_LINT 0.

- 2026-12-30 right-click core + folder navigation + folder icon consistency + foreground/animation: probe `PROBE_OK` with per-stage breakdown `COLD 708.93 ms (spawn 4.84, query 64.32, pipe 703.95 incl warmup)`, `WARM 63.68`, `SUBMENU WinRAR 31.43 (host 27.27)`, `PREWARM ready 712.48 hit 0.21`, `SELECTED ready 78.80 hit 0.14`, `HOVER_WARM ready 95.62 hit 0.08`, `HOVER cold 684.12`, `BACKGROUND 315.53`, `CONTENTION 79.60 ms saw_busy=1`; flows `context` 44/0 (`shell_context_prefetch_schedules_and_hits`, `shell_context_hover_prefetch_hits_cache`), `menus` 49/0, `icons` 14/0 (`folder_icon_placeholder_matches_resolved`), `selection` 30/0, `fileops` 66/0, `tabs` 25/0; bench `BENCH_OK` scenarios 19 failures 0 (`folder_many-1500` ready 5.49/enum 1.86/settle 125.19 ms; `revisit_mixed` ready 2.88/enum 1.35 ms; `folder_mixed` ready 3.41/enum 1.40 ms). Shared motion `core::kUiAnimMs=150`/`ui_ease_out` for window open/close + tab open/close; robust foreground for new windows + suspended spawn AllowSetForegroundWindow. TEST_OK 360; UI_LINT findings=0. Unverified: live foreground activation and animation feel on real desktop, real custom-folder icon swap.
- 2026-12-30 status/menu icon fidelity + no menu shadow band + prewarm/prefetch: `folder`/`details` (light+dark 96) zoomed status icons — `ViewDetails` 4 crisp equal 1.5px lines, `ViewLarge` monitor outline + short base; `context_modern(_bg)` light+dark 96 icons use Win11-style two-tone vectors (View 2x2 grid, Sort up dark/down accent, Group accent bracket + lines, Undo accent hook, New circle+accent plus, Properties wrench, Terminal dark box `>_`, Show more options overlapping windows + accent badge, Open/Open with windows); all menu paint paths (modern context/submenus, command-bar flyouts View/Sort/More/Options, classic) no longer paint external shadow layers — zoomed bottom-edge crops light+dark (`context_modern_bg`, `view_menu`, `more_menu`) show only the rounded border, no gray strip; `ShellMenuHostClient::prefetch` background prewarm + debounced prefetch/cache (`context.shell_context_prefetch_schedules_and_hits`), probe `COLD 662.1 ms / WARM 63.4 ms / PREWARM 0.1 ms hit=1 PROBE_OK`; flows context 43/0, menus 49/0, selection 30/0, icons 13/0; TEST_OK 360; UI_LINT 0.
- 2026-12-30 modern context curation + status view switchers: `context.modern_root_curated_background` (View/Sort/Group/Refresh | Paste/Undo Delete/New/Properties/Open in Terminal | Show more options; third-party entries absent inline; Show more options opens full classic with all shell verbs) and `context.modern_root_curated_file` (curated Open/Open with/Copy as path/Properties + Show more options; third-party/cut/share dropped inline, full classic under Show more options); `menus.status_view_switchers_details_large` (status hit rects, accessible labels `Details`/`Large icons`, view switch + preview pane untouched); renders `folder`/`details`/`context_modern`/`context_modern_bg` light-96 inspected; flows context 42/0, menus 49/0, selection 30/0, icons 13/0; TEST_OK 360; UI_LINT 0.
Reference map of automated checks. `PASS` means the check ran and passed in
`build\LightExplorer-tests.exe`, `build\LightExplorerRender.exe` or the real-fixture
`build\LightExplorerPreview.exe` harness (2026-12-30, v0.1.43: Quick access one ordered persisted model (defaults + pinned files/folders) with drag-reorder/insertion indicator/auto-scroll/Esc+capture cancel, drag-pin inserts at drop index (append at end/empty), right-click Pin appends, standard context menu Open/Open file location/Unpin, default known folders unpin/remembered removed/re-pinnable/restorable via Home/content + sidebar + Folder Options in default order, pinned folders navigate + highlight, pinned files open via shell seam, OneDrive pins kept on validation; Folder size grouped right after Size in canonical default order/menu/More columns/legacy migration/custom order preserved; native-restyled More columns dialog with App-surface title/spacing/checkboxes/buttons/focus/pressed/keyboard + shared layout rects; Content view full-width single-column 64px rows with separators, 48px real thumbnails, Type/Dimensions/Size/Date modified metadata, checkbox/rename/keyboard/drag-pin, always_show_icons respected; 2026-12-30, v0.1.42: Details header closing separator after last visible column, This PC "Devices and drives" stray chevron removed, Quick access Explorer pin import keeps OneDrive/cloud pins even when non-hydrated/unqueried and mixed local+OneDrive pins (dedupe/existing preserved/re-import idempotent/setup same path), drag-to-pin file/folder onto sidebar with threshold/floating hint/sidebar highlight/Esc+capture-loss cancel/multi-selection/persisted reload/duplicate ignored/missing-path prune/known+cloud pins preserved/external drop/sidebar Unpin context menu; 2026-12-30, v0.1.40: text edit context menu
Cut/Copy/Paste/Select All with Ctrl+X/C/V/A/Shift+Insert in address/search/rename/picker,
shortcut-fit width, enablement, file-list shortcuts unaffected, folder-size FakePlatform
seam; optional Details "Folder size" column default off with async requests/cancel/cache/
refresh invalidation/sort known-first unknown-last/alignment/persistence; 2026-12-30, v0.1.39: `taskbar_pin` clean-profile
hijack/repair/own/create + restore plans (backup wins, synthesized recreate, user pin kept,
uninstall removes own pin) and `taskbar_restore.*`, `taskbar_pin.explorer_cache`,
`taskbar_favorites_contains`; CLI `--no-taskbar-pin`, `set_taskbar_integration` on/off,
manual-pin fallback message and Options error-dialog flow (`fileops.integration_default_*`),
toggle verification; OneDrive `resolve_onedrive_folder` env order/missing-fallthrough/
commercial/registry UserFolder/home fallback/omit invalid (6 checks); DPI single-scale at
100/125/150/200% (`columns.*_dpi_fonts_metrics_scale_once`, `uiscale.1080p_125pct_fit`,
`uiscale.1440p_150pct`, render variants `light-120`/`dark-120`; 2026-12-29, v0.1.32: preview-off zero preview
work/cache/tokens/settle/timers + lazy on, source-only preview cache key path+mtime+size,
raster master 1280 decode once + paint-time bilinear fit (no re-decode on divider drag/window
resize), debounced 180ms vector PDF/AI/Office re-render (host timer, cancel superseded),
native OOXML Office preview docx/xlsx/pptx via pure ZIP+DEFLATE+XML (`core/zip_reader.*`,
`core/ooxml.*`) + GDI+ render at target size, legacy Office/ODF shell fallback, ZIP archive
listing preview `.zip/.zipx/.cbz`/ZIP signature from central directory only (no extraction,
nested indented rows/glyph/size/ellipsis/encrypted/empty/corrupt/`… +N more`, ZIP64, UTF8),
arrow header underline removed in all states (focused chevron accent only), 57-fixture matrix
41/41 required 14/14 corrupt 2/2 optional 89 captures + `COST_PROBE` memory/CPU numbers;
v0.1.31: multi-file preview pane
carousel `‹ › N / M`, resizable preview pane `preview_pane_width` 220..640 logical clamped to
half content, double-click reset 320, double-click grid opens only clicked item, async preview
decode/cancel/cache (16 entries / 32 MB LRU keyed path+mtime+size+maxWxH), WIC/shell images +
TGA/ICO fallback, Windows.Data.Pdf raw COM/WinRT first page for PDF/AI-as-PDF, PSD/PSB merged
composite raw/RLE + 1036/1033 thumbnail fallback, EPS DOS TIFF/EPSI hex, INDD/INDT XMP
best-effort, MP3 ID3 APIC/tags + shell audio/video/office, text/code/MD/CSV/JSON/XML/INI/log;
`LightExplorerPreview.exe` 42-fixture matrix 30/30 required, 10/10 corrupt, 2/2 optional,
59 capture PNGs inspected under `build\qa\preview\`; v0.1.14 Lote 1:
command-bar flyouts 32 px rows/14 px text/8 px radius/full-width separators, item + header
select-all checkboxes share 14x14 paint/hit rect (`checkbox_rect_14px`, `checkbox_paint_hit_match`,
`header_select_all_toggles`), sidebar shell icons via IconProvider with vector fallback + neutral
gray selection (`nav_shell_icon_requests`, `nav_shell_icon_resolves`, `nav_selection_neutral`),
command-bar Fluent glyphs, Settings buttons action-left/Cancel-right + 4 px card radius + >=12 px
text (`settings_buttons_order`), `details_checkboxes` light-96/144 render; earlier v0.1.14: Win11 caption buttons 46x32 logical flush to top/right (y=0..32), full-rect hover fills clipped
only by the outer top-right rounded corner (square when maximized), white X on `#C42B1C` /
`#AA2216`, neutral min/max hover, restore pair, verified at 96/144 DPI light+dark; v0.1.13:
custom delete confirmation removed — Delete/Shift+Delete call `delete_items` once and show
only the native IFileOperation dialog; Details view ordered `{id,width,visible}` column model
with NO auto-fill (explicit logical widths, trailing space allowed), drag resize/reorder,
double-click auto-fit, size-to-fit / size-all (incl. last) / Default (fit all columns), header
context menu + More columns dialog, Shift+wheel + horizontal scrollbar moving header/rows
together, persisted order/visibility/widths; real shell `IContextMenu` enumeration rendered in
the themed classic-metrics popup with nested submenus/icons/disabled entries and invoke-by-id,
built-in fallback without the "Show more options" wrapper; v0.1.12 top-chrome
polish: Fluent icon glyphs, neutral light/dark chrome surfaces, known-folder breadcrumb, shell
tab icon, disabled command no-hover, Sort/View always visible + Extract all after View;
v0.1.10 native IFileOperation delete dialog, Explorer `- Copy` collision names, classic
context menu metrics, submenu flip/clamp/scroll/keyboard anchoring, shell type names, native
error task dialog, Fluent toolbar glyphs).

## Pure core + FakePlatform (`build\LightExplorer-tests.exe`, marker `TEST_OK 353 checks`)
- v0.1.43: `pins.quick_order_removed_roundtrip` (ordered Quick paths + `quick_removed` serialization round-trip/quick_model flag), `pins.legacy_settings_detected` (legacy pin keys parse without quick_model), `folder_size.canonical_defaults_order` (Folder size right after Size in defaults + first in More columns order), `folder_size.legacy_migration` (numeric legacy columns with Folder size last migrate after Size), `folder_size.custom_order_preserved` (non-legacy custom order untouched).
- v0.1.42: `pins.path_under_folder` (case-insensitive separator-boundary OneDrive containment), `pins.keep_cloud_and_existing_folders` (missing OneDrive/cloud paths and cloud-attribute folders kept; missing local paths/plain files rejected); flow `pin_drag` 15/0 and Folder Options import checks cover mixed local+OneDrive pins, existing pins preserved, dedupe/idempotence, drag threshold/drop/multi-select/folder/duplicate/reload/cancel/external drop/sidebar unpin/missing prune.
- v0.1.40: `folder_size.column_defaults_off` (hidden/off default, label "Folder size", width 120, sortable), `folder_size.persist` (visible+width+order roundtrip), `folder_size.sort_asc_unknown_last` / `folder_size.sort_desc_unknown_last`, `fake.folder_size_pending/complete/cancel`.
- v0.1.36: `settings.secondary_shared_merge`, `settings.primary_stale_shared_merge`, `settings.primary_session_save_preserves_shared` (`merge_settings_on_save` shared-key read-modify-write against a baseline), `settings.unique_temp_path` (pid/tid/seq atomic-write temp sibling).
- Folder Options + launch policy v0.1.35: `launch.quote_plain/quote_spaces/quote_drive_root/quote_trailing_backslash`, `launch.new_window_args_root/args_space`, `launch.secondary_preserves_session` + `launch.secondary_keeps_preferences` (`merge_secondary_settings`), `hover_select.gate` (single-click settled-view fresh-move gate).
- Folder Options + launch policy (0.1.34): `folder_options.defaults` (matches prior behavior),
  `folder_options.legacy_settings_defaults`, `folder_options.settings_roundtrip`
  (`single_click`, `open_new_window`, `hide_os_files`, `always_show_icons`, `full_path_title`,
  inverted `hide_extensions`), `folder_options.parse_flags`; launch decision
  `launch.bare_activates_or_toggles`, `launch.first_instance`, `launch.new_window_flag`
  (pinned/Start shortcuts carry `--new-window` for taskbar middle-click),
  `launch.start_path_forwarded`, `launch.picker_new_window`.
- ZIP/OOXML core (0.1.32): standalone raw DEFLATE inflate (`zip.inflate_raw_deflate` "hello"),
  central-directory listing 4 entries dir/encrypted/UTF8 name (`zip.central_listing`), stored
  extract + encrypted/missing rejected (`zip.extract_stored_encrypted_reject`), UTF8 decode
  (`zip.utf8_names`), corrupt/truncated rejected (`zip.corrupt_truncated_rejected`), ZIP64
  EOCD+extra entry extraction (`zip.zip64_eocd_extra`), OOXML parsers on in-memory stored
  packages (`zip.ooxml_docx_parse` heading+paragraph+table+entity, `zip.ooxml_xlsx_parse`
  workbook/rels/sharedStrings/cols/cells, `zip.ooxml_pptx_parse` sldSz/rels/shape fill/text).
- Preview parsers/settings (0.1.31 + 0.1.32 key): base64/data-URI, `%PDF-` detection, source
  preview cache key path+mtime+size (`preview.cache_key_path_mtime_size`), hand-built PSD/PSB bytes
  (`preview.psd_thumbnail_1036`, `psd_thumbnail_1033_legacy`, `psd_composite_raw`,
  `psd_composite_rle`, `psb_thumbnail_and_rle4_composite`, `psd_corrupt_truncated`,
  `psd_huge_rejected`), DOS EPS TIFF + corrupt length (`eps_dos_tiff`, `eps_corrupt_tiff`),
  EPSI hex->BMP + truncated (`epsi_hex_to_bmp`, `epsi_truncated`), XMP data-URI base64/invalid
  (`xmp_data_uri_base64`, `xmp_invalid_base64`), embedded JPEG scan, ID3 APIC + summary tags +
  truncated, `preview_pane_width` roundtrip/clamps 220/640.
- Identity and DEV fail-closed validation (production/DEV identity, exe-name DEV, isolated data
  dir valid/invalid cases).
- Path/type helpers (incl. `is_audio_file`, `is_archive_file`), formatting (size, capacity,
  item/selection summary, drive labels).
- Icon/thumbnail cache identity: `icon_path_based` (.lnk/.exe/.zip/folders vs .txt/.pdf),
  `path_icon_cache_key` (case/path stable, changes with mtime/px/path), `ext_icon_cache_key`,
  `thumb_cache_key` (distinct from icon keys).
- Fake async `IconProvider`: request dedup while pending, extension entries skipped, vector
  fallback while pending, completion callback, cache hit by px, new request on mtime change.
- FakePlatform folder previews: folder with image children succeeds (64x64), folder without
  images fails, image files return photo thumbnails, request counter.
- Explorer CLI/integration (FakePlatform only, never real HKCU): `--explorer-on` /
  `--explorer-off` / `--silent` parsing + unknown arg; enable registers verbs + default
  manager (exit 0, message), repeated enable idempotent, disable restores defaults/removes
  verbs (exit 0, message), repeated disable idempotent, DEV blocked returns exit 3 + error
  message without changing state, simulated registry failure returns exit 2.
- Setup shortcut specs: exactly 3 Start Menu shortcuts (`LightExplorer.lnk` ->
  `--new-window`, `LightExplorer (ON).lnk` -> `--explorer-on`, `LightExplorer (OFF).lnk` ->
  `--explorer-off`) + Desktop `LightExplorer.lnk`; the same list drives setup creation and
  uninstall cleanup.
- v0.1.38 (source-added; build/harness NOT RUN after host GPU driver crash, unverified):
  `pins.merge_dedupe_order` / `pins.merge_cap` (`core::merge_pinned_folders`),
  `taskbar_pin.fresh_explicit_mode` (fresh/clean pin absent from Taskband cache stays explicit),
  `fake.clipboard_get_text` / `fake.clipboard_files_shadow_no_text` /
  `fake.clipboard_text_replaces_files` / `fake.explorer_pinned_folders`.
- Shell context-menu helper transport (`core/shell_menu_protocol`): enumerate/invoke request
  round-trip, owner hwnd/paths/folder, bounded nested entry tree with icons/shortcut/flags/
  radio/submenus, invalid request type, truncated/trailing blob and mismatched icon pixel
  count rejected fail-closed (`shellmenu.request_roundtrip`, `request_bad_type`,
  `entries_roundtrip`, `entries_reject_truncated_trailing`, `entries_reject_bad_icon`).
- Taskbar pin identity decision (`core/taskbar_pin_uses_explicit_aumid`): legacy Taskband
  Favorites cache with pin entry but no explicit `Light.LightExplorer` -> implicit mode;
  explicit cached pin, absent blob, or no pinned shortcut -> explicit AUMID mode
  (`taskbar_pin.identity_mode`, case-insensitive UTF-16 scan).
- Update helpers (`core/update`): version compare (`v0.2.0` > `0.1.9`, equal, older), GitHub
  `releases/latest` JSON parse (setup `.exe` preferred + `.sha256` sidecar, portable win64
  `.zip` + `.sha256` fallback), untrusted host/repo URL rejection, 64-hex sidecar extraction
  and case-insensitive SHA-256 comparison.
- Natural sort, folders-first, Size/Date desc, filter, grouping by Name/Type/Size/Date.
- New-item names (folder/text/bitmap/shortcut/tabs), selection math.
- Settings round-trip + clamping: includes `show_nav_pane`, `compact_view`,
  `item_check_boxes`, `nav_pane_width` (160..420 clamp, legacy `nav_width` key read),
  reference defaults (Tiles, 222 nav, 275 pane); Details column settings normalized to a
  12-column ordered `{id,width,visible}` permutation (`settings.columns_permutation`), Name
  always visible + explicit width (`settings.columns_name_always_visible`), widths clamped
  80/40..1200 with defaults for <=0 (`settings.columns_widths_clamped`), serialize/parse
  round-trip (`settings.columns_roundtrip`).
- FakePlatform: fixture counts (16/17), drives, preview text, folder/text/bitmap/shortcut/
  zip creation, copy/move/recycle/permanent delete (+ undo of last recycle delete),
  clipboard files + text, DEV-blocked background/integration/run-as-admin, integration
  on/off, sync enum, 4:3 thumbnails, archive logs (compress/extract, new window, folder
  options, add network location).

## Windowless harness flows (`--flows build\qa\flows`, 24 flows incl. `folder_options` + `state_machine` + `folder_size` + `pin_drag` + `quick_access` + `content_view`; targeted v0.1.43 `quick_access` 19/0, `content_view` 9/0, `folder_size` 16/0, `pin_drag` 15/0, `folder_options` 54/0; pre-existing failures outside scope unchanged: `fileops.context_open`, `state_machine.search_focus_owns_editing_keys`, and `columns.*_hide_show` x4 expecting the stale 15-item header menu)
- v0.1.59 thumbnail speed/visuals: `type.image_ext` extended to jfif/HEIC/AVIF/CR3; flow `icons` 13/0; DEV cold-cache capture `seq-photos-opt2-*` (02-photos, cache cleared, Large icons): skeleton plates at 40 ms, first real thumbnails at 120 ms, all at 250 ms (vs blank until ~450 ms before WIC-first/4-worker/persistent-STA changes); image WIC path sets image_w/h directly, embedded EXIF only when >= target, fallback media art avoids white text-page icon and second icon swap. Not covered: huge RAW/network folders, warm-cache microbench.
- v0.1.58 `Open in Windows Explorer`: live COM probe (`build\qa\explorer_probe.cpp`, temp/dev-only) opened a temp folder and selected `sample.txt` inside the existing main shell process (before/after explorer PIDs both `18528`, no new explorer.exe process; `SelectedItems` contained `sample.txt`). Fallback absolute `explorer.exe` remains only when COM fails. Not covered by harness unit test (Platform seam still logs `explorer:<path>`); real-shell COM path verified by standalone probe + compile.
- v0.1.57 More/FO polish (with Light Core Standard local release): `more_menu_open` asserts logical order `Select all/Select none/Invert selection | Copy path/Unpin from Quick access | Compress to ZIP file/Properties | Folder Options.../Options > | About`; `more_options_submenu` asserts Folder Options left the submenu (7 items, starts Refresh/Open in Windows Explorer); `opens_from_more_direct` replaces the old Options > Folder Options route; `folder_options_import_layout` asserts 8 logical px between Quick access buttons; `kMenuTextLift` applies 1 logical px optical lift to flyout/modern labels/shortcuts. Flows `menus` 48/0, `folder_options` 54/0; renders `view_menu`, `sort_menu`, `more_menu`, `folder_options_general` inspected; 4x zoom Details text/icon centers aligned at y=351.5.
- Light Core Standard batch (pending): `settings.restore_tabs_default_on`; `filechange.mkdir_rmdir_attrs_and_drive_root`; `restore_tabs_disabled_lands_thispc`, `explicit_new_window_lands_thispc`, `inactive_tab_external_change_reloads_on_activate`; `settings_toggles_actions` (prefs card geometry + 40x20 switches + Desktop/Start Menu shortcut create/delete seams + restore-tabs persistence), `settings_dev_blocks_shortcuts_and_link`; shell probe expanded to full entry signature/order parity (`COLD 32 / WARM 32 / PROBE_OK`). DEV smoke external delete 3->2 without F5. Tests 360; targeted flows `settings` 31/0, `tabs` 25/0; UI_LINT 0; `settings` render inspected. Not covered here: real GUI installer flow/screenshot, real shortcut IShellLinkW writes on installed copy, dark About render.
- v0.1.56: dialog contours unified (`draw_diffuse_panel_shadow` for Folder Options/More columns/Settings-About), Settings renamed About + Daniel Khadour credit; repo AGENTS/playbook contour rule added; renders `settings`, `folder_options_general` inspected. Tests 358, flows 24/728/0.
- v0.1.54: adaptive context-menu direction/bar side (`open_up`), setup preserves disabled folder context verb across installs (`--no-folder-verb` path; verified registry key absent after install), diffuse downward shadow on command-bar flyouts (View/Sort/New/More). Flows 24/728/0, TEST_OK 358, UI_LINT 0; renders `view_menu`, `context_modern`.
- v0.1.53: classic context font role `menu_classic` (Segoe UI 12 regular) used by paint + width fit; stronger modern command-bar hover/pressed fill. Flows 24/728/0, TEST_OK 358, UI_LINT 0; visual zoom check pending live.
- v0.1.52: fixed real shell-notification crash (`SHCNRF_NewDelivery` + `SHChangeNotification_Lock/Unlock`; previous `SHNOTIFYSTRUCT` cast was invalid), refined menu shadows to 0-1px lateral spread + diffuse bottom; modern file curated order/width fixed + pinned `Show more options` when scrolling. Live: external delete 3->2 without F5; 12-cycle right-click/submenu stress smoke OK; probe COLD 32 / WARM 32 / PROBE_OK; flows 24/728/0, TEST_OK 358.
- v0.1.51: modern context menu content/width/pinned-footer follow-up: fixed 326 px modern width (no shell-driven grow), curated modern file verbs/ordering with legacy verbs under Show more options, `context.context_menu_modern_option` covers classic switch + modern background order/icons/Alt+Enter + bar Copy; pinned Show more options in tall modern menus; renders `context`, `context_modern`, `context_modern_bg` inspected. Flows 728, checks 358, probe COLD/WARM 32/32 PROBE_OK, live external-delete refresh verified.
- v0.1.49: `filechange.delete_parent`, `filechange.case_slash_and_subdir`, `filechange.rename_either_parent`, `filechange.update_dir_and_nonmatch` (pure shell-change -> active folder matcher); live production smoke (not harness): external `Remove-Item` in watched folder refreshed 3 -> 2 items without F5; cold/warm probe `scripts/shell_menu_probe.ps1` parity `COLD 32 / WARM 32 / PROBE_OK`; live cold production right-click on MP3 fixture displayed full shell list (WinRAR/LightCompressor/LightTaskMgr/Edit in Notepad/etc.). Context checks: `context_menu_modern_option` now also covers `Show more options` classic switch, modern background order/icons/Alt+Enter/no Give access, modern shortcut decoration; renders `context`, `context_modern`, `context_modern_bg` inspected with diffuse shadow/no scroll chevron. Flows 24/728/0. Not covered: LightTaskMgr shell specific delete, OS DWM popup shadow/acrylic.
- v0.1.48: `context.context_menu_modern_option` (More > Options > Windows 11 context menu toggle on/off persists in settings; modern 326 px menu with 32 px rows, 58 px command bar on cursor-near side, 5 buttons/hit, Copy action, background no bar; classic restores 278 px). Classic context metrics updated to 278 px min/6 px radius/24 px rows/7 px separators/no shortcuts/bold default Open; modern tokens + dark tokens. Renders `context_modern`, `context_modern_bg`, `context`, `context_modern@dark-96`, `context@dark-96` inspected clean. Flows 24/728/0. Not covered: real acrylic tint/DWM shadow, full third-party icons in fallback render.
- v0.1.47: shell menu helper lazy submenus + warm process reuse. Unit `shellmenu.submenu_request_roundtrip` + has_submenu/menu_index roundtrip; real fixture probe (not packaged) on MP3 with 31 top-level shell entries: cold 602 ms, warm reuse 90 ms, lazy WinRAR/LightCompressor/LightTaskMgr submenus 20-36 ms. Flows 24/727/0 unchanged. Not covered: end-to-end installed click timing, cold first-menu latency (still helper spawn + third-party DLL loads).
- v0.1.46: `fileops.rename_caret_home_end_delete`, `fileops.cursor_paste_deactivation` (I-beam query, empty clipboard disables Paste, external file clipboard enables it, deactivation closes menus), `fileops.multi_selection_enter_opens_all`, `menus.menu_animation_completion_tick` (final settled frame), `menus.group_none_ungroups` (+ radio state for active group + `(None)`), `tabs.tab_context_menu_actions` (right-click tab menu Close/Close others/Close right/Duplicate/Reopen), `quick_access.sidebar_non_quick_context` (sidebar Home gets Open/Properties not Restore), `quick_access.pinned_file_context_actions` (Copy path + Properties execute); dead LightCompressor Archive row removed; More menu pin toggle + dynamic width; `more_menu`/`submenu`/`folder` renders inspected clean. Flows 24/727/0. Not covered: Share real share-sheet, caret movement in address/search/picker fields.
- v0.1.45: `fileops.new_folder_inline_rename` (new folder enters rename), `fileops.rename_hidden_extension_preserved` (hidden `.ext` kept on commit), `fileops.rename_click_through_new_folder` (single click commits inline rename and selects the clicked item), `fileops.rename_shown_extension_base_only` (extensions shown: F2 selects base only, typing keeps suffix), `nav.explorer_more_shortcuts` (F3/F4/Alt+P/Alt+Shift+P/Ctrl+Shift+1..8/Ctrl+Shift+C/Ctrl+N), `tabs.tabs_middle_click_and_ctrl_tab` now also covers Ctrl+Shift+T reopen, `selection.space_toggles_item`; dirty-rect host paint/hover/caret invalidation + no per-paint relayout (DEV PrintWindow smoke only, harness render unchanged). Flows 24/719/0.
- v0.1.44: `nav.explorer_nav_shortcuts` (Up selects child, Backspace back, Alt+D address, Ctrl+E search), `tabs.tabs_middle_click_and_ctrl_tab` (Ctrl+Tab/Ctrl+Shift+Tab, middle-click tab close, middle-click sidebar/content folder opens new tab); flows 24/713/0.
- v0.1.43: `quick_access` 19/0 (pin appends end; drag default below pin and pin above defaults with insertion indicator; Esc cancels reorder; order persists reload; content drag-pin inserts at drop index and appends at end/empty; default unpin remembers removed + persists; restore known folder from Home/content Pin; pinned file context menu Open/Open file location/Unpin; pinned file click calls Platform::open_path seam; pinned folder click navigates + selected highlight; Open file location; unpin pinned file; unpin all defaults then sidebar Restore Quick access defaults in default order; Folder Options Restore Quick access defaults; validation prunes missing while keeping cloud pins); `content_view` 9/0 (single-column 64px row rects; metadata Type/Dimensions 1024 x 1024/Size/folder Date modified; thumbnails requested+cached; click selection; inline F2 rename; keyboard navigation; drag-pin armed/cancelled; always_show_icons suppresses thumbnails/requests); `folder_size` 16/0 adds keyboard-only More columns enable (Tab/Space/Tab to OK/Enter), Folder size after Size, header menu order Size -> Folder size -> Date created; renders `content_mixed_light-96.png` (single-column rows with real thumbnails/separators/Type+Dimensions/right Size/folder Date modified, selected row) + `content_light-96.png` (Documents files) + `columns_more_light-96.png` (native App-surface dialog with title/20px checkboxes/accent OK neutral Cancel) + `folder_size_menu_light-96.png` (Folder size right after Size, Details columns order) + `pin_drag_light-96.png` (drop insertion line under Quick rows + accent pane highlight) + `folder_options_general_light-96.png` (Quick access Restore button) inspected clean.
- v0.1.42: `pin_drag` 15/0 (drag threshold + sidebar highlight, drop pins file path/name persisted, known pins preserved, reload restore, duplicate ignored, multi-selection drag, folder drag, Esc/capture-loss cancel, external drop outside ignored/inside pins, sidebar right-click Unpin from Quick access, missing path pruned while known/OneDrive cloud pins survive, mixed local+OneDrive Explorer import + idempotence); render `pin_drag_light-96.png` inspected (sidebar accent highlight + "Pin to Quick access" hint; Details header closing separator), `thispc_light-96.png` inspected (no stray chevron; left-aligned "Devices and drives"), `details_columns_light-96.png` inspected (last Size column right separator).
- v0.1.40: `edit_context` 16/0 (`address_open_selected`, menu items/shortcuts/separators, empty-clipboard enablement, width-fits-shortcuts, paste replaces selection, cut/copy disabled without selection, address keyboard Ctrl+A/C/X + Shift+Insert + selection typing, search menu/keyboard/Select All/Cut, file-list Ctrl+C unaffected, rename right-click menu + keyboard, picker field menu + keyboard); `folder_size` 14/0 (hidden default zero requests, Details still zero, enable requests 7 folders + persists, pending `Calculating…`, ready `format_size`, repaint/scroll no re-request, failed `—`, single-source alignment, sort known first/unknown last + auto re-sort on arrival, navigation cancels pending and reuses ready cache, refresh clears cache, hide cancels pending and persists off). Renders `edit_menu_light-96.png` + `folder_size_light-96.png` inspected clean.
- v0.1.38 (source-added; build/flows/renders NOT RUN, unverified): `fileops` address-bar paste
  (`address_paste_ctrl_v`, `address_paste_shift_insert`,
  `address_paste_not_shadowed_by_file_clipboard`, `address_paste_context_menu`,
  `search_paste_ctrl_v`, `rename_paste_ctrl_v`); `folder_options`
  (`folder_options_fresh_state_sync` fresh pending matches real settings not all ticked,
  `folder_options_single_option_change`, `folder_options_import_layout`,
  `import_explorer_pins_merges` dedupe/persist/sidebar-immediate, `_idempotent`, `_empty`).
  UI: General tab new "Quick access" group + "Import pinned folders from Explorer" button +
  caption feedback; render `folder_options_general` unverified. Setup install/uninstall cleans
  stale `LightExplorerHook*.dll/.exe`; setup post-install runs `--import-explorer-pins`; setup
  taskbar replacement writes/removes pinned `.lnk` files directly and verifies.
- 0.1.37 v0.1.37 icon crispness: `icons` + `generic_fallback_icon_aa` (large icons .bin fallback vector icon has AA gradient/soft edges, no dark halo/jagged fill, distinct colors >=24) and `generic_fallback_icon_size_keyed` (Extra large 128px renders a larger crisp bitmap than 76px cached size). Render `large_generic` (folders + .bin/.dat/.unknown/.txt/.pdf/.md/.zip generic/typed fallbacks) inspected at light-96/144/200 and dark-96/144; `xl` light-96 inspected.
- 0.1.36 edge batch: `fileops` rename_async_pending_enum/partial_listed/rebound_same_file/target_identity (identity survives async rebuild index shift), navigate_same_path_cancels_rename, open_failure_error_dialog, paste_uses_external_clipboard, cut_cache_invalidated_by_external_clipboard; `state_machine` search_focus_owns_editing_keys, wheel_does_not_point_select, wheel_refreshes_hover, preview_focus_owns_keys, command_button_drag_off_cancels, menu_item_press_drag_off_cancels/release_activates, tab_close_press_drag_off_cancels; `tabs` tabs_overflow_fit_1200/640 + hit_mapping; `folder_options` modal_clears_ghost_hover, folder_options_nchittest_guard, settings_clears_ghost_hover, folder_options_typeahead_blocked, folder_options_navigation_closes_dialog, folder_options_hidden_reloads_inactive_tab, selection_snapshot_per_tab, inactive_rebuild_preserves_pending_select, open_own_window_consistent, apply_view_toggles/apply_compact_nav_height; `thispc_drive_card_no_stray_outline` (no-selection + blank-click C: card border pixels). New render `tabs_overflow` light-96 inspected; `thispc` light-96 inspected clean.
- 0.1.35 `state_machine` (22 checks; targeted 22/0): sidebar rows never overlap content viewport; double-click hover never selects / no hand cursor / no image actions; image selection drives `show_image_actions`; hover on another item keeps committed selection/actions; sidebar click resets selection/hover/armed state; stale mouse move after sidebar does nothing; single-click two-step hover (arm then select); first move after sidebar only arms; mouse leave/deactivate/view switch/new tab/activate tab reset hover/armed; navigation cancels marquee; zip actions follow committed selection only.
- 0.1.35 `folder_options` (36 checks; targeted 36/0): adds own-window folder click + Enter on selected folder via `open_new_window` seam with tab unchanged, Cancel discards pending, restart restores saved options, single-click hand cursor + arrow reset off items, title underline predicates. Renders light-96 inspected; dark-96/dark-144 Folder Options and `single_click_hover` (underlined selected item title + image actions) inspected. DEV smoke: double-click in own-window mode spawned a second cascaded window; secondary save preserves primary session via pure merge helper.
- 0.1.34 `folder_options` (28 checks; targeted run 28/0): More > Options > Folder Options... opens
  modal dialog (geometry/button order, clean Apply no-op, Cancel closes); tab switch General/View;
  Apply live effects: show hidden (probe visible, protected OS file still filtered), uncheck
  "Hide protected operating system files" (desktop.ini appears), hide extensions toggle
  (display_name), "Always show icons, never thumbnails" (zero thumbnail requests + empty cache),
  compact view (nav row height), item check boxes, full path title (`window_title`), settings.ini
  serialize/parse round-trip; single-click mode (hover selects without opening, plain click opens
  file, Ctrl+click extends, F2 rename still works); "Open each folder in its own window"
  (`open_new_window` seam, tab unchanged); Restore Defaults pending/applied; keyboard Tab/Enter
  tab switch, Space toggle, Esc cancels. Render screens `folder_options_general` /
  `folder_options_view` light-96 inspected (tabs, group boxes, radio/checkbox states, disabled
  Apply, Restore Defaults/OK/Apply/Cancel row). Real taskbar middle-click not automation-tested
  (Windows shell behavior; shortcut args verified in code).
- 0.1.32 `preview` additions (65 checks total): `preview_off_zero_work` (select/paint/window
  resize with Preview off -> requests 0, cache 0/bytes 0, pending 0, render count 0),
  `preview_on_lazy_request`/`preview_off_clears_state`/`preview_off_no_requests_after_toggle`/
  `preview_on_relazy_request`; raster `raster_initial_master_once`, `raster_drag_no_decode_storm`
  (8 divider moves + paint each -> request/render count stays 1, cached paint always available),
  `raster_window_resize_no_decode`; vector PDF debounce `vector_initial_render`,
  `vector_drag_zero_decode_cached_paint` (7 moves -> requests 1, settle pending, cached image),
  `vector_not_fired_before_settle`, `vector_single_refresh_after_settle` (count 2),
  `vector_same_size_no_extra_render`, `vector_window_resize_reuses_when_enough`,
  `vector_dpi_grow_schedules_debounce` (144 DPI 2880x1620 pane growth -> settle pending, no
  request yet), `vector_dpi_grow_one_highres_refresh` (count 3), `vector_shrink_reuses_highres`;
  arrows `preview_arrows_no_focus_underline` (clicked+focus, hover moved away: pixel rows below
  both chevrons == pane background, not focus border, selection/index preserved) +
  `preview_arrows_pressed_state_ok`.
- 0.1.31 `preview` (65 checks): resizable preview divider hit/drag grow-shrink/clamp min 220
  and content-half max/double-click reset 320/persist `preview_pane_width` at 96 DPI, persisted
  restore and DPI-scaled 144 geometry/clamps; multi-selection 3 files header
  `preview_header/prev/next/counter/area` geometry/hit, active index arrows/wrap, click-body
  focus + keyboard Left/Right preserve grid selection, selection change resets/hides header;
  async deferred preview pending/cancel on selection change/stale completion ignored/resolve
  cache hit/bounded cache <=16 entries & <=32 MB; 10 selected files only request active item;
  double-click Notes with 3 selected opens only `open:...Notes.txt` + collapses selection,
  Enter with multi-selection opens first selected; unsupported `.aep` resolves failure cache +
  paints no-crash; maximized 1920x1080@96 and 2880x1620@144 geometry/render/persist checks
  (max pane 640, min 220 scaled, content viewport no overlap, header/area inside pane, pixel
  render size, persisted preview_pane_width).
- Real-fixture preview harness (dev-only, `build\LightExplorerPreview.exe --fixtures
  build\qa\preview-fixtures --out build\qa\preview`): generates fixtures with
  `python scripts\make-preview-fixtures.py` (57 rows: 41 required, 14 corrupt/unsupported,
  2 optional); per-file kind/ok/dims/aspect/ms/sample-colour assertions + 900x1300 large decode
  sharpness checks + PNG/Office non-blank checks + Office/ZIP content assertions + 89 rendered
  preview-pane PNGs under `build\qa\preview\` at 1600x900 (pane 480), sidebar 275 and maximized
  1920x1080@96 / 2880x1620@144 (pane 600); matrix `required=41/41 corrupt=14/14 optional=2/2
  captures=89 capture_fails=0` (`PREVIEW_OK`). Covered: PNG/JPG/GIF/BMP/WEBP/TIFF/TGA/ICO,
  wide/tall/tiny letterbox, PDF + AI-as-PDF, AI XMP, PSD raw/RLE high-res, PSB RLE4, PSD legacy
  1033/thumb-only, EPS TIFF + EPSI hex, INDD/INDT XMP, TXT/MD/CSV/JSON/XML/INI/LOG, MP3 ID3
  art+tags (`sample_art.mp3 artwork`), WAV fallback no-art, Office native docx/xlsx/pptx + 3
  corrupt, ZIP sample/cbz/zipx/unicode_long/many(140)/encrypted/empty/zip64 + corrupt_zip,
  corrupt/truncated/huge/empty/skip fixtures. `COST_PROBE`: preview_off ws=21.0MiB priv=14.0MiB
  cpu=62ms requests=0 cache=0/0 pending=0; preview_on ws=76.1MiB priv=50.1MiB cpu=296ms
  requests=6 cache=6 bytes=5,477,682; preview_off_after requests_delta=0 cache=0 bytes=0
  pending=0 (ws=70.9MiB priv=44.9MiB, OS heap retains freed pages). Installed-Office shell probe:
  IShellItemImageFactory returns docx 99x128 and pptx 128x96, xlsx none on this PC (native OOXML
  used for higher-res docx/xlsx/pptx). Unverified on this machine: Adobe shell handlers and
  real INDD on an Adobe-installed PC (INDD path is XMP/embedded-JPEG best effort; PSD/PSB ZIP
  composite and CMYK/16-bit fall back to embedded thumbnail/shell); legacy .doc/.xls/.ppt/ODF
  shell path lacks valid legacy fixtures; docx embedded images/pptx charts/SmartArt/media not
  rendered natively; ZIP listing caps at 128 MB file size and 200 displayed entries (summary
  counts captured up to 2048 entries); encrypted entries are listed only.
- 0.1.14 caption checks (`theme`): `caption_rects_46x32`, `caption_flush_top_right` (y=0..32,
  close.right == width, max/min flush side-by-side, same top/bottom), `caption_hit_rects`
  (including top edge pixels); `caption_hover_{light,dark}_{96,144}` render-pixel checks:
  full-rect close hover `#C42B1C` touching top/right/bottom/left edges, outer top-right corner
  clipped (not red at corner arc), white X pixels; min/max hover neutral full rect all four
  corners + glyph pixels; maximized restore-pair glyph + square corner (red reaches w-1,0).
- 0.1.13/0.1.15 `columns` (43 checks = 14 per DPI at 96 / 144 / 192 = 100% / 150% / 200% +
  `layout_fresh_scales_with_ui_dpi`):
  fresh-launch first layout at default DPI-scaled 1220x780 matches relayout and a resize
  round-trip (full-width chrome/status/caption rects, command bar above status);
  `initial_main_window_placement` scales fresh sentinel placement by effective UI DPI and keeps
  saved physical placements; default explicit widths (Name 280 / Date modified 160 / Type 160 / Size 90 logical),
  header/cell same x/width, no auto-fill (last.right < pane.right, no hscroll), drag reorder
  Date modified after Type by id (widths unchanged), click-sort, hide/show Type by menu
  (order/widths unchanged, exact 15-item ColumnHeader menu incl. Default), divider drag resize
  changes only left column and shifts right columns, min clamp, Size Column to Fit includes
  sort indicator, Size All Columns to Fit includes the last column (no fill), Default (fit all
  columns) resets order/visibility and fits all, stored widths stable across relayout/refresh/
  view switch, narrow-window horizontal overflow (reserved vertical scrollbar + bottom
  hscroll track) where Shift+wheel shifts header and body rects together and back plus
  hold-click drag of the horizontal thumb to max/back, shutdown +
  fresh app reload preserves order/visibility/widths and alignment. Selection flow also checks
  vertical scrollbar hold-drag (thumb grab/capture, drag to max/top, track click pages and drag).
  Render `details_hscroll` (narrow window, Details view, vertical + horizontal overflow, selected
  row) checks clipped rows/cells, sticky header band and clean horizontal scrollbar band.
- 2026-12-29 real shell context menu seam (`context`): `shell_menu_items_icons_submenu` (fake
  IContextMenu entries rendered with classic metrics 24 px rows/239+ width, stripped & labels,
  separator, icon BGRA, nested ShellSub with enabled/disabled children, checked state, no
  "Show more options" wrapper), `background_shell_order_and_geometry` /
  `background_shell_submenu_invoke` (folder background shell entries ordered Customize this
  folder... | Paste, extensions | Give access to | New | Properties after our View/Sort/Group/
  Refresh prefix, 239 width, submenu invoke), `shell_menu_submenu_disabled_invoke` (hover opens
  submenu, disabled click ignored, enabled leaf invokes shell id 11 once), `shell_menu_leaf_invoke`
  (root leaf invokes id 7), `shell_menu_release_close_nav` (live shell session released on
  Escape/cancel and folder navigation), `dev_shell_fallback_builtin` (DEV/failed enumeration
  uses built-in items with no shell verb and no invoke).
- 0.1.13 delete flow rewrite (`delete` 7 checks; `fileops` delete checks):
  `delete_no_custom_overlay_state` (no in-app overlay/state), `delete_recycle_direct`
  (1 platform `delete_items`, item recycled, notice, undo), `delete_native_cancel_seam`
  (`fake.cancel_next_delete`, single call, item kept, neutral canceled notice),
  `delete_permanent_direct` (Shift+Delete, 1 call), `delete_folder_single_call` /
  `delete_multi_single_call` (single call each, cancel seam keeps items),
  `delete_failure_error_dialog` (single call, item kept, native error seam); `fileops`
  covers platform cancel seam + recycle + permanent + folder/multi no-overlay cancel.
- 0.1.12 top-chrome checks: `nav` known-folder breadcrumb (`Documents` single crumb, monitor
  icon rect before crumb, full `C: > Users > Alex > Projects` trail for other paths, address
  edit keeps full `C:\` text + empty crumbs), `disabled_actions_no_hover` (nothing selected:
  Cut/Copy/Rename/Share/Delete hit-test None and hover pixel stays `command_bar`; selected:
  Cut hit + hover pixel `cmd_hover`), `theme` `chrome_neutral_surfaces` (pure-white light
  fields, near-white command bar, neutral light/dark chrome, subtle `field_border`, dark
  neutral equivalents), `icon_font_face` (Segoe Fluent Icons / MDL2 fallback) +
  `fluent_glyph_codepoints` (all required E-codepoints), `icons` path requests now 3 incl.
  tab folder path + `tab_shell_folder_icon` rendered from FakeIconProvider cache, `fileops`
  `sort_view_always_visible` (no selection) and `extract_all_visible` (Extract all after
  View/before More, Sort/View visible, hidden after extraction).
- `nav`, `menus`, `tabs`, `selection`, `marquee`, `icons`, `theme`, `fileops`, `context`,
  `delete`, `settings`, `lightlink`.
- `core`/FakePlatform additions: `unique_copy_name` (free keeps name, `image - Copy.png`,
  `image - Copy (2).png`, case-insensitive, `.gitignore - Copy`, README no ext, folder
  `Folder - Copy`/`(2)`, `.env - Copy.local`, 255-unit long name); Fake copy/move same-folder
  `- Copy`/`- Copy (2)`, folder copy, same-folder cut no-op, destination collision rename;
  deterministic delete call counter / cancel-next / fail seams; `show_error_dialog` logs
  `error_dialog:title|message`.
- `context` additions: 24 px rows / 224 px tall fallback background menu, cursor anchor, bottom-right
  flip left+up, submenu attached at parent edge and top-aligned, flips left at right edge,
  switches with parent row, 300 px-high window clamps a tall submenu and wheel-scrolls it,
  Apps-key context menu anchored to selection + Up/Down/Right/Left/Esc navigation.
- `fileops` additions: same-folder paste creates `Welcome - Copy.txt` then `Welcome - Copy (2).txt`,
  folder copy `Projects - Copy`, paste into Projects collision renames, paste failure opens
  error dialog seam.
- `marquee` (36 checks): left-drag marquee + Ctrl/Shift additive/Esc restore/no marquee from
  item drag in Tiles/List/Details/Content/Medium icons, plus right-button hold/drag uses the
  same live marquee (`marquee_from_right`), right release opens the selected item context
  menu (or background menu for a plain right click), Esc cancels without opening a menu,
  Ctrl+right-drag is additive, right-press on an item stays the immediate item menu, and
  every view runs the right-drag release menu check.
- `menus`: View/Show/Sort/New/More/Options + DEV walls; More menu now ends with separator +
  `Settings` (gear icon, `MoreSettings`).
- `nav` (34 checks): adds sidebar resize: divider hit zone (wins over row/content edges),
  mouse capture, live drag relayout (pane/content/divider rects), release without row click,
  clamp 160..420 logical, double-click reset to 222, persistence through saved
  `nav_pane_width`.
- `theme` (20 checks): pure `make_theme(dark, accent)` derivation: white content/base, near-
  white accent-tinted chrome/command/status bands, accent-tinted selection/border, gray
  inactive, dark content/menu/accent, palette reacts to alternate accents,
  `system_accent_color()` non-zero; `title_follows_wallpaper_tint` (light 26/18/26% washed,
  dark 20/13/20% darkened left/center/right gradient, neutral nav chrome preserved, extreme
  black/white wallpapers keep title text readable); native flat flyout surfaces (`menu_native_surfaces`:
  light ~#FAFAFA/dark ~#2C2C2C, subtle hairline border, radius 5-6); rendered frame pixels
  (white content, derived bands, animated mid-frame menu, settled light menu panel, 1 px
  hairline outline contrast 8..40, small-radius corner pixel, derived selection fill, dark
  content); caption hit rects 46x32 logical, close rightmost, centered in 40 px strip,
  `hit_test` returns CaptionClose/CaptionMax/CaptionMin on centers.
- `context`: built-in fallback background menu exact sequence (View / Sort by / Group by /
  Refresh / sep / disabled Paste / sep / New / sep / Properties; Undo Delete Ctrl+Z only while
  undoable; Add a network location only on This PC), icon-less rows, 239x200 logical panel,
  slide animation; measured chrome geometry at 958 width (nav 197, address 202..730, search
  210, nav centers 28/76/124/172, command icon centers 123/172/220/268/316/364, Sort 415,
  View 502, More 599); UseCompactMode measured geometry (nav row 24 first center y=151, Tiles
  row 56, icon x=+6/center y=+24, text x=+56); fallback file context exact ordering for a text
  file (bold Open / Edit in Notepad / Open with > / sep / Compress to ZIP file / Copy as path
  / Share / Send to > / sep / Cut / Copy / sep / Create shortcut / sep / Delete / Rename / sep
  / Properties) with icon-less rows and 239 width;
  Open with > (Choose another app / Notepad) and Send to > (Desktop / Documents / Compressed
  (zipped) folder) submenus; Send to Desktop/Documents copy via platform seam; multi-select
  states (Open/Cut/Copy/Create shortcut/Delete/Copy as path/Share/Send to enabled,
  Rename/Properties disabled, no single-only entries) and multi-line Copy as path; folder
  verbs (Open in new tab/window, Pin to Quick access, no Open with/Edit in Notepad); archive
  verbs (Extract All... / Extract here) with extract-here platform seam; This PC drive guard
  (Cut/Copy/Create shortcut/Delete/Rename disabled, Properties enabled); real shell menu seam
  (fake IContextMenu entries with separator/icon/submenu/disabled/checked/invoke + DEV
  fallback); Undo Delete and network location; image verbs, rotate, DEV background wall,
  Share notice.
- `fileops` (47 checks): adds Explorer `- Copy` same-folder/collision/folder copy checks and
  paste-failure error dialog; context menu labels assert bold Open, Open with > and Send to >
  submenus, Edit in Notepad, Copy as path, Share, Cut/Copy, Create shortcut, Delete/Rename,
  Properties, absence of Show more options and Show in File Explorer; Open with > Choose
  another app logs `open_with`; Edit in Notepad logs `notepad`; Properties/delete/copy/etc.
  unchanged.
- `settings` (28 checks): More > Settings opens the modal overlay (blocks content clicks);
  Updates card Idle -> Checking (busy clicks ignored) -> Available v0.2.0 -> Downloading
  with progress 42% and Cancel visible -> keyboard Tab focus cycle + Enter cancels ->
  cancelled returns to Available -> retry download -> Installing -> Installed (`on_close_`
  restart request); Escape closes/reopen preserves Installed; fresh fixture covers HTTP 403
  check error + Retry, up-to-date, download SHA-256 error + Retry download, installer launch
  error + Retry install, installed without close callback; GitHub link click/Enter logs
  `url:https://github.com/LightSuite/LightExplorer`; keyboard focus cycle; Escape leaves the
  view untouched; DEV fixture shows disabled button, no requests, Idle state.
- `lightlink` (9 checks): `lightlink_tick` publishes key `explorer` fields `visible=1`,
  `folder_name=Documents` (basename only, not full path), `item_count=5`,
  `selected_count=1`, `view=Large icons`, `dark=0`; unchanged state skips within heartbeat
  and republishes on heartbeat; navigation updates folder/counts; view switch + hidden
  window updates `view`/`visible`; drive root folder `C:\`; This PC folder `This PC`;
  `show_window` command invokes callback and is drained; DEV publishes/polls nothing;
  `shutdown` clears the state.
- `nav`, `theme`, `tabs`, `selection`, `icons`: existing flows remain green (theme keeps
  native flyout surface/wallpaper tint checks).
- `icons`: path icon requests/dedup/cache/no re-request; folder previews + image thumbnail
  cache dedup.

## Renders (`--render build\qa\renders ...`)
- Primary light-96: `thispc`, `folder`, `view_menu`, `sort_menu`, `pictures_preview`,
  `new_menu` — `RENDER_OK images=6`.
- 0.1.31/0.1.32 preview extras: `preview_multi` (Documents 3 selected, `‹ › 2 / 3` header +
  Notes text preview), `preview_resized` (Pictures, pane dragged to 420, Beach image centered),
  `preview_clicked` (clicked focused › with hover moved away; only accent chevrons, no underline
  bars) inspected light-96 and `preview_clicked@dark-144` + `preview_multi@dark-144`, plus
  `pictures_preview` light-96 re-inspected; harness captures `pane_*` / `sidebar_*` /
  `large_*` for Office `sample_docx/xlsx/pptx` and ZIP `sample_zip/many_zip/...` inspected
  (readable document/table/slide, ZIP summary/tree rows/ellipsis/encrypted/empty/+N more,
  large 144 DPI crisp).
- `all` matrix: 24 PNGs (light/dark x 96/144) — `RENDER_OK images=24`.
- Extras: `pin_drag` (Details Documents, dragging Welcome.txt over sidebar: accent drop highlight + floating "Pin to Quick access" hint; light-96 inspected), `details`, `details_group`, `group_grid`, `context` (richer Win11 file menu),
  `context_bg` (empty-background Win11 context menu), `more_menu`,
  `show_sub`, `tiles`, `list`, `content`, `medium`, `small`, `xl`, `search`, `rename`,
  `home`, `marquee`, `caption_hover` (close), `caption_hover_min`, `caption_hover_max`,
  `caption_hover_restore` (maximized), `sidebar_resized`, `zip_actions` (Archive.zip selected:
  Sort/View + Extract all after View), `known_folder` (Documents: monitor > Documents),
  `details_columns` (Details header normal), `details_hover` (Date modified hover pill),
  `details_drag` (Date modified blue drag pill with chevron + insertion marker),
  `column_menu` (Win11 ColumnHeader popup), `columns_more` (More columns dialog with Folder path
  checked), `shell_context` (fake IContextMenu entries with icon/submenu/separator/disabled),
  and Settings/Updates states:
  `settings` (idle), `settings_checking`, `settings_uptodate`, `settings_available`,
  `settings_downloading` (42% progress + Cancel), `settings_error`, `settings_installed`;
  `folder_options_general` / `folder_options_view` (Folder Options dialog tabs, light-96 + dark-96/dark-144 inspected), `single_click_hover` (single-click point-to-select with underlined title + hand cursor state, light-96/dark-144 inspected).
  Selector supports `screen@variant` (e.g. `context_bg@dark-96`, `settings@dark-96`).
- Inspected 0.1.14 (targeted crops light/dark-96 + light-144): `caption_hover` (close red
  #C42B1C 46x32 flush top/right, outer top-right corner rounded clip, white X centered),
  `caption_hover_min`/`caption_hover_max` (neutral ~#E1E2E3 full 46x32 rect flush top, dark
  translucent-neutral rect, dark/light glyph centered), `caption_hover_restore` (restore pair
  two overlapping squares, maximized square corner), no gaps/insets around hover fills.
- Inspected 0.1.13 (targeted light-96 + dark-96): `details_columns` (explicit widths 280/160/
  160/90 logical, empty space right of last Size column — no auto-fill — thin 1 px separators,
  Name sort chevron, header/cell aligned), `details_hover` (Date modified rounded hover pill),
  `details_drag` (Date modified sorted, blue-tinted rounded pill with chevron + accent
  insertion marker), `column_menu` (cursor-anchored 240 px Win11 popup: Size Column to Fit /
  Size All Columns to Fit / Default (fit all columns) / sep / Name muted disabled checked /
  Date modified / Type / Size checked / Date created / Authors / Categories / Tags / Title /
  sep / More…), `columns_more` (compact More columns dialog: Folder path checked + File
  extension/Attributes unchecked, OK accent + Cancel), `details` light/dark (default 4 columns
  + details pane; horizontal scrollbar appears only when columns overflow), `shell_context`
  light/dark (fake shell IContextMenu popup: 24 px rows, 16 px icon at 10 px slot, text at
  36 px, chevron for nested submenu, disabled Cut muted, separator), `context` & `context_bg`
  fallback menus without Show more options; top-chrome renders folder/thispc/view_menu unchanged.
- Inspected 0.1.12 (targeted light-96 + dark-96): `folder` (C:\, disabled Cut/Copy/Rename/
  Share/Delete dimmed, neutral light nav row + near-white command bar + white bordered
  address/search, 12 px nav arrows, 16 px Fluent command glyphs, monitor > Windows (C:)),
  `thispc` (This PC: New disabled, Paste enabled, Cut/Copy/Rename/Share/Delete dimmed,
  monitor > This PC), `view_menu` (active View pill, Fluent Sort/View glyphs, menu intact),
  `zip_actions` (Archive.zip selected: Sort/View + Extract all between View and ..., enabled
  Cut/Copy/Rename/Share/Delete), `known_folder` (Documents: monitor > Documents, full path
  hidden in crumbs). No clipping/overlap/off-center glyphs found.
- Inspected 0.1.10 (targeted): `context` light-96 + dark-96 (238 px wide, 24 px rows, 36 px
  text start, 4 px padding/separator inset, neutral thin chevrons, bold Open, icon-less standard
  rows), `submenu_light-96` (`Send to >` attached to parent edge, top-aligned with hovered row,
  previous submenu replaced, soft shadow), `delete_confirm` light/dark-96 (historical:
  harness-only deterministic confirm model, removed in 0.1.13 in favor of the single native
  IFileOperation dialog), `details_light-96` and
  `folder_light-96` (Fluent Copy/Rename/Share toolbar glyphs, type column/details pane read
  `entry.type_name`).
- Inspected 0.1.9 (targeted): `context` light-96 + dark-96 (bold Open, text-only rows,
  accent submenu chevrons Open with/Send to, 19-item order including Show more options, soft
  shadow/hairline border), `settings` light-96 + dark-96 (idle), `settings_available`
  dark-96, `settings_downloading` light-96 (42% progress bar + Cancel), `settings_error`
  dark-96 (SHA-256 message in red), `settings_installed` light-96 (full bar + disabled
  Update installed).
- Inspected 0.1.4 (targeted light-96 + dark-96): folder, thispc, view_menu, sort_menu,
  more_menu, context_bg, pictures_preview light; folder, view_menu, context_bg dark.
  Palette is system-accent-tinted near-white/soft-dark; context menu is text-only; More
  dots are 3 px logical with 4 px gaps and optically centered.
- Inspected 0.1.6 (targeted): context_bg light-96 (measured panel 238x296: interior #F8F9F9,
  1 px border #E3E5E6 at x=278, soft 3 px shadow halo, ~2.5 px diagonal corner cut => 6 px
  radius; accent 8 px chevrons; disabled Paste / Undo Delete + Ctrl+Z), context_bg dark-96
  (interior #2C2D2E, 1 px border #3A3C3D), folder light-96, sidebar_resized light-96 (nav
  pane 322 px, divider/content shifted, pinned icons right-aligned).
- 0.1.5 inspected: context_bg light/dark-96 and view_menu light-96 (old 2 px outline/radius 11).
- 0.1.3 inspected: thispc + 144 DPI caption crop, caption_hover, folder light/dark,
  home folder previews, marquee, pictures preview light/dark, view/sort/new menus, details.
- Curated captures in `docs/screenshots/` (19 PNGs, 0.1.3) referenced from `README.md`.

## Real DEV smoke (v0.1.3, synthetic fixture tree + `scripts\make-fixtures.py` validated)
- Fixture generator ran clean into `build\qa\fixtures` (20 shortcut files, 12 photos + album,
  6 music + album folder, 13 docs + Archive, 19 mixed + 2 subfolders, 6-level deep, 300 mixed
  items + 20 folders, empty, hidden, folder previews).
- Same synthetic fixture set (neutral, no personal data) validated via
  `LightExplorer-DEV.exe --dev --path <folder>` with PrintWindow captures:
  - Startup 152-185 ms warm (first cold launch 835 ms); 07-many and `300 mixed items`
    158-172 ms with virtualized grid; clean `WM_CLOSE` exit 0; no DEV process left.
  - 01-shortcuts: all 18 `.lnk` + 2 `.url` show real target icons + shortcut arrows (fixed
    concurrent shell-call race by serializing shell_extract).
  - 02-photos: JPG/PNG/BMP/GIF/WEBP/TIFF real thumbnails with aspect fit + rounded corners;
    transparent PNG on white; folder preview `Vacation Album`.
  - 03-music: folder preview album art; MP3/M4A embedded album art thumbnails; FLAC/OGG/WAV
    shell music icons; Preview pane shows large album art for selected MP3.
  - 04-documents: real DOCX/XLSX/PPTX/PDF/ONE/RTF/JSON/XML/MD/CSV/TXT shell icons + Archive
    folder preview.
  - 05-mixed: zip/exe/dll/lnk/url/photo icons, hidden file excluded (20 visible), read-only,
    unicode + long-name ellipsis, subfolder previews.
  - 06-deep: nested folder preview; 07-many: 21 folders + 300-item subfolder virtualization;
    08-empty not captured (empty-state covered by flows); 10-folder-previews: Documents
    folder preview, Mixed folder preview, Photo folder preview, Plain Empty folder icon,
    cover.jpg thumbnail.
  - 09-hidden: default shows only `normal.txt`; real View > Show > Hidden items click shows
    `Hidden folder`, `hidden-file`, `normal` (3 items) with preview pane open.
  - Marquee drag on 10-folder-previews selects intersecting items with translucent blue rect;
    Ctrl-click multi-selection on 02-photos shows light-blue fills/borders and status summary.
  - Caption buttons verified in render at 96 and 144 DPI + real DEV captures.

## Not covered automatically / pending
- Real HKCU `--explorer-on/off` and setup install runtime: v0.1.39 delivery installed on this
  PC and verified `HKCU\Software\Classes\Directory\shell`/`Drive\shell`=`LightExplorer.Open`
  with commands pointing at the installed exe and folder ShellExecute opening LightExplorer
  (no Explorer window). Uninstall runtime and the fresh-profile `File Explorer.lnk` hijack
  branch (backup, rewrite, AUMID grouping) remain live-unverified on a clean Win11 PC; plan,
  backup/restore and FakePlatform seams are covered by `test_main`/flows. Restart/upgrade
  restore of a pre-existing taskbar Explorer pin is code-reviewed only. Setup shortcut
  creation/cleanup uses the tested shared spec list.
- Real-disk file operations, zip compress/extract (tar.exe), rotation and setup runtime need
  manual production verification; flows use FakePlatform.
- Real Recycle Bin restore (`Win32Platform::undo_delete` via IFileOperation on the Recycle
  Bin shell folder) and the real `rundll32 netplwiz.dll,AddNetPlaceRunDll` wizard were not
  executed in this pass; harness covers the FakePlatform seam, enabled/disabled state and
  command dispatch.
- Real-window DWM minimize/maximize/restore animation, close alpha fade and hover cursor
  (`IDC_SIZEWE`) were not captured from a live DEV window; verified by code + build only.
- Live real-shell `IContextMenu` is exercised in production probes (v0.1.29/v0.1.30 on
  F:\SoulseekQt\complete, right-click + hover + invoke), not in the windowless harness which
  uses the FakePlatform seam + DEV wall. Since 0.1.30 the real COM session runs in the hidden
  `--shell-menu-host` helper process (bounded tree serialized over pipes, helper killed on
  close/cancel/nav, fail-open built-in fallback, DEV blocked); probe confirmed main process
  stays at baseline modules/threads/handles and real InvokeCommand dialog ran in the helper.
  Automated coverage is the pure protocol round-trip/rejection tests + fake seam flows.
- Pinned taskbar identity grouping is verified live on the user's legacy pin (single icon,
  click minimizes/restores); automated coverage is the pure Taskband cache decision test,
  setup shortcut writing has no harness (manual property inspection). Jump-list tasks in
  implicit-identity mode (no SetAppID) were not visually inspected.
- Live GitHub update check/download/install (WinHTTP GET releases/latest, `%TEMP%\LightExplorer-update`,
  BCrypt SHA-256 sidecar verification, silent setup `--wait-pid ... --relaunch`, portable zip
  tar fallback) was not executed against the real network in this pass; pure parsing/
  version/checksum helpers are unit-tested and the UI state machine is covered with the
  FakePlatform pending-update seam. Setup `--wait-pid`/`--relaunch` compilation and flag
  parsing are covered by build only; live silent install waits for parent/UAT.
- Real LightLink file publishing under `%LOCALAPPDATA%\LightSuite\link\state\explorer.state`
  and `show_window` command consumption were not executed against a live LightSuite hub;
  FakePlatform covers publishing fields, dirty skip + heartbeat, command drain, DEV no-op
  and clear-on-exit. `shutdown` removes `explorer.state`; Suite also treats dead PIDs stale.
- Recursive search, Share flyout, general drag-and-drop file move/copy (v0.1.42 covers drag-to-pin
  only), zip browsing, Office New templates, marquee auto-scroll remain pending (`docs/pending.md`).
  OneDrive Quick access pin import is covered by core/FakePlatform seams and a read-only local
  shell probe (this PC currently has no linked OneDrive folder); non-hydrated OneDrive pins were
  not live-verified on a synced account. External WM_DROPFILES wiring is build/code-verified and
  `drop_external_paths_at` is flow-tested; real shell drag from Explorer was not live-driven.
- `expref/02_fixture_default.png` was not present in this environment; caption metrics were
  matched to the transcribed Win11 reference (46x32 hit rect, ~10 px glyphs, 1 px stroke).
- Dark-144 and several extra renders were generated in the matrix but not individually
  inspected.
