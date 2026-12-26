#include <string.h>
#include "core.h"

/* PB0 and PB1 have pull-ups. A released output reads high unless the
 * EEPROM is driving an ACK or transmitting a zero. */
enum {
    SDA = 0x01, SCL = 0x02, POWER = 0x04,
    CS = 0x10, SCLK = 0x20, MOSI = 0x40, MISO = 0x80
};

enum { BUS_IDLE, CONTROL, ADDR_HIGH, ADDR_LOW, WRITE_DATA, READ_DATA };

static uint8_t host_b(const tg_state *s)
{
    return (uint8_t)(~s->io[0x15] | s->io[0x16]);
}

uint8_t tg_port_b(const tg_machine *m)
{
    const tg_state *s = &m->s;
    /* With EEPROM power on, every input pin reports the same bus level,
     * including PB7 even if the cartridge is also selected. */
    uint8_t pins = 0;
    if (s->io[0x16] & POWER) pins = s->i2c.pull_low ? 0 : 0xff;
    else if (!(host_b(s) & CS) && m->chip && s->spi.miso) pins = MISO;
    return (uint8_t)((s->io[0x15] & s->io[0x16]) | (~s->io[0x15] & pins));
}

static uint8_t receive(tg_machine *m)
{
    tg_state *s = &m->s;
    tg_i2c *bus = &s->i2c;
    switch (bus->mode) {
    case CONTROL:
        if ((bus->shift >> 4) != 0x0a) return BUS_IDLE;
        return (bus->shift & 1) ? READ_DATA : ADDR_HIGH;
    case ADDR_HIGH:
        bus->address = (uint16_t)((bus->shift & 15) << 8);
        return ADDR_LOW;
    case ADDR_LOW:
        bus->address |= bus->shift;
        return WRITE_DATA;
    case WRITE_DATA:
        s->eeprom[bus->address] = bus->shift;
        m->eeprom_written = 1;
        bus->address = (bus->address + 1) & 4095;
        return WRITE_DATA;
    default:
        return BUS_IDLE;
    }
}

static void i2c_edges(tg_machine *m, uint8_t old, uint8_t pins)
{
    tg_state *s = &m->s;
    tg_i2c *bus = &s->i2c;
    if (!(pins & POWER)) {
        bus->mode = BUS_IDLE;
        bus->pull_low = 0;
        return;
    }
    if ((old & pins & SCL) && ((old ^ pins) & SDA) && !bus->pull_low) {
        /* START (including repeated START) preserves the address pointer. */
        bus->mode = (pins & SDA) ? BUS_IDLE : CONTROL;
        bus->bits = 0;
        bus->shift = 0;
        return;
    }
    if (bus->mode == BUS_IDLE || !((old ^ pins) & SCL)) return;
    int sending = bus->mode == READ_DATA;
    if (pins & SCL) {
        /* Rising edges sample eight data bits followed by the receiver ACK. */
        ++bus->bits;
        if (sending) {
            if (bus->bits == 9) {
                bus->next = (pins & SDA) ? BUS_IDLE : READ_DATA;
                bus->address = (bus->address + 1) & 4095;
            }
        } else if (bus->bits <= 8) {
            bus->shift = (uint8_t)((bus->shift << 1) | (pins & SDA));
        }
        return;
    }

    /* The slave changes its output only with the clock low. */
    if (!sending && bus->bits == 8) bus->next = receive(m);
    if (bus->bits == 9) {
        bus->mode = bus->next;
        bus->bits = 0;
        bus->shift = 0;
    }
    if (bus->mode == READ_DATA) {
        bus->pull_low = bus->bits < 8 &&
            !(s->eeprom[bus->address] & (0x80u >> bus->bits));
    } else {
        bus->pull_low = bus->bits == 8 && bus->next != BUS_IDLE;
    }
}

void tg_serial_reset(tg_machine *m)
{
    memset(&m->s.spi, 0, sizeof(m->s.spi));
}

enum { COMMAND, ADDRESS_2, ADDRESS_1, ADDRESS_0, STREAM, ECHO };

static uint8_t chip_data(const tg_machine *m)
{
    if (!m->chip) return 0xff;
    uint32_t address = m->s.spi.address;
    return address < m->chip_len ? m->chip[address] : 0;
}

static uint8_t exchange(tg_machine *m, uint8_t data)
{
    tg_spi *spi = &m->s.spi;
    /* The controller handles the framing even when the socket is empty. */
    switch (spi->stage) {
    case COMMAND:
        spi->stage = data == 3 ? ADDRESS_2 : ECHO;
        if (data == 3) return 0;
        return m->chip ? data : 0xff;
    case ADDRESS_2: case ADDRESS_1: case ADDRESS_0:
        spi->address = (spi->address << 8) | data;
        ++spi->stage;
        return 0;
    case STREAM: {
        uint8_t result = chip_data(m);
        spi->address = (spi->address + 1) & 0xffffffu;
        return result;
    }
    default: return m->chip ? data : 0xff;
    }
}

void tg_spi_tx(tg_machine *m, uint8_t value)
{
    if (host_b(&m->s) & CS) return;
    tg_spi *spi = &m->s.spi;
    uint8_t result = exchange(m, value);
    if (spi->count < sizeof(spi->rx)) {
        spi->rx[(spi->head + spi->count) % sizeof(spi->rx)] = result;
        ++spi->count;
    }
}

uint8_t tg_spi_rx(tg_machine *m)
{
    tg_spi *spi = &m->s.spi;
    if (!spi->count) return 0xff;
    uint8_t result = spi->rx[spi->head];
    spi->head = (spi->head + 1) % sizeof(spi->rx);
    --spi->count;
    return result;
}

void tg_port_change(tg_machine *m, uint8_t before)
{
    uint8_t pins = host_b(&m->s);
    i2c_edges(m, before, pins);
    if (pins & CS) return;
    if (before & CS) {
        tg_serial_reset(m);
        return;
    }
    if (!((before ^ pins) & SCLK)) return;
    tg_spi *spi = &m->s.spi;
    if (pins & SCLK) {
        spi->shift = (uint8_t)((spi->shift << 1) | !!(pins & MOSI));
        if (++spi->bits == 8) {
            exchange(m, spi->shift);
            spi->bits = 0;
            spi->shift = 0;
        }
    } else {
        spi->miso = spi->stage == STREAM &&
            (chip_data(m) & (0x80u >> spi->bits));
    }
}
