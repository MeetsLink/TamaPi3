#ifndef TG_CORE_H
#define TG_CORE_H

#include "../interface/tg.h"

enum {
    P_C = 1, P_Z = 2, P_I = 4, P_D = 8,
    P_B = 16, P_U = 32, P_V = 64, P_N = 128
};

typedef struct {
    uint16_t address;
    uint8_t mode, next, bits, shift, pull_low;
} tg_i2c;

typedef struct {
    uint32_t address;
    uint8_t stage, bits, shift, miso;
    uint8_t rx[16], head, count;
} tg_spi;

typedef struct {
    tg_cpu cpu;
    uint64_t target;
    uint64_t awake_until;
    uint64_t timer[2]; /* Unit is 1/2048 of a CPU cycle. */
    uint32_t frame_left, half_left;
    uint32_t sample_phase;
    int32_t area, lowpass, highpass;
    uint8_t nmi;
    uint8_t keys;
    tg_spi spi;
    tg_i2c i2c;
    uint8_t ram[1536];
    uint8_t lcd[512];
    uint8_t display[512];
    uint8_t eeprom[4096];
    uint8_t io[256];
} tg_state;

struct tg_machine {
    /* Code windows point directly into the caller's immutable image.
     * Null windows use normal bus reads, including any I/O side effects. */
    const uint8_t *code[4];
    const uint8_t *rom;
    size_t rom_len;
    const uint8_t *chip;
    size_t chip_len;
    /* Scratch only during tg_tick. A device write can stop the batch
     * before the next instruction and commit at the correct CPU time. */
    unsigned batch_limit;
    uint8_t timed_reg, timed_value, eeprom_written;
    tg_state s;
};

static inline void tg_map_code(tg_machine *m)
{
    size_t offset = (size_t)m->s.cpu.bank * 0x8000u;
    m->code[0] = NULL;
    m->code[1] = offset + 0x4000u <= m->rom_len ? m->rom + offset : NULL;
    m->code[2] = offset + 0x8000u <= m->rom_len ? m->rom + offset + 0x4000u : NULL;
    m->code[3] = m->rom;
}

/* The scheduler accounts for the returned number of clocks atomically. */
unsigned tg_step(tg_machine *m);
uint8_t tg_io_read(tg_machine *m, uint8_t reg);
unsigned tg_interrupt(tg_machine *m, uint16_t vector, int software);

void tg_reload(tg_state *s, unsigned index);
void tg_request(tg_state *s, unsigned irq);

void tg_serial_reset(tg_machine *m);
uint8_t tg_port_b(const tg_machine *m);
void tg_port_change(tg_machine *m, uint8_t before);
void tg_spi_tx(tg_machine *m, uint8_t value);
uint8_t tg_spi_rx(tg_machine *m);

#endif
