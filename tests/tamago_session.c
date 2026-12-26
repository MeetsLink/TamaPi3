#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "session.h"
#include "tamago_v1.h"

void tp_tamago_run(Emu *e, uint8_t buttons, int16_t *samples);

static void *allocate(size_t bytes, bool fast)
{
    (void)fast;
    return malloc(bytes);
}

static bool verify_page(void *context, uint32_t page, const uint8_t *bytes, size_t size)
{
    FILE *rom = context;
    static uint8_t expected[65536];
    return size == sizeof expected && !fseek(rom, (long)page * sizeof expected, SEEK_SET)
        && fread(expected, size, 1, rom) == 1 && !memcmp(bytes, expected, size);
}

static TpSession *open_session(const char *rom, const char *directory, const char *identity)
{
    TpSession *s = tp_session_open_profile(rom, directory, identity, TP_MACHINE_TAMAGO, (TpMemory){allocate, free});
    assert(s && tp_session_machine(s)->pc == 0xcc00);
    FILE *original = fopen(rom, "rb");
    assert(original && tp_session_set_rom_verifier(s, verify_page, original));
    fclose(original);
    return s;
}

/* The upstream first-boot setup, followed by a pair of menu input sequences. */
static uint8_t buttons_at(unsigned ms)
{
    static const unsigned press[] = {3000, 5200, 6000, 6800, 7600, 8400, 9200, 10000,
        10800, 11600, 12600, 13600, 14600, 15600, 16600, 17600, 18600, 22400, 23600, 24700};
    for (unsigned i = 0; i < sizeof press / sizeof *press; ++i) {
        if (ms >= press[i] && ms < press[i] + 200)
            return i == 4 || i == 17 ? 1 : i == 19 ? 4 : 2;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 4) {
        /* Optional compatibility run on a read-only copy of real session files. */
        TpSession *session = open_session(argv[1], argv[3], argv[2]);
        assert(tp_session_restore(session));
        Emu *e = tp_session_machine(session);
        uint64_t before = e->cycles;
        uint32_t version;
        memcpy(&version, e->a0ram + 7232, 4);
        printf("Restore v%u at %" PRIu64 " cycles / PC %04x\n", version, before, e->pc);
        for (unsigned i = 0; i < 10000; ++i)
            assert(tp_session_tamago_millisecond(session, tp_tamago_run, 0));
        assert(e->cycles - before >= 39999994 && e->cycles - before <= 40000006);
        uint32_t crc, bytes;
        assert(tp_session_fingerprint(session, &crc, &bytes));
        printf("Continued at %" PRIu64 " PC %04x CRC %08x\n",e->cycles,e->pc,crc);
        tp_session_close(session);
        return 0;
    }
    if (argc != 5) return 2;
    TpSession *left = open_session(argv[1], argv[3], argv[2]);
    TpSession *right = open_session(argv[1], argv[4], argv[2]);
    unsigned audio = 0;
    uint32_t crc, bytes, resumed_crc, resumed_bytes;
    for (unsigned ms = 0; ms < 26000; ++ms) {
        uint8_t buttons = buttons_at(ms);
        assert(tp_session_tamago_millisecond(left, tp_tamago_run, buttons));
        assert(tp_session_tamago_millisecond(right, tp_tamago_run, buttons));
        const int16_t *pcm = tp_session_pcm(left);
        assert(!memcmp(pcm, tp_session_pcm(right), 48 * sizeof *pcm));
        for (unsigned i = 0; i < 48; ++i) audio += pcm[i] != 0;
        if (ms == 16005 || ms == 22001) {
            assert(tp_session_fingerprint(left, &crc, &bytes));
            assert(tp_session_save(left));
            tp_session_close(left);
            left = open_session(argv[1], argv[3], argv[2]);
            assert(tp_session_restore(left));
            assert(tp_session_fingerprint(left, &resumed_crc, &resumed_bytes));
            assert(crc == resumed_crc && bytes == resumed_bytes);
            static uint16_t preview[128 * 128];
            assert(tp_session_saved_preview(argv[3], argv[2], preview));
            assert(!memcmp(preview, tp_session_pixels(left), sizeof preview));
        }
    }
    assert(audio && tp_session_machine(left)->lcd_writes > 20);
    assert(tp_session_fingerprint(left, &crc, &bytes));
    assert(tp_session_fingerprint(right, &resumed_crc, &resumed_bytes));
    assert(crc == resumed_crc && bytes == resumed_bytes);
    TpGoV1 snapshot;
    memcpy(&snapshot, tp_session_machine(left)->a0ram, sizeof snapshot);
    assert(snapshot.version == 2);
    unsigned eeprom_bytes = 0;
    for (unsigned i = 0; i < sizeof snapshot.nv; ++i) eeprom_bytes += snapshot.nv[i] != 0;
    assert(eeprom_bytes > 0);
    printf("Tama-Go setup, PCM and two on-disk restores matched (%u EEPROM bytes, %u nonzero PCM samples)\n",
           eeprom_bytes, audio);
    tp_session_close(right);
    tp_session_close(left);
}
