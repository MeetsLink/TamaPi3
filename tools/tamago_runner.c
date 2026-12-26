#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "module_api.h"

void tp_tamago_run(Emu *e, uint8_t buttons, int16_t *samples);

void tp_fail(Emu *e, uint32_t pc, uint32_t reason)
{
    e->stopped = true;
    e->stop_pc = pc;
    e->stop_code = reason;
}

static uint32_t hash(uint32_t previous, const void *data, size_t count)
{
    const uint8_t *bytes = data;
    while (count--) previous = (previous ^ *bytes++) * 16777619u;
    return previous;
}

int main(int argc, char **argv)
{
    if (argc != 5) return 2;
    static uint8_t rom[TP_TAMAGO_ROM_BYTES];
    static uint16_t frame[128][128], copy_frame[128][128];
    static Emu game, restored;
    FILE *image = fopen(argv[1], "rb");
    if (!image) return 2;
    bool valid = fread(rom, sizeof rom, 1, image) == 1 && fgetc(image) == EOF;
    fclose(image);
    if (!valid) return 2;
    FILE *replay = fopen(argv[4], "r");
    if (!replay) return 2;
    unsigned length = (unsigned)strtoul(argv[2], NULL, 10);
    unsigned buttons = (unsigned)strtoul(argv[3], NULL, 10);
    unsigned input_at, input_mask;
    bool input = fscanf(replay, "%u %u", &input_at, &input_mask) == 2;
    game.rom = rom;
    game.lcd.gram = frame;
    unsigned audible = 0, checkpoint = length / 2;
    uint32_t pcm_hash = 2166136261u;
    for (unsigned ms = 0; ms < length; ++ms) {
        while (input && ms == input_at) {
            buttons = input_mask;
            input = fscanf(replay, "%u %u", &input_at, &input_mask) == 2;
        }
        if (ms == checkpoint) {
            restored = game;
            memcpy(copy_frame, frame, sizeof frame);
            restored.lcd.gram = copy_frame;
        }
        int16_t pcm[48], copy_pcm[48];
        tp_tamago_run(&game, (uint8_t)buttons, pcm);
        if (game.stopped) { valid = false; break; }
        pcm_hash = hash(pcm_hash, pcm, sizeof pcm);
        for (unsigned i = 0; i < sizeof pcm / sizeof *pcm; ++i) audible += pcm[i] != 0;
        if (ms >= checkpoint) {
            tp_tamago_run(&restored, (uint8_t)buttons, copy_pcm);
            if (restored.stopped || restored.pc != game.pc || restored.cycles != game.cycles
                || restored.lcd_writes != game.lcd_writes || memcmp(restored.a0ram, game.a0ram, sizeof game.a0ram)
                || memcmp(copy_pcm, pcm, sizeof pcm) || memcmp(copy_frame, frame, sizeof frame)) {
                fprintf(stderr, "Tama-Go checkpoint diverged at %u ms\n", ms);
                valid = false;
                break;
            }
        }
    }
    fclose(replay);
    if (!valid || !game.lcd_writes) return 1;
    printf("{\"milliseconds\":%u,\"cycles\":%" PRIu64 ",\"pc\":%" PRIu32 ","
           "\"lcd_writes\":%" PRIu64 ",\"gram_hash\":%" PRIu32 ",\"pcm_hash\":%" PRIu32 ","
           "\"audible_samples\":%u,\"checkpoint_ms\":%u,\"checkpoint_matches\":true}\n",
        length, game.cycles, game.pc, game.lcd_writes, hash(2166136261u, frame, sizeof frame),
        pcm_hash, audible, checkpoint);
    return 0;
}
