#include <string.h>
#include "core.h"

enum {
    CLOCK_HZ = 4000000, CLOCKS_PER_MS = CLOCK_HZ / 1000,
    FRAME_CLOCKS = 66666, HALF_CLOCKS = CLOCK_HZ / 2,
    UNITS = 2048, SAMPLE_WIDTH = 250
};

/* Both programmable periods are exact in this time base. At 32768 Hz
 * there are 15625/128 CPU clocks per tick, or 15625/2048 with x16 on. */
static uint64_t period(const tg_state *s, unsigned timer)
{
    unsigned reg = timer ? 0x34 : 0x32;
    uint32_t reload = s->io[reg] | (s->io[reg + 1] << 8);
    uint32_t ticks = 65536u - reload;
    if (ticks < 16) ticks = 16;
    uint32_t scale = timer == 0 ? UNITS / 2 :
                     (s->io[0x30] & 1) ? 15625 : 15625 * 16;
    return (uint64_t)ticks * scale;
}

void tg_reload(tg_state *s, unsigned timer)
{
    unsigned mode = timer ? s->io[0x31] & 15 : s->io[0x31] >> 4;
    s->timer[timer] = mode == 2 ? period(s, timer) : 0;
}

void tg_request(tg_state *s, unsigned irq)
{
    unsigned offset = irq >> 3;
    unsigned bit = 0x80u >> (irq & 7);
    if (s->io[0x70 + offset] & bit) {
        s->io[0x73 + offset] |= bit;
    }
}

static void interrupts(tg_machine *m)
{
    tg_state *s = &m->s;
    if (s->cpu.sleeping == 2) return;
    if (s->nmi) {
        s->nmi = 0;
        tg_interrupt(m, 0xfffa, 0);
        return;
    }
    unsigned pending = (s->io[0x73] << 8) | s->io[0x74];
    if (!pending) return;
    s->cpu.sleeping = 0;
    if (s->cpu.p & P_I) return;
    for (unsigned i = 0; i < 16; ++i) {
        if (pending & (0x8000u >> i)) {
            tg_interrupt(m, (uint16_t)(0xffc0 + 2*i), 0);
            return;
        }
    }
}

static void timer_advance(tg_state *s, unsigned timer, unsigned clocks)
{
    uint64_t left = s->timer[timer];
    if (!left) return;
    uint32_t elapsed = clocks * UNITS;
    if (elapsed >= left) {
        tg_request(s, timer ? 12 : 0);
        uint64_t next = period(s, timer);
        /* left <= elapsed here, so the difference fits in 32 bits.
         * event_budget rounds the deadline up by less than one clock,
         * and the final instruction can add at most six more. Even a
         * restored one-unit deadline overshoots by less than the
         * shortest possible reload period of eight clocks. */
        uint32_t excess = elapsed - (uint32_t)left;
        s->timer[timer] = next - excess;
    } else {
        s->timer[timer] = left - elapsed;
    }
}

static unsigned event_budget(const tg_state *s, unsigned budget)
{
    if (s->frame_left < budget) budget = s->frame_left;
    if (s->half_left < budget) budget = s->half_left;
    for (unsigned n = 0; n < 2; ++n) {
        if (s->timer[n] && s->timer[n] < budget * UNITS)
            budget = ((uint32_t)s->timer[n] + UNITS - 1) / UNITS;
    }
    return budget;
}

/* A third of a CPU clock is the common time unit for the DAC and 48 kHz
 * sampler. Carry unfinished windows, including any instruction overshoot,
 * across calls. This also keeps the filter running when PCM is discarded. */
static unsigned audio(tg_state *s, unsigned clocks, int16_t *pcm, unsigned count)
{
    int dac = (s->io[0x65] & 2) ? (int)(s->io[0x60] ^ 128) - 128 : 0;
    unsigned units = 3 * clocks;
    while (units) {
        unsigned span = SAMPLE_WIDTH - s->sample_phase;
        if (span > units) span = units;
        s->area += dac * (int)span;
        units -= span;
        s->sample_phase += span;
        if (s->sample_phase == SAMPLE_WIDTH) {
            int scaled = s->area * 256 / SAMPLE_WIDTH;
            int low = s->lowpass + (scaled - s->lowpass) / 2;
            int high = low - s->lowpass + s->highpass * 127 / 128;
            s->lowpass = low;
            s->highpass = high;
            s->area = 0;
            s->sample_phase = 0;
            if (high > 32767) high = 32767;
            if (high < -32768) high = -32768;
            if (pcm && count < 48) pcm[count] = (int16_t)high;
            ++count;
        }
    }
    return count;
}

/* A write to an oscillator, sleep or DAC register takes effect at the
 * start of its instruction. Earlier instructions are strictly before the
 * next event, so their clocks can be settled without dispatching an IRQ. */
static unsigned settle(tg_state *s, unsigned clocks, int16_t *pcm, unsigned samples)
{
    s->cpu.cycles += clocks;
    timer_advance(s, 0, clocks);
    timer_advance(s, 1, clocks);
    return audio(s, clocks, pcm, samples);
}

int tg_tick(tg_machine *m, uint8_t keys, int16_t pcm[48])
{
    if (!m || !m->rom || m->s.cpu.fault) return -1;
    m->eeprom_written = 0;
    tg_state *s = &m->s;
    int latch = !s->target;
    keys &= 7;
    if (keys != s->keys) s->awake_until = s->cpu.cycles + CLOCK_HZ;
    if (s->awake_until > s->cpu.cycles && s->awake_until < s->target + CLOCKS_PER_MS)
        s->awake_until = s->target + CLOCKS_PER_MS;
    s->keys = keys;
    if (s->cpu.sleeping && keys && (s->io[7] & 1)) {
        s->cpu.sleeping = 0;
        s->io[8] |= 1;
    }
    unsigned samples = 0;
    s->target += CLOCKS_PER_MS;
    while (s->cpu.cycles < s->target) {
        interrupts(m);
        unsigned budget = event_budget(s, (unsigned)(s->target - s->cpu.cycles));
        unsigned clocks = budget;
        if (!s->cpu.sleeping) {
            unsigned last;
            m->batch_limit = budget;
            clocks = 0;
            /* A masked request still needs immediate service after CLI,
             * PLP or RTI. The common loop has no pending interrupts. */
            if (s->io[0x73] || s->io[0x74]) {
                do {
                    last = tg_step(m);
                    clocks += last;
                } while (clocks < m->batch_limit && (s->cpu.p & P_I));
            } else {
                do {
                    last = tg_step(m);
                    clocks += last;
                } while (clocks < m->batch_limit);
            }
            if (!m->batch_limit) {
                if (clocks != last) samples = settle(s, clocks - last, pcm, samples);
                tg_write(m, 0x3000u + m->timed_reg, m->timed_value);
                samples = settle(s, last, pcm, samples);
            } else {
                m->batch_limit = 0;
                samples = settle(s, clocks, pcm, samples);
            }
        } else {
            samples = settle(s, clocks, pcm, samples);
        }
        if (clocks >= s->frame_left) {
            s->frame_left += FRAME_CLOCKS;
            latch = 1;
            tg_request(s, 10);
            if (s->io[0x76] & 2) s->nmi = 1;
        }
        s->frame_left -= clocks;
        if (clocks >= s->half_left) {
            s->half_left += HALF_CLOCKS;
            tg_request(s, 13);
        }
        s->half_left -= clocks;
    }
    if (latch) memcpy(s->display, s->lcd, sizeof(s->display));
    return samples == 48 ? 0 : -1;
}
