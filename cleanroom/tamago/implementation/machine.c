#include <string.h>
#include "core.h"

size_t tg_size(void) { return sizeof(tg_machine); }
const uint8_t *tg_ram(const tg_machine *m) { return m->s.ram; }
const uint8_t *tg_lcd(const tg_machine *m) { return m->s.lcd; }
const uint8_t *tg_display(const tg_machine *m) { return m->s.display; }
const uint8_t *tg_eeprom(const tg_machine *m) { return m->s.eeprom; }
void tg_inspect(const tg_machine *m, tg_cpu *cpu) { *cpu = m->s.cpu; }

static uint8_t read_port(uint8_t direction, uint8_t data, uint8_t pins)
{
    return (direction & data) | (~direction & pins);
}

uint8_t tg_io_read(tg_machine *m, uint8_t reg)
{
    uint8_t *io = m->s.io;
    switch (reg) {
    case 0x12: {
        uint8_t pins = 0x0f ^ m->s.keys;
        if (m->chip && !(io[0x11] & io[0x12] & 0x10)) pins |= 0x20;
        return read_port(io[0x11], io[0x12], pins);
    }
    case 0x16: return tg_port_b(m);
    case 0x82: return io[0x80] >> 4;
    case 0x83: return io[0x80] & 15;
    case 0x8a: return (uint8_t)((io[0x80] << 4) | (io[0x80] >> 4));
    case 0xb6: return tg_spi_rx(m);
    case 0xb7: return m->chip ? 4 : io[reg];
    default: return io[reg];
    }
}

static void io_write(tg_machine *m, uint8_t reg, uint8_t value)
{
    if (m->batch_limit && (reg == 1 || reg == 0x30 || reg == 0x31 ||
        reg == 0x33 || reg == 0x35 || reg == 0x60 || reg == 0x65)) {
        m->timed_reg = reg;
        m->timed_value = value;
        m->batch_limit = 0;
        return;
    }
    tg_state *s = &m->s;
    uint8_t old = s->io[reg];
    uint8_t before = (uint8_t)(~s->io[0x15] | s->io[0x16]);
    s->io[reg] = value;
    switch (reg) {
    case 0x00:
        s->cpu.bank = value % 20;
        tg_map_code(m);
        break;
    case 0x01:
        if (value == 7) {
            if (s->keys && (s->io[7] & 1)) s->io[8] |= 1;
            else if (s->cpu.cycles >= s->awake_until) s->cpu.sleeping = 1;
        }
        break;
    case 0x15: case 0x16: tg_port_change(m, before); break;
    case 0x30: case 0x35: tg_reload(s, 1); break;
    case 0x31:
        if ((old ^ value) & 0xf0) tg_reload(s, 0);
        if ((old ^ value) & 0x0f) tg_reload(s, 1);
        break;
    case 0x33: tg_reload(s, 0); break;
    case 0x73: case 0x74: s->io[reg] = old & ~value; break;
    case 0xb3: tg_spi_tx(m, value); break;
    }
}

uint8_t tg_read(tg_machine *m, uint16_t addr)
{
    if (addr < 1536) return m->s.ram[addr];
    if (addr < 0x1000) return m->s.ram[addr % 1536];
    if (addr >= 0x4000) {
        size_t offset = addr >= 0xc000 ? (size_t)(addr - 0xc000)
            : (size_t)m->s.cpu.bank * 0x8000u + (addr - 0x4000u);
        return offset < m->rom_len ? m->rom[offset] : 0xff;
    }
    if (addr < 0x3000) return m->s.lcd[addr & 511];
    return tg_io_read(m, (uint8_t)addr);
}

void tg_write(tg_machine *m, uint16_t addr, uint8_t value)
{
    if (addr < 1536) m->s.ram[addr] = value;
    else if (addr < 0x1000) m->s.ram[addr % 1536] = value;
    else if (addr < 0x3000) m->s.lcd[addr & 511] = value;
    else if (addr < 0x4000) io_write(m, (uint8_t)addr, value);
}

int tg_init(tg_machine *m, const uint8_t *rom, size_t bytes)
{
    if (!m || !rom || bytes < 0x4000) return -1;
    memset(m, 0, sizeof(*m));
    m->rom = rom;
    m->rom_len = bytes;
    tg_map_code(m);
    m->s.cpu.pc = (uint16_t)(rom[0x3ffc] | (rom[0x3ffd] << 8));
    m->s.cpu.sp = 0xff;
    m->s.cpu.p = P_U | P_I;
    m->s.frame_left = 66666;
    m->s.half_left = 2000000;
    return 0;
}

void tg_attach(tg_machine *m, const uint8_t *data, size_t bytes)
{
    m->chip = bytes ? data : NULL;
    m->chip_len = data ? bytes : 0;
    tg_serial_reset(m);
}

