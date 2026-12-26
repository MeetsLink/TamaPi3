#ifndef TAMAPI_PLUS_COLOR_TICK_H
#define TAMAPI_PLUS_COLOR_TICK_H

#include "native_ops.h"

void tp_color_draw_tick(Emu *e, uint32_t cycles);

/* The row path checks base and stack alignment once on entry. A memcpy
 * from a native word then replaces four byte stores without aliasing RAM. */
static inline __attribute__((always_inline)) void tp_color_store_word(uint8_t *p, uint32_t value)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    __builtin_memcpy(__builtin_assume_aligned(p, 4), &value, sizeof value);
#else
    tp_ram_store(p, 4, value);
#endif
}

static __attribute__((noinline)) bool tp_color_words(const uint8_t *p, const uint32_t *words, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        if (tp_ram_load(p + 4u * i, 4) != words[i]) return false;
    return true;
}

/* A pure drawing span cannot change the timer configuration. When it
 * straddles a peripheral tick, tick on the same guest instruction boundary
 * as the reference CPU. A set bit marks the middle of a two-word operation
 * (extended instruction or branch with a delay slot). Never cross the
 * caller's deadline. Run only the timer phase of tp_prepare here. The
 * normal dispatcher handles interrupt entry. If an interrupt became due,
 * resume the original scalar instructions up to that exact boundary. */
static __attribute__((noinline)) int tp_color_tick(Emu *e,
    uint64_t until, uint64_t deadline, int32_t left, unsigned cost,
    uint32_t low, uint32_t high, uint32_t control)
{
    if (left < 0 || deadline != e->last_tick + 256u || e->halted || e->stopped)
        return 0;
    unsigned delay = ((left < 32 ? low : high) >> (left & 31)) & 1u;
    uint64_t at = deadline + delay;
    uint64_t distance = until - deadline;
    if (distance < cost - (unsigned)left || distance <= delay) return 0;
    e->cycles = at;
    tp_color_draw_tick(e, 256u + delay);
    e->last_tick = at;
    if (e->pending_irq && (control & 16u) && e->pending_level > ((control >> 8) & 15u))
        return 0;
    return distance < 256u + delay ? (int)distance : (int)(256u + delay);
}
#endif
