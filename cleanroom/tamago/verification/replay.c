/* Candidate-side reader for a byte stream of observations. No reference headers. */
#include "tg.h"

#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CPU = 18, RAM = 1536, LCD = 512, EEPROM = 4096, SAMPLES = 48,
       RECORD = CPU + RAM + LCD * 2 + EEPROM + SAMPLES * 2 };
struct blob { uint8_t *p; size_t n; };

static void fail(const char *message)
{
    fprintf(stderr, "ERROR %s\n", message);
    exit(2);
}

static struct blob read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END))
        fail(path);
    long n = ftell(f);
    if (n <= 0 || fseek(f, 0, SEEK_SET))
        fail(path);
    uint8_t *p = malloc((size_t)n);
    if (!p || fread(p, 1, (size_t)n, f) != (size_t)n || fclose(f))
        fail(path);
    return (struct blob){ p, (size_t)n };
}

static struct blob figure(const char *folder, unsigned id)
{
    DIR *dir = opendir(folder);
    if (!dir)
        fail(folder);
    char prefix[16];
    snprintf(prefix, sizeof prefix, "(%02u)", id);
    struct dirent *entry;
    struct blob chip = {0};
    while ((entry = readdir(dir))) {
        const char *name = entry->d_name;
        size_t len = strlen(name);
        if (len < 8 || strncmp(name, prefix, strlen(prefix)) || strcmp(name + len - 4, ".bin"))
            continue;
        if (chip.p)
            fail("ambiguous figure filename");
        size_t size = strlen(folder) + len + 2;
        char *path = malloc(size);
        if (!path)
            fail("out of memory");
        snprintf(path, size, "%s/%s", folder, name);
        chip = read_file(path);
        free(path);
    }
    closedir(dir);
    if (!chip.p)
        fail(prefix);
    return chip;
}

static uint64_t little(const uint8_t *p, unsigned count)
{
    uint64_t x = 0;
    while (count)
        x = (x << 8) | p[--count];
    return x;
}

static tg_cpu decode(const uint8_t *r)
{
    return (tg_cpu){ .cycles = little(r, 8), .pc = (uint16_t)little(r + 8, 2),
                     .a = r[10], .x = r[11], .y = r[12], .sp = r[13],
                     .p = r[14], .bank = r[15], .sleeping = r[16], .fault = r[17] };
}

static void print_cpu(const char *label, tg_cpu c)
{
    fprintf(stderr, "%s  cycles=%" PRIu64 " pc=%04x a=%02x x=%02x y=%02x sp=%02x"
            " p=%02x bank=%u sleep=%u fault=%u\n", label, c.cycles, c.pc, c.a,
            c.x, c.y, c.sp, c.p, c.bank, c.sleeping, c.fault);
}

static int mismatch(tg_cpu a, tg_cpu b)
{
    return a.cycles != b.cycles || a.pc != b.pc || a.a != b.a || a.x != b.x ||
           a.y != b.y || a.sp != b.sp || ((a.p ^ b.p) & 0xcf) || a.bank != b.bank ||
           a.sleeping != b.sleeping || a.fault != b.fault;
}

static int diff_block(const char *name, const uint8_t *ref, const uint8_t *candidate, size_t size)
{
    if (!candidate)
        fail("missing public memory view");
    if (!memcmp(ref, candidate, size))
        return 0;
    size_t count = 0;
    for (size_t i = 0; i < size; i++) {
        if (ref[i] != candidate[i] && !count++)
            fprintf(stderr, "%s+0x%03zx ref=%02x got=%02x", name, i, ref[i], candidate[i]);
    }
    fprintf(stderr, " changed_bytes=%zu\n", count);
    return 1;
}

static void record(const tg_machine *m, tg_cpu c, const int16_t *pcm)
{
    const uint8_t regs[] = {c.a, c.x, c.y, c.sp, c.p, c.bank, c.sleeping, c.fault};
    if (!fwrite(&c.cycles, 8, 1, stdout) || !fwrite(&c.pc, 2, 1, stdout) ||
        !fwrite(regs, sizeof regs, 1, stdout) || !fwrite(tg_ram(m), RAM, 1, stdout) ||
        !fwrite(tg_lcd(m), LCD, 1, stdout) || !fwrite(tg_display(m), LCD, 1, stdout) ||
        !fwrite(tg_eeprom(m), EEPROM, 1, stdout) || !fwrite(pcm, SAMPLES * 2, 1, stdout))
        fail("observation write error");
}

int main(int argc, char **argv)
{
    int capture = argc == 5 && !strcmp(argv[4], "--capture");
    if (argc != 4 && !capture)
        fail("expected INPUT ROM FIGURES [--capture]");
    const uint16_t endian = 1;
    if (capture && !*(const uint8_t *)&endian)
        fail("capture requires a little-endian host");
    struct blob inputs = read_file(argv[1]), rom = read_file(argv[2]), chips[15] = {0};
    if (inputs.n % 2)
        fail("truncated input");
    tg_machine *m = calloc(1, tg_size());
    if (!m || tg_init(m, rom.p, rom.n))
        fail("candidate initialization failed");
    uint8_t r[RECORD], last[LCD] = {0};
    tg_cpu prev = {0};
    size_t pressed = 0, changes = 0, audio_ms = 0, frames = 0, sleeping = 0;
    unsigned attached = 0;
    for (size_t ms = 1; ms <= inputs.n / 2; ms++) {
        unsigned keys = inputs.p[2 * ms - 2], chip = inputs.p[2 * ms - 1];
        if (keys > 7 || (chip && (chip < 3 || chip > 14)))
            fail("invalid input");
        if (chip != attached) {
            if (chip && !chips[chip].p)
                chips[chip] = figure(argv[3], chip);
            tg_attach(m, chips[chip].p, chips[chip].n);
            attached = chip;
            changes++;
        }
        if (!capture && fread(r, 1, sizeof r, stdin) != sizeof r) {
            fprintf(stderr, "ERROR incomplete reference at ms=%zu\n", ms);
            return 2;
        }
        int16_t pcm[SAMPLES] = {0};
        int rc = tg_tick(m, (uint8_t)keys, pcm);
        tg_cpu got = {0};
        tg_inspect(m, &got);
        if (capture) {
            if (rc || got.fault) {
                fprintf(stderr, "FAIL ms=%zu keys=%u figure=%u tick=%d\n", ms, keys, chip, rc);
                print_cpu("got ", got);
                return 1;
            }
            record(m, got, pcm);
            continue;
        }
        tg_cpu ref = decode(r);
        const uint8_t *lcd = r + CPU + RAM, *visible = lcd + LCD;
        const uint8_t *eeprom = visible + LCD, *sound = eeprom + EEPROM;
        int bad = rc || ref.fault || mismatch(ref, got);
        if (!rc) {
            bad |= diff_block("ram", r + CPU, tg_ram(m), RAM);
            bad |= diff_block("lcd", lcd, tg_lcd(m), LCD);
            bad |= diff_block("display", visible, tg_display(m), LCD);
            bad |= diff_block("eeprom", eeprom, tg_eeprom(m), EEPROM);
            int nonzero = 0;
            for (unsigned i = 0; i < SAMPLES; i++) {
                int16_t expected = (int16_t)little(sound + 2 * i, 2);
                nonzero |= pcm[i] != 0;
                if (pcm[i] != expected) {
                    fprintf(stderr, "pcm[%u] ref=%d got=%d\n", i, expected, pcm[i]);
                    bad = 1;
                    break;
                }
            }
            audio_ms += nonzero;
        }
        if (bad) {
            fprintf(stderr, "FAIL ms=%zu keys=%u figure=%u tick=%d\n", ms, keys, chip, rc);
            if (ms > 1)
                print_cpu("prev", prev);
            print_cpu("ref ", ref);
            print_cpu("got ", got);
            return 1;
        }
        pressed += keys != 0;
        sleeping += got.sleeping != 0;
        frames += memcmp(last, visible, LCD) != 0;
        memcpy(last, visible, LCD);
        prev = ref;
    }
    if (capture) {
        if (fflush(stdout))
            fail("observation flush error");
    } else {
        if (fgetc(stdin) != EOF || ferror(stdin))
            fail("reference length or read error");
        printf("MATCH ms=%zu cycles=%" PRIu64 " pc=%04x pressed_ms=%zu chip_changes=%zu"
               " visible_changes=%zu audio_ms=%zu sleeping_ms=%zu\n", inputs.n / 2,
               prev.cycles, prev.pc, pressed, changes, frames, audio_ms, sleeping);
    }
    free(m);
    free(inputs.p);
    free(rom.p);
    for (int i = 3; i <= 14; i++)
        free(chips[i].p);
    return 0;
}
