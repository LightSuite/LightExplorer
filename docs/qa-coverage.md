# LightExplorer — QA Coverage

Reference map of automated checks. `PASS` means the check ran and passed in
`build\LightExplorer-tests.exe` or `build\LightExplorerRender.exe` (2026-12-29, v0.1.6
native Win11 context menu surface/items, resizable nav pane, window/menu animations).

## Pure core + FakePlatform (`build\LightExplorer-tests.exe`, marker `TEST_OK 203 checks`)
- Identity and DEV fail-closed validation (production/DEV identity, exe-name DEV, isolated data
  dir valid/invalid cases).
- Path/type helpers (incl. `is_audio_file`), formatting (size, capacity, item/selection
  summary, drive labels).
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
- Natural sort, folders-first, Size/Date desc, filter, grouping by Name/Type/Size/Date.
- New-item names (folder/text/bitmap/shortcut/tabs), selection math.
- Settings round-trip + clamping: includes `show_nav_pane`, `compact_view`,
  `item_check_boxes`, `nav_pane_width` (160..420 clamp, legacy `nav_width` key read),
  reference defaults (Tiles, 222 nav, 275 pane).
- FakePlatform: fixture counts (16/17), drives, preview text, folder/text/bitmap/shortcut/
  zip creation, copy/move/recycle/permanent delete (+ undo of last recycle delete),
  clipboard files + text, DEV-blocked background/integration/run-as-admin, integration
  on/off, sync enum, 4:3 thumbnails, archive logs (compress/extract, new window, folder
  options, add network location).

## Windowless harness flows (`--flows build\qa\flows`, `FLOWS_DONE flows=9 checks=209 failures=0`)
- `nav`, `menus`, `tabs`, `selection`, `marquee`, `icons`, `theme`, `fileops`, `context`
  (0.1.6 adds nav-divider drag/clamp/reset/persist checks to `nav`, native menu surface/
  radius/outline plus wallpaper tint checks to `theme`, and Undo Delete / network-location
  checks to `context`).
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
- `menus` (36 checks): adds `menu_open_animates` (150 ms duration, slide-up, fade, no scale),
  `menu_animation_settles` (injected clock past duration), `submenu_animates_from_parent`
  (rightward slide), and `view_menu_escape` clears animating menus. All existing View/Show/
  Sort/New/More/Options/DEV checks still pass.
- `context` (14 checks): `background_context_win11_layout` for the empty-background folder
  menu: exact 11-row Win11 sequence (View / Sort by / Group by / Refresh / sep / disabled
  Paste / sep / Undo Delete (`Ctrl+Z`, disabled until a delete) / sep / Add a network
  location / sep / Properties), icon-less rows, 238x296 logical panel (24 px text start,
  16 px sep inset, 8/8 pad), context scale+slide animation state; `background_add_network_
  location` logs the shell seam; delete-to-Recycle-Bin then Undo Delete enabled -> restore
  (file back, ops log) -> disabled after undo; existing image verbs, rotate, DEV wall,
  background, Share pass.
- `marquee`: drag from empty content starts marquee + visible rect, live selection of
  intersecting items, release ends/keeps selection, Ctrl/Shift additive, Esc cancels/restores,
  no marquee on item drag, works in Tiles/List/Details/Content/Medium.
- `icons`: path icon requests/dedup/cache/no re-request; folder previews + image thumbnail
  cache dedup.

## Renders (`--render build\qa\renders ...`)
- Primary light-96: `thispc`, `folder`, `view_menu`, `sort_menu`, `pictures_preview`,
  `new_menu` — `RENDER_OK images=6`.
- `all` matrix: 24 PNGs (light/dark x 96/144) — `RENDER_OK images=24`.
- Extras: `details`, `details_group`, `group_grid`, `context`, `context_bg` (empty-background
  Win11 context menu), `delete_confirm`, `more_menu`, `show_sub`, `tiles`, `list`, `content`,
  `medium`, `small`, `xl`, `search`, `rename`, `home`, `marquee`, `caption_hover` (close red
  hover + white X), `sidebar_resized` (nav pane dragged to 322 logical px). Selector supports
  `screen@variant` (e.g. `context_bg@dark-96`).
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
- Recursive search, shell `IContextMenu`, Share flyout, drag & drop, zip browsing, Office New
  templates, marquee auto-scroll remain pending (`docs/pending.md`).
- `expref/02_fixture_default.png` was not present in this environment; caption metrics were
  matched to the transcribed Win11 reference (46x32 hit rect, ~10 px glyphs, 1 px stroke).
- Dark-144 and several extra renders were generated in the matrix but not individually
  inspected.
