#pragma once

#include <cstdint>

// Centralized caret blink model shared by every in-window editable field (search, address/path
// edit, rename, picker file/folder field, future inputs). Respects the Windows caret blink time.
namespace core {

constexpr int kCaretBlinkFallbackMs = 530;

// raw_system_ms is GetCaretBlinkTime(): INFINITE (0xFFFFFFFF) means the caret stays solid
// (returns 0); 0/unavailable falls back to the default 530 ms; otherwise the user's value is
// respected (clamped to a sane positive range 50..10000 ms).
int caret_blink_interval_ms(uint32_t raw_system_ms);
// Visible solid for the first interval after focus/typing, then off/on alternating.
bool caret_visible_at(uint64_t now_ms, uint64_t epoch_ms, int blink_ms);
// The next time the caret phase changes (for timer scheduling / tests).
uint64_t caret_next_toggle_ms(uint64_t now_ms, uint64_t epoch_ms, int blink_ms);

}  // namespace core
