#include "native_ops.h"

/* Keep the common checks and timing writeback out of cold instruction sites. */
#if defined(__GNUC__)
#define TP_BUS_OUTLINE __attribute__((noinline))
#else
#define TP_BUS_OUTLINE
#endif

static inline void invalidate_page(TpRamChecks *checks, uint32_t page)
{
    unsigned index;
    if (page < 32u)
        index = page;
    else if (page - TP_IVRAM_CODE_PAGE < 20u)
        index = 32u + page - TP_IVRAM_CODE_PAGE;
    else
        return;

    unsigned end = checks->page_offsets[index + 1];
    for (unsigned i = checks->page_offsets[index]; i < end; ++i)
        checks->valid[i] = 0;
}

void tp_note_ram_write(TpRamChecks *checks, uint32_t address, unsigned width)
{
    if (!checks) return;
    uint32_t first = address >> TP_CODE_PAGE_SHIFT;
    uint32_t last = (address + width - 1u) >> TP_CODE_PAGE_SHIFT;
    invalidate_page(checks, first);
    if (first != last) invalidate_page(checks, last);
}

bool tp_prepare_native(Emu *e, uint64_t until, TpRamChecks *checks)
{
    uint32_t previous_sp = e->sp;
    bool ready = tp_prepare(e, until);
    /* Entering an interrupt pushes PC and PSR through the reference bus. */
    if (e->sp != previous_sp) tp_note_ram_write(checks, e->sp, 8u);
    return ready;
}

#define TP_BUS_READ(bits, width) \
TP_BUS_OUTLINE uint32_t tp_bus_read##bits(Emu *e, uint32_t address, uint32_t pc, uint64_t cycles, bool *slow) \
{ \
    const uint8_t *ram = tp_ram_address(e, address, width); \
    if (ram) return tp_ram_load(ram, width); \
    *slow = true; \
    e->pc = pc; \
    e->cycles = cycles; \
    return mem_read##bits(e, address); \
}

#define TP_BUS_WRITE(bits, width) \
TP_BUS_OUTLINE void tp_bus_write##bits(Emu *e, uint32_t address, uint32_t value, uint32_t pc, uint64_t cycles, bool *slow, TpRamChecks *checks) \
{ \
    if (checks) tp_note_ram_write(checks, address, width); \
    uint8_t *ram = tp_ram_address(e, address, width); \
    if (ram) { tp_ram_store(ram, width, value); return; } \
    *slow = true; \
    e->pc = pc; \
    e->cycles = cycles; \
    mem_write##bits(e, address, (uint##bits##_t)value); \
}

TP_BUS_READ(8, 1u)
TP_BUS_READ(16, 2u)
TP_BUS_READ(32, 4u)
TP_BUS_WRITE(8, 1u)
TP_BUS_WRITE(16, 2u)
TP_BUS_WRITE(32, 4u)

TP_BUS_OUTLINE void tp_bus_push_registers(Emu *e, unsigned count, uint32_t pc, uint64_t cycles, bool *slow, TpRamChecks *checks)
{
    unsigned bytes = 4u * count;
    uint32_t start = e->sp - bytes;
    uint8_t *ram = tp_ram_address(e, start, bytes);
    if (ram) {
        if (checks) tp_note_ram_write(checks, start, bytes);
        for (unsigned i = 0; i < count; ++i) tp_ram_store(ram + 4u * i, 4, e->r[i]);
        e->sp = start;
        return;
    }
    while (count) {
        e->sp -= 4u;
        tp_bus_write32(e, e->sp, e->r[--count], pc, cycles, slow, checks);
    }
}

TP_BUS_OUTLINE void tp_bus_pop_registers(Emu *e, unsigned count, uint32_t pc, uint64_t cycles, bool *slow)
{
    unsigned bytes = 4u * count;
    const uint8_t *ram = tp_ram_address(e, e->sp, bytes);
    if (ram) {
        for (unsigned i = 0; i < count; ++i) e->r[i] = tp_ram_load(ram + 4u * i, 4);
        e->sp += bytes;
        return;
    }
    for (unsigned i = 0; i < count; ++i) {
        e->r[i] = tp_bus_read32(e, e->sp, pc, cycles, slow);
        e->sp += 4u;
    }
}
