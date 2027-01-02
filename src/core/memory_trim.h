#pragma once

#include <cstdint>

// Pure idle-memory trim policy shared by the window timer and tests. Win32-free.
namespace core {

// Hidden/minimized windows trim after 3 s of quiet; visible windows only after 15 s without
// user activity. Consecutive trims are at least 30 s apart. Only working-set/heap pages are
// released; all caches and app state stay intact and pages fault back in on demand.
constexpr uint64_t kIdleTrimHiddenQuietMs = 3000;
constexpr uint64_t kIdleTrimVisibleQuietMs = 15000;
constexpr uint64_t kIdleTrimMinIntervalMs = 30000;

// True when the process heap/working set should be compacted now. `busy` covers pending
// enumeration/search/preview/thumbnail/folder-size work, transient paints/animations,
// shell-refresh timers, open overlays and streaming terminal output.
bool should_trim_idle(uint64_t now_ms, uint64_t last_activity_ms, uint64_t last_trim_ms, bool hidden,
                      bool busy);

}  // namespace core
