#pragma once
// Which key bytes from the ThinkNode M9's keyboard controller are new presses.
// Ported from camillia-mt's m9_key_guard.h (itself from wadamesh's M9KeyGuard.h).
//
// The controller scans its matrix every 10 ms with no debounce and latches a
// key byte on every released-to-pressed edge, so one press can arrive twice:
//  - a read soon after a key can return it again before the controller has
//    cleared its one slot;
//  - a slow key that chatters as it comes up is a second edge, roughly one
//    hold time (100-250 ms) later.
//
// Nothing on the wire says when a key went up, so the guard goes by time:
//  - The same printable character again within the window is the same press.
//    The window is three fifths of the typing pace (the smoothed gap between
//    two different characters), clamped to 70-150 ms; 150 until a pace is known.
//    A double typed on purpose ("ll") comes about one keystroke apart, longer
//    than chatter at any pace. Pauses longer than twice the pace count as
//    twice the pace, so they barely move the window.
//  - Arrows, Delete, Enter and Back keep a flat 70 ms so quick list steps land.
//  - The dedicated buttons (0x81-0x85) take 250 ms: big, slow presses that
//    chatter well after they go down.

#include <cstdint>

struct M9KeyGuard {
    uint8_t lastKey = 0;
    uint32_t lastMs = 0;
    uint32_t paceMs = 0;   // smoothed gap between two different characters; 0 = unknown
};

constexpr uint32_t kM9GuardMinMs = 70;
constexpr uint32_t kM9GuardMaxMs = 150;
constexpr uint32_t kM9GuardDefaultMs = 150;
constexpr uint32_t kM9GuardNavMs = 250;
constexpr uint32_t kM9PaceIdleMs = 1500;    // a longer gap is a pause, not the pace
constexpr uint32_t kM9PacePauseRatio = 2;   // a gap counts as at most this many paces

inline bool m9KeyIsChar(uint8_t key) { return key >= 0x20 && key <= 0x7E; }
inline bool m9KeyIsNavButton(uint8_t key) { return key >= 0x81 && key <= 0x85; }

inline uint32_t m9KeyGuardWindow(const M9KeyGuard &g) {
    if (!g.paceMs) return kM9GuardDefaultMs;
    uint32_t w = g.paceMs * 3 / 5;
    if (w < kM9GuardMinMs) w = kM9GuardMinMs;
    if (w > kM9GuardMaxMs) w = kM9GuardMaxMs;
    return w;
}

// True when `key`, read at `nowMs`, is a new press. A dropped repeat does not
// move the timing, so a run of bounces cannot stretch the window.
inline bool m9KeyGuardAccept(M9KeyGuard &g, uint8_t key, uint32_t nowMs) {
    const uint32_t gap = nowMs - g.lastMs;
    if (g.lastKey && key == g.lastKey) {
        const uint32_t window = m9KeyIsChar(key)        ? m9KeyGuardWindow(g)
                                : m9KeyIsNavButton(key) ? kM9GuardNavMs
                                                        : kM9GuardMinMs;
        if (gap < window) return false;
    } else if (g.lastKey && m9KeyIsChar(key) && m9KeyIsChar(g.lastKey) && gap < kM9PaceIdleMs) {
        if (!g.paceMs) {
            g.paceMs = gap;
        } else {
            const uint32_t cap = g.paceMs * kM9PacePauseRatio;
            const uint32_t step = gap < cap ? gap : cap;
            g.paceMs = (g.paceMs * 3 + step) / 4;
        }
    }
    g.lastKey = key;
    g.lastMs = nowMs;
    return true;
}
