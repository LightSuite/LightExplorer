# Security

LightExplorer is a local-only file manager:

- No telemetry, no network requests, no updater.
- Settings live in `%LOCALAPPDATA%\LightExplorer\settings.ini` (DEV: `LightExplorer-DEV`).
- DEV builds (`LightExplorer-DEV.exe` or `--dev`) keep an isolated data directory, AUMID,
  mutex and window class, fail closed when isolation cannot be proven or when elevated, and
  block global side effects (wallpaper changes, archive tooling, sharing).
- Delete always asks for confirmation and defaults to the Recycle Bin. Permanent delete
  (Shift+Delete) uses its own explicit confirmation.
- File paths are passed to shell APIs as data only; no shell/command-line interpolation.
- The test/render harness uses in-memory fake filesystems and never touches real user files.
