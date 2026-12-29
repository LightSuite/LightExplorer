# LightExplorer — QA Coverage

Reference map of automated checks. `PASS` means the check ran and passed in
`build\LightExplorer-tests.exe` or `build\LightExplorerRender.exe` (2026-12-29, v0.1.14 Lote 1:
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

## Pure core + FakePlatform (`build\LightExplorer-tests.exe`, marker `TEST_OK 241 checks`)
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
- Setup shortcut specs: exactly 3 Start Menu shortcuts (`LightExplorer.lnk`, `LightExplorer
  (ON).lnk` -> `--explorer-on`, `LightExplorer (OFF).lnk` -> `--explorer-off`, empty args for
  main) + Desktop `LightExplorer.lnk`; the same list drives setup creation and uninstall
  cleanup.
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

## Windowless harness flows (`--flows build\qa\flows`, `FLOWS_DONE flows=13 checks=344 failures=0`)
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
  hscroll track) where Shift+wheel shifts header and body rects together and back, shutdown +
  fresh app reload preserves order/visibility/widths and alignment.
- 2026-12-29 real shell context menu seam (`context`): `shell_menu_items_icons_submenu` (fake
  IContextMenu entries rendered with classic metrics 24 px rows/239+ width, stripped & labels,
  separator, icon BGRA, nested ShellSub with enabled/disabled children, checked state, no
  "Show more options" wrapper), `background_shell_order_and_geometry` /
  `background_shell_submenu_invoke` (folder background shell entries ordered Customize this
  folder... | Paste, extensions | Give access to | New | Properties after our View/Sort/Group/
  Refresh prefix, 239 width, submenu invoke), `shell_menu_submenu_disabled_invoke` (hover opens
  submenu, disabled click ignored, enabled leaf invokes shell id 11 once), `shell_menu_leaf_invoke`
  (root leaf invokes id 7), `dev_shell_fallback_builtin` (DEV/failed enumeration uses built-in
  items with no shell verb and no invoke).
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
- `all` matrix: 24 PNGs (light/dark x 96/144) — `RENDER_OK images=24`.
- Extras: `details`, `details_group`, `group_grid`, `context` (richer Win11 file menu),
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
  `settings_downloading` (42% progress + Cancel), `settings_error`, `settings_installed`.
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
- Real HKCU `--explorer-on/off` and setup install/uninstall runtime were not executed in this
  pass (DEV walls; never touch real HKCU in tests). CLI parsing/conflict/DEV/error paths and
  idempotent FakePlatform flows are covered by `test_main`; production registry write is code
  reviewed only. Setup shortcut creation/cleanup uses the tested shared spec list.
- Real-disk file operations, zip compress/extract (tar.exe), rotation and setup runtime need
  manual production verification; flows use FakePlatform.
- Real Recycle Bin restore (`Win32Platform::undo_delete` via IFileOperation on the Recycle
  Bin shell folder) and the real `rundll32 netplwiz.dll,AddNetPlaceRunDll` wizard were not
  executed in this pass; harness covers the FakePlatform seam, enabled/disabled state and
  command dispatch.
- Real-window DWM minimize/maximize/restore animation, close alpha fade and hover cursor
  (`IDC_SIZEWE`) were not captured from a live DEV window; verified by code + build only.
- Live real-shell `IContextMenu` enumeration/invoke (QueryContextMenu bounded tree, submenu
  `MFT_*` items, HBITMAP icon conversion, third-party shell extensions like WinRAR/7-Zip/VS
  Code) was not executed against the real shell in this pass: the harness uses the
  FakePlatform fake-list seam + DEV wall. Code is STA COM on the UI thread, bounds items/depth,
  releases interfaces on all paths, falls back to built-in items, and refuses in DEV.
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
- Recursive search, Share flyout, drag & drop, zip browsing, Office New templates, marquee
  auto-scroll remain pending (`docs/pending.md`).
- `expref/02_fixture_default.png` was not present in this environment; caption metrics were
  matched to the transcribed Win11 reference (46x32 hit rect, ~10 px glyphs, 1 px stroke).
- Dark-144 and several extra renders were generated in the matrix but not individually
  inspected.
