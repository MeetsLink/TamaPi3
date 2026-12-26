#ifndef TP_TAMAGO_V1_H
#define TP_TAMAGO_V1_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* Existing session v1 wire format. Offsets are byte offsets within a0ram.
 * No host pointers, generated addresses or transient I/O buffers go on disk. */
typedef struct {
    uint16_t pc;
    uint8_t a, x, y, sp, initial_status, padding;
} TpGoV1Regs;

typedef struct {
    uint16_t cursor;
    uint8_t phase, reply, scl, sda, incoming, bit, address_length;
    uint8_t selected_high, reading, tail, head;
    uint8_t bank, pins, sleeping, pending;
    uint8_t carry, overflow, decimal, masked, negative, zero;
    uint8_t enabled[2], unused;
} TpGoV1Pins;

typedef struct {
    uint8_t ram[0x600], lcd[0x200], io[0x100], nv[4096], rx[256], shown[512];
    uint64_t anchor, interval[2], deadline[2], rendered, fraction;
    int64_t integral;
    uint32_t version, half_second, refresh, inhibit, transfers;
    int32_t window, remaining, level, filtered, previous, output;
    TpGoV1Regs r;
    /* Bytes 7284..7309, followed by two bytes of padding. */
    TpGoV1Pins bus;
    uint32_t address;
    uint8_t figure, reserved[3];
} TpGoV1;

_Static_assert(offsetof(TpGoV1, nv) == 2304 && offsetof(TpGoV1, anchor) == 7168 &&
    offsetof(TpGoV1, r) == 7276 && offsetof(TpGoV1, bus) == 7284 &&
    offsetof(TpGoV1, address) == 7312 && sizeof(TpGoV1) == 7320, "Tama-Go v1 session ABI");

#endif
