/* Standalone tests. The test program and chip pattern are generated locally. */
#include "tg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); exit(1); \
} } while (0)

static uint8_t rom[20 * 32768];
static tg_machine *m;

static void reset(void)
{
    CHECK(!tg_init(m, rom, sizeof rom));
}

static tg_cpu tick(uint8_t keys)
{
    int16_t samples[48];
    tg_cpu c;
    CHECK(!tg_tick(m, keys, samples));
    tg_inspect(m, &c);
    CHECK(!c.fault);
    return c;
}

static void memory(void)
{
    reset();
    for (unsigned i = 0; i < 1536; ++i)
        tg_write(m, i, i ^ (i >> 8));
    for (unsigned i = 0; i < 4096; ++i) {
        unsigned n = i % 1536;
        CHECK(tg_read(m, i) == (uint8_t)(n ^ (n >> 8)));
    }
    for (unsigned i = 0; i < 512; ++i)
        tg_write(m, 0x1000 + i, i + (i >> 8));
    for (unsigned i = 0x1000; i < 0x3000; ++i)
        CHECK(tg_read(m, i) == (uint8_t)(i + ((i >> 8) & 1)));
    for (unsigned i = 0; i < 256; ++i) {
        tg_write(m, 0x3f00, i);
        CHECK(tg_read(m, 0x3000) == i);
        CHECK(tg_read(m, 0x4100) == i % 20);
        CHECK(tg_read(m, 0xc100) == 0);
        tg_write(m, 0x3080, i);
        CHECK(tg_read(m, 0x3082) == i >> 4);
        CHECK(tg_read(m, 0x3083) == (i & 15));
        CHECK(tg_read(m, 0x308a) == (uint8_t)((i << 4) | (i >> 4)));
    }
    tg_write(m, 0xc000, 0);
    CHECK(tg_read(m, 0xc000) == 0x4c);
    puts("PASS address aliases, 20 ROM banks, read-only ROM, nibble registers");
}

static void timing(void)
{
    reset();
    tg_write(m, 0x1000, 0x55);
    CHECK(tick(0).cycles == 4002);
    CHECK(tg_display(m)[0] == 0x55);
    tg_write(m, 0x1000, 0xaa);
    tg_write(m, 0x3071, 0x24);
    for (int i = 2; i <= 16; ++i)
        tick(0);
    CHECK(tg_display(m)[0] == 0x55 && tg_read(m, 0x3074) == 0);
    tick(0);
    CHECK(tg_display(m)[0] == 0xaa && tg_read(m, 0x3074) == 0x20);
    for (int i = 18; i <= 500; ++i)
        tick(0);
    CHECK(tg_read(m, 0x3074) == 0x24);
    tg_write(m, 0x3074, 0x20);
    CHECK(tg_read(m, 0x3074) == 4);
    reset();
    tg_write(m, 0x3070, 0x80);
    tg_write(m, 0x3071, 8);
    tg_write(m, 0x3033, 0xc0); /* 8192 clocks */
    tg_write(m, 0x3034, 0xc0);
    tg_write(m, 0x3035, 0xff); /* 7812.5 clocks */
    tg_write(m, 0x3031, 0x22);
    tick(0);
    CHECK(!tg_read(m, 0x3073) && !tg_read(m, 0x3074));
    tick(0);
    CHECK(!tg_read(m, 0x3073) && tg_read(m, 0x3074) == 8);
    tick(0);
    CHECK(tg_read(m, 0x3073) == 0x80);
    reset();
    tg_write(m, 0x3007, 1);
    tg_write(m, 0x3001, 7);
    CHECK(tick(0).sleeping);
    CHECK(!tick(1).sleeping && (tg_read(m, 0x3008) & 1));
    for (int mask = 0; mask < 8; ++mask) {
        tick(mask);
        CHECK(tg_read(m, 0x3012) == (15 ^ mask));
    }
    puts("PASS refresh, timer IRQs, write-one-to-clear, sleep, 8 input masks");
}

static void lines(uint8_t level)
{
    tg_write(m, 0x3016, 0x04 | level);
}

/* Bit-bang a two-byte address and read it back across the 4 KiB boundary. */
static void start(void)
{
    tg_write(m, 0x3015, 0x7f);
    lines(3);
    lines(2);
    lines(0);
}

static void send_byte(uint8_t b)
{
    for (unsigned mask = 128; mask; mask >>= 1) {
        uint8_t bit = !!(b & mask);
        lines(bit);
        lines(2 | bit);
        lines(bit);
    }
    tg_write(m, 0x3015, 0x7e);
    lines(3);
    CHECK(!(tg_read(m, 0x3016) & 1));
    lines(1);
    tg_write(m, 0x3015, 0x7f);
}

static unsigned receive_byte(int last)
{
    unsigned value = 0;
    tg_write(m, 0x3015, 0x7e);
    for (int i = 0; i < 8; i++) {
        lines(3);
        /* Both undriven bits follow SDA, even with a chip selected. */
        unsigned pins = tg_read(m, 0x3016);
        CHECK(pins == 0x06 || pins == 0x87);
        value = value * 2 + (pins & 1);
        lines(1);
    }
    tg_write(m, 0x3015, 0x7f);
    lines(last);
    lines(last | 2);
    lines(last);
    return value;
}

static void eeprom(void)
{
    uint8_t chip[512] = {0};
    chip[20] = 5;
    reset();
    tg_attach(m, chip, sizeof chip);
    start();
    send_byte(0xa0);
    send_byte(0x0f);
    send_byte(0xff);
    send_byte(0xb6);
    send_byte(0x53);
    lines(0); lines(2); lines(3);
    CHECK(tg_eeprom(m)[4095] == 0xb6 && tg_eeprom(m)[0] == 0x53);
    start();
    send_byte(0xa0);
    send_byte(0x0f);
    send_byte(0xff);
    start();
    send_byte(0xa1);
    CHECK(receive_byte(0) == 0xb6);
    CHECK(receive_byte(1) == 0x53);
    lines(0); lines(2); lines(3);
    tg_attach(m, NULL, 0);
    puts("PASS EEPROM serial write, repeated start, wraparound, port input with chip selected");
}

static uint8_t spi(tg_machine *machine, uint8_t byte)
{
    tg_write(machine, 0x30b3, byte);
    return tg_read(machine, 0x30b6);
}

static void address(size_t n)
{
    tg_write(m, 0x3016, 0x10);
    tg_write(m, 0x3016, 0);
    CHECK(!spi(m, 3));
    CHECK(!spi(m, n >> 16));
    CHECK(!spi(m, n >> 8));
    CHECK(!spi(m, n));
}

static void chip_test(const uint8_t *chip, size_t size)
{
    reset();
    tg_attach(m, chip, size);
    CHECK(tg_read(m, 0x3012) & 0x20);
    CHECK(tg_read(m, 0x30b7) == 4);
    tg_write(m, 0x3011, 0x10);
    tg_write(m, 0x3012, 0x10);
    CHECK(!(tg_read(m, 0x3012) & 0x20));
    tg_write(m, 0x3011, 0);
    tg_write(m, 0x3015, 0x10);
    address(0);
    for (size_t i = 0; i < size; ++i)
        CHECK(spi(m, 0) == chip[i]);
    CHECK(spi(m, 0) == 0);
    address(size - 3);
    for (size_t i = size - 3; i < size; ++i)
        CHECK(spi(m, 0) == chip[i]);
    CHECK(spi(m, 0) == 0);
    address(20);
    CHECK(spi(m, 0) == chip[20]);
    tg_attach(m, NULL, 0);
    CHECK(!(tg_read(m, 0x3012) & 0x20));
    CHECK(tg_read(m, 0x30b6) == 0xff);
    printf("PASS SPI id=%02u bytes=%zu sequential, seek, overrun, removal\n", chip[20], size);
}

static void spi_boundaries(void)
{
    uint8_t chip[512] = {1};
    chip[20] = 3;
    reset();
    tg_write(m, 0x3015, 0x10);
    tg_write(m, 0x3016, 0x10);
    tg_write(m, 0x3016, 0);
    CHECK(tg_read(m, 0x3016) == 0);
    address(20);
    CHECK(spi(m, 0) == 0xff);
    tg_attach(m, chip, sizeof chip);
    address(0xffffff);
    CHECK(tg_read(m, 0x3016) == 0);
    CHECK(spi(m, 0) == 0);
    CHECK(spi(m, 0) == chip[0]);
    tg_attach(m, NULL, 0);
    puts("PASS serial port readback, absent chip command, 24-bit address wrap");
}

static void snapshot(const uint8_t *chip, size_t length)
{
    reset();
    tg_attach(m, chip, length);
    tg_write(m, 0x3015, 0x10);
    address(19);
    CHECK(spi(m, 0) == chip[19]);
    tg_write(m, 0x3065, 2);
    tg_write(m, 0x3060, 127);
    tick(1);
    const size_t size = tg_snapshot_size();
    uint8_t *saved = malloc(size);
    tg_machine *other = malloc(tg_size());
    CHECK(size && saved && other);
    CHECK(!tg_init(other, rom, sizeof rom));
    tg_attach(other, chip, length);
    CHECK(tg_save(m, saved, size - 1) != 0);
    CHECK(!tg_save(m, saved, size));
    CHECK(tg_load(other, saved, size - 1) != 0);
    CHECK(!tg_load(other, saved, size));
    CHECK(spi(m, 0) == chip[20] && spi(other, 0) == chip[20]);
    int audible = 0;
    for (int i = 0; i < 30; ++i) {
        int16_t a[48], b[48];
        tg_cpu x, y;
        CHECK(!tg_tick(m, i & 7, a) && !tg_tick(other, i & 7, b));
        tg_inspect(m, &x);
        tg_inspect(other, &y);
        CHECK(x.pc == y.pc && x.cycles == y.cycles && x.p == y.p);
        CHECK(!memcmp(a, b, sizeof a));
        CHECK(!memcmp(tg_ram(m), tg_ram(other), 1536));
        CHECK(!memcmp(tg_display(m), tg_display(other), 512));
        for (int j = 0; j < 48; ++j)
            audible |= a[j] != 0;
    }
    CHECK(audible);
    free(saved);
    free(other);
    puts("PASS snapshot lengths, pending SPI, continuous DAC, replay after restore");
}

int main(int argc, char **argv)
{
    rom[0] = 0x4c; /* JMP $C000 */
    rom[2] = rom[0x3ffd] = 0xc0;
    for (int i = 0; i < 20; ++i)
        rom[32768 * i + 256] = i;
    m = malloc(tg_size());
    CHECK(m);
    memory();
    timing();
    eeprom();
    uint8_t synthetic[1024];
    for (unsigned i = 0; i < sizeof synthetic; ++i)
        synthetic[i] = (uint8_t)(i * 91 + (i >> 8));
    synthetic[20] = 3;
    chip_test(synthetic, sizeof synthetic);
    snapshot(synthetic, sizeof synthetic);
    if (argc > 1) {
        CHECK(argc == 13);
        uint8_t *chip = malloc(524288);
        CHECK(chip);
        for (int i = 1; i < argc; ++i) {
            FILE *file = fopen(argv[i], "rb");
            CHECK(file);
            size_t n = fread(chip, 1, 524288, file);
            CHECK(n >= 64 && fgetc(file) == EOF && !ferror(file) && !fclose(file));
            CHECK(chip[20] == i + 2);
            chip_test(chip, n);
        }
        free(chip);
    }
    spi_boundaries();
    free(m);
    return 0;
}
