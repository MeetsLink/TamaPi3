#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../cleanroom/tamago/implementation/core.h"

static tg_machine machine;

static uint8_t read_spi(uint8_t input)
{
    tg_write(&machine, 0x30b3, input);
    return tg_read(&machine, 0x30b6);
}

static void read_address(uint32_t address)
{
    tg_write(&machine, 0x3016, 0x10);
    tg_write(&machine, 0x3016, 0);
    assert(read_spi(3) == 0);
    assert(read_spi(address >> 16) == 0);
    assert(read_spi(address >> 8) == 0);
    assert(read_spi(address) == 0);
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    static uint8_t rom[640 * 1024], figure[512 * 1024];
    FILE *file = fopen(argv[1], "rb");
    assert(file && fread(rom, sizeof rom, 1, file) == 1);
    fclose(file);
    assert(!tg_init(&machine, rom, sizeof rom));
    tg_write(&machine, 0x3015, 0x10);
    assert(!(tg_read(&machine, 0x3012) & 0x20));
    read_address(1);
    assert(read_spi(0) == 0xff);
    for (int i = 2; i < argc; ++i) {
        file = fopen(argv[i], "rb");
        assert(file);
        size_t bytes = fread(figure, 1, sizeof figure, file);
        fclose(file);
        assert(bytes == 349536 || bytes == sizeof figure);
        tg_attach(&machine, figure, bytes);
        assert((tg_read(&machine, 0x3012) & 0x20));
        assert(tg_read(&machine, 0x30b7) & 4);
        read_address(0x11);
        assert(read_spi(0) == 0xaa && read_spi(0) == 0x55);
        assert(read_spi(0) == 3 && read_spi(0) == figure[0x14]);
        read_address(0x2123);
        assert(read_spi(0) == figure[0x2123]);
        tg_state saved = machine.s;
        assert(read_spi(0) == figure[0x2124]);
        machine.s = saved;
        assert(read_spi(0) == figure[0x2124]);
        read_address(bytes - 1);
        assert(read_spi(0) == figure[bytes - 1] && read_spi(0) == 0);
        tg_attach(&machine, NULL, 0);
        assert(!(tg_read(&machine, 0x3012) & 0x20));
        read_address(1);
        assert(read_spi(0) == 0xff);
    }
    printf("%d figures passed SPI reads, checkpoint restore and ejection\n", argc - 2);
}
