#pragma once
#include "boot_frame.h"
#include "session.h"

typedef struct TpBootProbe {
    char frame[65];
    uint32_t cycles, pc, writes, gram, pcm;
} TpBootProbe;

static inline uint32_t tp_boot_hash(uint32_t hash, const void *input, size_t bytes)
{
    const uint8_t *data = (const uint8_t *)input;
    while (bytes--) hash = (hash ^ *data++) * 16777619u;
    return hash;
}

// The caller owns a freshly opened session with no player save or peripherals.
// Run exactly the interval used by the browser's reference and boot workers.
static inline bool tp_compare_boot(TpSession *probe, const TpBootProbe *expected,
    bool (*advance)(TpSession *, uint8_t), void (*yield_task)(void),
    bool (*frame_digest)(TpSession *, uint8_t *))
{
    uint32_t pcm = 2166136261u;
    TpMachineProfile profile = tp_session_profile(probe);
    for (unsigned ms = 0; ms < tp_boot_frame_ms(profile); ++ms) {
        if (!advance(probe, 0)) return false;
        pcm = tp_boot_hash(pcm, tp_session_pcm(probe), 48 * sizeof(int16_t));
        if ((ms & 15u) == 15u && yield_task) yield_task();
    }
    if (profile != TP_MACHINE_TAMAGO) {
        Emu *e = tp_session_machine(probe);
        uint32_t gram = tp_boot_hash(2166136261u, tp_session_pixels(probe), 128 * 128 * sizeof(uint16_t));
        if (!e || e->cycles != expected->cycles || e->pc != expected->pc ||
            e->lcd_writes != expected->writes || gram != expected->gram || pcm != expected->pcm) return false;
    }
    uint8_t digest[32];
    if (!frame_digest(probe, digest)) return false;
    const char *digits = "0123456789abcdef";
    for (unsigned i = 0; i < sizeof digest; ++i)
        if (expected->frame[2*i] != digits[digest[i] >> 4] ||
            expected->frame[2*i+1] != digits[digest[i] & 15]) return false;
    return true;
}
