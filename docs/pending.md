# LightExplorer — Pending / Known Gaps

- Global file-dialog injection (`LightExplorerHook` host/DLL, setup option, `--hook-*`) was removed in v0.1.18 after live testing failed in Windows 11 Notepad (no dialog), Paint/Windows Media Player/other apps (native dialog) while VSCode only intercepted in controlled runs. Research/findings: no supported Windows API replaces third-party file dialogs globally; alternatives are Windhawk-style process injector with per-process targeting, HKCU COM CLSID shim (`IFileDialog` only, elevated excluded), or hiding native `#32770` dialog with own picker (limited); x64 only, AppContainer/PickerHost/WinRT broker pickers and elevated apps need native fallback. Any future attempt must be a new opt-in experiment with fail-open recovery and must never touch shell/Start/Search hosts. The picker window itself remains available through `--pick-folder <out>` / `--pick-files <out>`.

- Shell `IContextMenu` integration: the in-app Win11-style context menu covers common verbs
  (Open, Open with, Cut, Copy, Rename, Delete, Show in File Explorer, Properties, image
  actions); third-party shell extensions and "Send to" are not exposed.
- Context menu vs real Win11 (Daniel feedback 2026-12-29, refs `docs/ui-ref/explorer-context-menu-win11.png`
  vs `lightexplorer-context-menu.png`): Win11 looks slightly taller (ours a few px squashed)
  and our hover fill is more rounded than Win11's tighter corner. Measure/recheck text size,
  row rhythm, separator gap and hover radius at 100% DPI; do not hand-copy pixel by pixel —
  prefer native shell menu rendering/theme where possible.
- Share button shows an in-app notice; the Windows share flyout is not wired.
- Drag & drop and browsing inside zip archives are not wired (`Compressed (zipped) Folder`,
  More > Compress to ZIP file and Extract all use `tar.exe` + the fake seam; real-disk
  compress/extract still needs manual verification).
- `LightCompressor Archive` is shown disabled until a LightCompressor CLI contract exists.
- New menu Office rows (Access/Word/PowerPoint/Excel) are shown disabled with their icons;
  real ShellNew template creation is not implemented.
- Options submenu adds a chevron where a reference capture showed none, and context menus are
  a curated common-verb subset rather than the full shell/third-party menu.
- Network and Recycle Bin nav entries open the corresponding Windows shell folders
  (`shell:NetworkPlacesFolder`, `shell:RecycleBinFolder`) instead of an internal view.
- Marquee selection does not auto-scroll when dragging past the viewport edge; wheel and
  keyboard scrolling remain available.
- Music Preview pane shows embedded/folder album art for MP3/M4A; title/artist/album tag
  metadata is not parsed and FLAC/OGG/WAV have no thumbnail provider (music-note icon shown).
- Production HKCU toggles (`--explorer-on` / `--explorer-off` and the `LightExplorer (ON/OFF)`
  Start Menu shortcuts) were covered through FakePlatform + shared shortcut-spec tests and
  DEV-block CLI smoke (exit 3), not executed against real HKCU; verify once in the parent
  delivery pass. Setup install/uninstall runtime is likewise reserved for delivery.
- Real-disk file operations, zip compress/extract (tar.exe) and setup runtime should be
  confirmed in a manual pass; automated flows use the fake platform seam.
- The reference screenshot `expref/02_fixture_default.png` was absent in this environment;
  caption geometry/strokes follow the transcribed Win11 metrics (46x32 hit rect, ~10 px
  glyphs, 1 px scaled stroke, `#C42B1C` close hover).
- Visual QA in 0.1.3 covered light-96 primary + extras and real DEV captures on the fixture
  tree (01..10); the dark/144 matrix was rendered OK but not every extra image was
  individually inspected.
- 0.1.4 visual QA was targeted (light-96 + dark-96: folder, thispc, view_menu, sort_menu,
  more_menu, context_bg, pictures_preview) rather than the full 24-image matrix; menu open
  animations were verified by state/clock checks plus a mid-animation rendered frame, not
  by a timed screen recording. Palette follows the machine's live system accent at runtime;
  accent change reactions rely on WM_SETTINGCHANGE / WM_DWMCOLORIZATIONCOLORCHANGED.
- 0.1.5 menu contour tuning was verified on context_bg light-96/dark-96 and view_menu light-96
  only; 144 DPI/full-matrix menu renders were not repeated.
