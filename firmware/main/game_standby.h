#pragma once
#include <stdint.h>

// The only clock that advances the guest is still tp_session_millisecond().
// This policy just coalesces the waits between slices of quiet, dark gameplay.
struct GameStandby {
    static constexpr unsigned QuietMs = 1500;
    static constexpr unsigned BatchMs = 32;
    unsigned quiet = 0;
    bool active() const { return quiet == QuietMs; }

    void update(bool nativeOff, bool busy, const int16_t *pcm, unsigned samples) {
        if (!nativeOff || busy) return reset();
        for (unsigned i=0; i<samples; ++i)
            if (pcm[i]) return reset();
        if (quiet < QuietMs) ++quiet;
    }
    void reset() { quiet=0; }

    // Never sleep with outstanding ticks. Preserve fractional time by leaving
    // the existing absolute deadline alone, including on early GPIO wakeup.
    bool canWait(int64_t now, int64_t next) const {
        return active() && next>now && next-now<=1000;
    }
};
