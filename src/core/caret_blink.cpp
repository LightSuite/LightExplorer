#include "core/caret_blink.h"

#include <algorithm>

namespace core {

int caret_blink_interval_ms(uint32_t raw_system_ms)
{
    if (raw_system_ms == 0xFFFFFFFFu)  // INFINITE: no blink, caret stays solid
        return 0;
    if (raw_system_ms == 0)
        return kCaretBlinkFallbackMs;
    return static_cast<int>(std::clamp<uint32_t>(raw_system_ms, 50u, 10000u));
}

bool caret_visible_at(uint64_t now_ms, uint64_t epoch_ms, int blink_ms)
{
    if (blink_ms <= 0)
        return true;
    const uint64_t elapsed = now_ms >= epoch_ms ? now_ms - epoch_ms : 0;
    return ((elapsed / static_cast<uint64_t>(blink_ms)) % 2u) == 0u;
}

uint64_t caret_next_toggle_ms(uint64_t now_ms, uint64_t epoch_ms, int blink_ms)
{
    if (blink_ms <= 0)
        return 0;
    const uint64_t elapsed = now_ms >= epoch_ms ? now_ms - epoch_ms : 0;
    const uint64_t phase = elapsed / static_cast<uint64_t>(blink_ms);
    return epoch_ms + (phase + 1) * static_cast<uint64_t>(blink_ms);
}

}  // namespace core
