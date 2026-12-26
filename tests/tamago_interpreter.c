/* The replay signature was recorded on the pre-migration implementation.
 * Only the live memories, PC, cycles, display changes and PCM are compared. */
#include "module_api.h"
#include "tamago_v1.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void tp_tamago_run(Emu *, uint8_t, int16_t *);
static unsigned expected_error;
void tp_fail(Emu *e, uint32_t pc, uint32_t reason)
{
    (void)e;
    if (expected_error && reason == expected_error) {
        expected_error = 0;
        return;
    }
    fprintf(stderr, "Unexpected stop at %04x (%x)\n", pc, reason);
    abort();
}

static uint8_t image[655360];
static void migration(void)
{
    static Emu e;
    static uint16_t pixels[128][128];
    static TpGoV1 v1;
    int16_t pcm[48];
    e.rom = image;
    e.lcd.gram = pixels;
    e.cycles = e.last_tick = v1.anchor = UINT64_C(864000000000);
    e.pc = v1.r.pc = 0xcf81;
    v1.bus.sleeping = v1.version = 1;
    v1.bus.pins = 15;
    v1.rendered = 3 * e.cycles;
    v1.window = v1.remaining = 1000000;
    v1.nv[4095] = 0x42;
    v1.ram[1535] = 0x7e;
    memcpy(e.a0ram, &v1, sizeof v1);
    for (unsigned ms = 1; ms <= 2; ++ms) {
        tp_tamago_run(&e, 0, pcm);
        assert(e.pc == v1.r.pc && e.cycles == v1.anchor + 4000 * ms);
        assert(e.a0ram[offsetof(TpGoV1, version)] == 2);
        assert(e.a0ram[offsetof(TpGoV1, nv) + 4095] == 0x42);
        assert(e.a0ram[1535] == 0x7e);
    }
    /* Never silently start a new game on an unknown or damaged snapshot. */
    e.a0ram[offsetof(TpGoV1, version)] = 0xff;
    expected_error = TP_STOP_TAMAGO_STATE;
    memset(pcm, 1, sizeof pcm);
    tp_tamago_run(&e, 0, pcm);
    assert(!expected_error && e.cycles == v1.anchor + 8000);
    for (unsigned i = 0; i < 48; ++i) assert(!pcm[i]);
}

static uint64_t fingerprint;
static void accumulate(const void *data, size_t size)
{
    const uint8_t *p = data;
    while (size--) fingerprint = (fingerprint ^ *p++) * UINT64_C(1099511628211);
}

static uint64_t replay(void)
{
    static Emu e;
    static uint16_t pixels[128][128];
    int16_t pcm[48];
    e.rom = image;
    e.lcd.gram = pixels;
    fingerprint = 0;
    unsigned last = 0;
    for (unsigned ms = 0; ms < 65000; ++ms) {
        unsigned key = 0;
        if (ms >= 3000 && ms < 56000 && ms % 800 < 175)
            key = ms < 19000 ? 2 : 1u << ((ms / 800) % 3);
        tp_tamago_run(&e, key, pcm);
        accumulate(e.a0ram, 6400); /* RAM, LCD, IO and EEPROM */
        accumulate(&e.pc, sizeof e.pc);
        accumulate(&e.cycles, sizeof e.cycles);
        accumulate(pcm, sizeof pcm);
        if (last != e.lcd_writes) {
            last = e.lcd_writes;
            accumulate(&ms, sizeof ms);
            accumulate(pixels, sizeof pixels);
        }
    }
    assert(last > 20);
    return fingerprint;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    FILE *fp = fopen(argv[1], "rb");
    assert(fp && fread(image, sizeof image, 1, fp) == 1 && fgetc(fp) == EOF);
    fclose(fp);
    migration();
    uint64_t session = replay();
    printf("Session %016" PRIx64 "\n", session);
    assert(session == UINT64_C(0x66792daeb426d9be));
    return 0;
}
