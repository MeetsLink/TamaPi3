#ifndef TAMAPI_NATIVE_RUNTIME_H
#define TAMAPI_NATIVE_RUNTIME_H
#include <stdint.h>
#include <stdbool.h>
#include "tc.h"

typedef enum TpMachineProfile {
    TP_MACHINE_IDL,
    TP_MACHINE_4U,
    TP_MACHINE_4U_PLUS,
    TP_MACHINE_TAMAGO,
    TP_MACHINE_PLUS_COLOR
} TpMachineProfile;

#define TP_TAMAGO_ROM_BYTES (640u * 1024u)
#define TP_TAMAGO_WRAM_BYTES 0x600u

bool tp_machine_profile_parse(const char *name, TpMachineProfile *profile);
void tp_machine_profile_init(DeviceProfile *device, TpMachineProfile profile);

enum {
    TP_STOP_UNKNOWN_PC = 0xa001,
    TP_STOP_CODE_CHANGED = 0xa002,
    TP_STOP_STORAGE = 0xa003,
    TP_STOP_TAMAGO_STATE = 0xa004
};

/* Prepare an instruction boundary, including timers, sleep and interrupt entry. */
bool tp_prepare(Emu *e, uint64_t until);
void tp_fail(Emu *e, uint32_t pc, uint32_t reason);
void tp_native_run(Emu *e, uint64_t until);
void tp_reference_step(Emu *e);

#if defined(TP_FORCE_INLINE_OPS) && defined(__GNUC__)
#define TP_OP_INLINE static inline __attribute__((always_inline))
#else
#define TP_OP_INLINE static inline
#endif

TP_OP_INLINE uint32_t tp_psr(const Emu *e)
{
    return (e->psr_rest & ~0xf1fu) | e->f_n | ((uint32_t)e->f_z << 1)
        | ((uint32_t)e->f_v << 2) | ((uint32_t)e->f_c << 3)
        | ((uint32_t)e->f_ie << 4) | ((uint32_t)e->il << 8);
}

TP_OP_INLINE void tp_set_psr(Emu *e, uint32_t value)
{
    e->f_n = value & 1u;
    e->f_z = (value >> 1) & 1u;
    e->f_v = (value >> 2) & 1u;
    e->f_c = (value >> 3) & 1u;
    e->f_ie = (value >> 4) & 1u;
    e->il = (value >> 8) & 15u;
    e->psr_rest = value;
}

#if defined(__GNUC__)
#define TP_FLAG_INLINE static inline __attribute__((always_inline))
#else
#define TP_FLAG_INLINE static inline
#endif

TP_FLAG_INLINE void tp_write_flags(uint32_t *flags, uint32_t bits, unsigned mask)
{
    if (mask) *flags = (*flags & ~mask) | (bits & mask);
}

TP_FLAG_INLINE uint32_t tp_nz_live(uint32_t value, uint32_t *flags, unsigned mask)
{
    tp_write_flags(flags, (value >> 31) | ((uint32_t)(value == 0) << 1), mask);
    return value;
}

TP_FLAG_INLINE uint32_t tp_add_live(uint32_t a, uint32_t b, uint32_t *flags, unsigned mask)
{
    uint32_t value = a + b;
    uint32_t overflow = ((~(a ^ b) & (a ^ value)) >> 31);
    tp_write_flags(flags, (overflow << 2) | ((uint32_t)(value < a) << 3), mask & 12u);
    return tp_nz_live(value, flags, mask & 3u);
}

TP_FLAG_INLINE uint32_t tp_sub_live(uint32_t a, uint32_t b, uint32_t *flags, unsigned mask)
{
    uint32_t value = a - b;
    uint32_t overflow = (((a ^ b) & (a ^ value)) >> 31);
    tp_write_flags(flags, (overflow << 2) | ((uint32_t)(a < b) << 3), mask & 12u);
    return tp_nz_live(value, flags, mask & 3u);
}

TP_FLAG_INLINE uint32_t tp_adc_live(uint32_t a, uint32_t b, uint32_t *flags, unsigned mask)
{
    uint32_t carry = (*flags >> 3) & 1u;
    uint32_t sum = a + b, value = sum + carry;
    uint32_t overflow = ((~(a ^ b) & (a ^ sum)) ^ (~(sum ^ carry) & (sum ^ value))) >> 31;
    tp_write_flags(flags, (overflow << 2) | ((uint32_t)(sum < a || value < sum) << 3), mask & 12u);
    return tp_nz_live(value, flags, mask & 3u);
}

TP_FLAG_INLINE uint32_t tp_sbc_live(uint32_t a, uint32_t b, uint32_t *flags, unsigned mask)
{
    uint32_t carry = (*flags >> 3) & 1u;
    uint32_t difference = a - b, value = difference - carry;
    uint32_t overflow = (((a ^ b) & (a ^ difference))
        | ((difference ^ carry) & (difference ^ value))) >> 31;
    tp_write_flags(flags, (overflow << 2) | ((uint32_t)(a < b || difference < carry) << 3), mask & 12u);
    return tp_nz_live(value, flags, mask & 3u);
}

TP_FLAG_INLINE uint32_t tp_logic_live(uint32_t value, uint32_t *flags, unsigned mask)
{
    tp_write_flags(flags, 0, mask & 4u);
    return tp_nz_live(value, flags, mask & 3u);
}

TP_OP_INLINE uint32_t tp_nz(uint32_t value, uint32_t *flags)
{
    return tp_nz_live(value, flags, 3u);
}

TP_OP_INLINE uint32_t tp_add(uint32_t a, uint32_t b, uint32_t *flags)
{
    return tp_add_live(a, b, flags, 15u);
}

TP_OP_INLINE uint32_t tp_sub(uint32_t a, uint32_t b, uint32_t *flags)
{
    return tp_sub_live(a, b, flags, 15u);
}

TP_OP_INLINE uint32_t tp_adc(uint32_t a, uint32_t b, uint32_t *flags)
{
    return tp_adc_live(a, b, flags, 15u);
}

TP_OP_INLINE uint32_t tp_sbc(uint32_t a, uint32_t b, uint32_t *flags)
{
    return tp_sbc_live(a, b, flags, 15u);
}

TP_OP_INLINE uint32_t tp_logic(uint32_t value, uint32_t *flags)
{
    return tp_logic_live(value, flags, 7u);
}
#undef TP_FLAG_INLINE

TP_OP_INLINE uint32_t tp_sign(uint32_t value, unsigned bits)
{
    uint32_t mask = UINT32_C(1) << (bits - 1);
    return (value ^ mask) - mask;
}

TP_OP_INLINE uint32_t tp_asr(uint32_t value, uint32_t amount)
{
    amount &= 31u;
    if (!amount) return value;
    return (value >> amount) | ((0u - (value >> 31)) << (32u - amount));
}

TP_OP_INLINE uint32_t tp_ror(uint32_t value, uint32_t amount)
{
    amount &= 31u;
    return (value >> amount) | (value << ((0u - amount) & 31u));
}

TP_OP_INLINE uint32_t tp_rol(uint32_t value, uint32_t amount)
{
    amount &= 31u;
    return (value << amount) | (value >> ((0u - amount) & 31u));
}
#endif
