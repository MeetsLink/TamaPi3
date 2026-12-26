#ifndef TAMAPI_NATIVE_OPS_H
#define TAMAPI_NATIVE_OPS_H
#include "native_runtime.h"

enum { TP_CODE_PAGE_SHIFT = 10, TP_IVRAM_CODE_PAGE = 0x80000 >> TP_CODE_PAGE_SHIFT };

/* The generated dispatcher owns the bitset for one tp_native_run invocation.
 * Each executable 1 KiB RAM page has a disjoint slice of whole words. */
typedef struct TpRamChecks {
    const uint8_t *page_offsets;
    uint32_t *valid;
} TpRamChecks;

void tp_note_ram_write(TpRamChecks *, uint32_t address, unsigned width);
bool tp_prepare_native(Emu *, uint64_t until, TpRamChecks *);
uint32_t tp_bus_read8(Emu *, uint32_t address, uint32_t pc, uint64_t cycles, bool *slow);
uint32_t tp_bus_read16(Emu *, uint32_t address, uint32_t pc, uint64_t cycles, bool *slow);
uint32_t tp_bus_read32(Emu *, uint32_t address, uint32_t pc, uint64_t cycles, bool *slow);
void tp_bus_write8(Emu *, uint32_t address, uint32_t value, uint32_t pc, uint64_t cycles, bool *slow, TpRamChecks *);
void tp_bus_write16(Emu *, uint32_t address, uint32_t value, uint32_t pc, uint64_t cycles, bool *slow, TpRamChecks *);
void tp_bus_write32(Emu *, uint32_t address, uint32_t value, uint32_t pc, uint64_t cycles, bool *slow, TpRamChecks *);
void tp_bus_push_registers(Emu *, unsigned count, uint32_t pc, uint64_t cycles, bool *slow, TpRamChecks *);
void tp_bus_pop_registers(Emu *, unsigned count, uint32_t pc, uint64_t cycles, bool *slow);

TP_OP_INLINE uint32_t tp_pop(Emu *e, uint32_t *sp, uint64_t cycles)
{
    e->cycles = cycles;
    uint32_t value = mem_read32(e, *sp);
    *sp += 4u;
    return value;
}

/* The iD L board profile uses these RAM windows. A transfer crossing a
 * window boundary must use the bus, including its byte-level side effects. */
TP_OP_INLINE uint8_t *tp_ram_address(Emu *e, uint32_t address, unsigned width)
{
    if (address <= A0RAM_MAX - width) return e->a0ram + address;
    if (address - 0x00080000u <= IVRAM_MAX - width) return e->ivram + (address - 0x00080000u);
    if (address - 0x00084000u <= DSTRAM_MAX - width) return e->dstram + (address - 0x00084000u);
    return 0;
}

TP_OP_INLINE uint32_t tp_ram_load(const uint8_t *p, unsigned width)
{
#if defined(__GNUC__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (width == 4 && ((uintptr_t)p & 3u) == 0) {
        uint32_t result;
        __builtin_memcpy(&result, __builtin_assume_aligned(p, 4), sizeof result);
        return result;
    }
#endif
    uint32_t result = p[0];
    if (width >= 2) result |= (uint32_t)p[1] << 8;
    if (width == 4) result |= ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    return result;
}

TP_OP_INLINE void tp_ram_store(uint8_t *p, unsigned width, uint32_t value)
{
    p[0] = (uint8_t)value;
    if (width >= 2) p[1] = (uint8_t)(value >> 8);
    if (width == 4) {
        p[2] = (uint8_t)(value >> 16);
        p[3] = (uint8_t)(value >> 24);
    }
}

/* Byte comparisons select offline-compiled RAM code variants. */
TP_OP_INLINE uint16_t tp_code_word(Emu *e, uint32_t address)
{
    const uint8_t *bytes = tp_ram_address(e, address, 2);
    return bytes ? (uint16_t)tp_ram_load(bytes, 2) : mem_read16(e, address);
}

TP_OP_INLINE uint32_t tp_code_pair(Emu *e, uint32_t address)
{
    const uint8_t *bytes = tp_ram_address(e, address, 4);
    return bytes ? tp_ram_load(bytes, 4) : mem_read32(e, address);
}
#endif
