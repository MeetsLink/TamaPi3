#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native_runtime.h"
#include "pcm.h"
#include "flash_seed.h"

typedef struct Context {
    Emu machine;
    uint16_t gram[128][128];
    uint8_t overlay[OVL_SLOTS * OVL_SIZE];
    uint8_t *blocks[128];
    TpPcm pcm;
    struct Context *next;
} Context;

typedef struct TraceRecord {
    uint32_t pc;
    uint16_t words[3];
    uint8_t count, in_slot;
    uint64_t hits;
    uint32_t successors[32];
    uint8_t successor_count, successor_overflow;
} TraceRecord;

typedef struct CodeImage {
    uint32_t base, bytes;
    uint8_t data[1024 + 12];
    uint8_t entries[1024 / 8];
    struct CodeImage *next;
} CodeImage;

static Context *contexts;
static TraceRecord *records;
static size_t record_capacity, record_count;
static TraceRecord *step_record;
static uint64_t instructions;
static bool tracing;
static CodeImage *code_images, *current_code_image[48];
static uint64_t dirty_code_pages;
static const char *trace_rom_sha256;

typedef struct ButtonEvent { unsigned millisecond, buttons; } ButtonEvent;
static ButtonEvent *button_events;
static size_t button_event_count;

static bool load_button_events(const char *path, unsigned milliseconds)
{
    FILE *file = fopen(path, "r");
    if (!file) return false;
    size_t capacity = 0;
    char line[128];
    bool ok = true;
    while (fgets(line, sizeof line, file)) {
        unsigned ms, buttons;
        char extra;
        if (sscanf(line, "%u %u %c", &ms, &buttons, &extra) != 2 || ms >= milliseconds
            || buttons > 7 || (button_event_count && ms <= button_events[button_event_count - 1].millisecond)) {
            ok = false; break;
        }
        if (button_event_count == capacity) {
            capacity = capacity ? capacity * 2 : 64;
            ButtonEvent *grown = realloc(button_events, capacity * sizeof *grown);
            if (!grown) { ok = false; break; }
            button_events = grown;
        }
        button_events[button_event_count++] = (ButtonEvent){ms, buttons};
    }
    ok = ok && !ferror(file) && button_event_count;
    fclose(file);
    return ok;
}

static const uint8_t *ram_region(Emu *e, unsigned region, uint32_t *base, uint32_t *bytes, unsigned *slot)
{
    if (region == 0) { *base = e->dev.a0ram_base; *bytes = e->dev.a0ram_size; *slot = 0; return e->a0ram; }
    if (region == 1) { *base = e->dev.ivram_base; *bytes = e->dev.ivram_size; *slot = 32; return e->ivram; }
    *base = e->dev.dstram_base; *bytes = e->dev.dstram_size; *slot = 44; return e->dstram;
}

void tp_observe_ram_write(Emu *e, uint32_t address, unsigned count)
{
    if (!tracing) return;
    for (unsigned region = 0; region < 3; ++region) {
        uint32_t base, bytes; unsigned slot;
        (void)ram_region(e, region, &base, &bytes, &slot);
        uint32_t offset = address - base;
        if (offset >= bytes) continue;
        uint32_t last = offset + count - 1;
        if (last >= bytes) last = bytes - 1;
        unsigned first = offset >= 12 ? (offset - 12) / 1024 : 0;
        for (unsigned page = first; page <= last / 1024; ++page)
            if (current_code_image[slot + page]) dirty_code_pages |= UINT64_C(1) << (slot + page);
    }
}

static void observe_code_image(Emu *e, uint32_t pc)
{
    for (unsigned region = 0; region < 3; ++region) {
        uint32_t base, bytes; unsigned slot;
        const uint8_t *ram = ram_region(e, region, &base, &bytes, &slot);
        uint32_t offset = pc - base;
        if (offset >= bytes) continue;
        uint32_t start = offset & ~1023u;
        unsigned index = slot + start / 1024;
        CodeImage *image = current_code_image[index];
        if (!image || (dirty_code_pages & (UINT64_C(1) << index))) {
            size_t count = bytes - start;
            if (count > sizeof image->data) count = sizeof image->data;
            image = code_images;
            while (image && (image->base != base + start || image->bytes != count || memcmp(image->data, ram + start, count))) image = image->next;
            if (!image) {
                image = calloc(1, sizeof *image);
                if (!image) { perror("original RAM code snapshot"); exit(2); }
                image->base = base + start;
                image->bytes = (uint32_t)count;
                memcpy(image->data, ram + start, count);
                image->next = code_images;
                code_images = image;
            }
            current_code_image[index] = image;
            dirty_code_pages &= ~(UINT64_C(1) << index);
        }
        unsigned entry = offset - start;
        image->entries[entry >> 3] |= (uint8_t)(1u << (entry & 7));
        return;
    }
}

static void before_audio(void *context, uint64_t cycles) { tp_pcm_advance(context, cycles); }
static void after_audio(void *context, uint32_t frequency) { tp_pcm_tone(context, frequency); }

static Context *find_context(Emu *machine)
{
    for (Context *c = contexts; c; c = c->next)
        if (&c->machine == machine) return c;
    return NULL;
}

static uint8_t *writable_block(Emu *machine, unsigned block)
{
    Context *c = find_context(machine);
    if (!c || block >= machine->dev.rom_size / 65536u) return NULL;
    if (!c->blocks[block]) {
        c->blocks[block] = malloc(65536);
        if (!c->blocks[block]) return NULL;
        memcpy(c->blocks[block], machine->rom_src[block], 65536);
        machine->rom_src[block] = c->blocks[block];
        tc_blk_update(machine, block);
    }
    return c->blocks[block];
}

static bool reference_flash_bytes(void *context, unsigned block, unsigned offset,
    const uint8_t *bytes, size_t count)
{
    uint8_t *data = writable_block(context, block);
    if (!data || offset > 65536 || count > 65536u - offset) return false;
    memcpy(data + offset, bytes, count);
    return true;
}

static int evict_sector(Emu *machine)
{
    for (int i = 0; i < machine->ovl.n; ++i) {
        unsigned base = machine->ovl.base[i];
        if (base == UINT32_MAX) continue;
        uint8_t *block = writable_block(machine, base >> 16);
        if (!block) return 0;
        memcpy(block + (base & 65535), machine->ovl.mem[i], OVL_SIZE);
        tc_ovl_free(machine, i);
        return 1;
    }
    return 0;
}

static int erase_block(Emu *machine, uint32_t base)
{
    uint8_t *block = writable_block(machine, base >> 16);
    if (!block) return 0;
    memset(block, 255, 65536);
    return 1;
}

static Context *new_context(const uint8_t *rom, TpMachineProfile profile)
{
    Context *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->next = contexts;
    contexts = c;
    tp_machine_profile_init(&c->machine.dev, profile);
    tc_init(&c->machine, rom, c->gram, c->overlay, OVL_SLOTS);
    c->machine.audio_before = before_audio;
    c->machine.audio_after = after_audio;
    c->machine.audio_context = &c->pcm;
    return c;
}

static uint32_t hash_bytes(uint32_t hash, const void *data, size_t bytes)
{
    const uint8_t *p = data;
    for (size_t i = 0; i < bytes; ++i) hash = (hash ^ p[i]) * 16777619u;
    return hash;
}

void tp_observe_instruction(Emu *machine, uint32_t pc, int in_slot)
{
    if (!tracing) return;
    if (!in_slot) step_record = NULL;
    observe_code_image(machine, pc);
    ++instructions;
    TraceRecord value = { .pc = pc, .in_slot = (uint8_t)in_slot, .hits = 1 };
    int saved_busy = machine->flash_busy;
    bool saved_toggle = machine->flash_toggle;
    for (unsigned i = 0; i < 3; ++i) {
        value.words[i] = mem_read16(machine, pc + i * 2);
        value.count++;
        if ((value.words[i] >> 13) != 6) break;
    }
    machine->flash_busy = saved_busy;
    machine->flash_toggle = saved_toggle;
    uint32_t hash = hash_bytes(2166136261u, &value.pc, sizeof value.pc);
    hash = hash_bytes(hash, value.words, sizeof value.words);
    size_t slot = hash & (record_capacity - 1);
    for (size_t searched = 0; searched < record_capacity; ++searched) {
        TraceRecord *record = records + slot;
        if (!record->count) {
            *record = value;
            if (!in_slot) step_record = record;
            if (++record_count * 4 > record_capacity * 3) {
                fprintf(stderr, "instruction trace capacity exhausted\n");
                exit(2);
            }
            return;
        }
        if (record->pc == value.pc && record->count == value.count
            && !memcmp(record->words, value.words, sizeof value.words)) {
            record->in_slot |= value.in_slot;
            ++record->hits;
            if (!in_slot) step_record = record;
            return;
        }
        slot = (slot + 1) & (record_capacity - 1);
    }
    exit(2);
}

void tp_observe_successor(Emu *e)
{
    if (!tracing || !step_record || e->stopped) return;
    TraceRecord *record = step_record;
    step_record = NULL;
    uint32_t sequential = record->pc + record->count * 2u;
    uint32_t target = e->pc & 0x0fffffffu;
    if (target == sequential) return;
    for (unsigned i = 0; i < record->successor_count; ++i)
        if (record->successors[i] == target) return;
    if (record->successor_count == sizeof record->successors / sizeof record->successors[0]) {
        record->successor_overflow = true;
        return;
    }
    record->successors[record->successor_count++] = target;
}

static bool equal_state(const Context *left, const Context *right)
{
    const Emu *a = &left->machine, *b = &right->machine;
    if (memcmp(a->r, b->r, sizeof a->r) || a->sp != b->sp || a->alr != b->alr
        || a->ahr != b->ahr || a->pc != b->pc || tp_psr(a) != tp_psr(b)
        || a->ttbr != b->ttbr || a->idir != b->idir || a->dbbr != b->dbbr
        || a->cycles != b->cycles || a->halted != b->halted
        || a->halt_hard != b->halt_hard || a->wake_at != b->wake_at
        || a->stopped != b->stopped || a->pending_irq != b->pending_irq
        || a->pending_level != b->pending_level || a->wake_req != b->wake_req
        || a->last_tick != b->last_tick || a->flash_state != b->flash_state
        || a->flash_busy != b->flash_busy || a->flash_autoselect != b->flash_autoselect
        || a->flash_op_data != b->flash_op_data || a->flash_toggle != b->flash_toggle
        || a->lcd_writes != b->lcd_writes || a->rtc_cyc != b->rtc_cyc
        || a->rtc_irq_cyc != b->rtc_irq_cyc || memcmp(&a->cmu, &b->cmu, sizeof a->cmu)
        || memcmp(a->a0ram, b->a0ram, sizeof a->a0ram)
        || memcmp(a->ivram, b->ivram, sizeof a->ivram)
        || memcmp(a->dstram, b->dstram, sizeof a->dstram)
        || memcmp(a->ioram, b->ioram, sizeof a->ioram)
        || memcmp(a->t16, b->t16, sizeof a->t16)
        || memcmp(&a->pn512, &b->pn512, sizeof a->pn512)
        || memcmp(&a->lcd.cmd, &b->lcd.cmd, sizeof(Lcd) - offsetof(Lcd, cmd))
        || a->ovl.n != b->ovl.n || memcmp(a->ovl.base, b->ovl.base, sizeof a->ovl.base)
        || memcmp(left->gram, right->gram, sizeof left->gram)
        || memcmp(left->overlay, right->overlay, sizeof left->overlay)
        || memcmp(&left->pcm, &right->pcm, sizeof left->pcm)) return false;
    for (unsigned i = 0; i < 128; ++i) {
        if (!!left->blocks[i] != !!right->blocks[i]) return false;
        if (left->blocks[i] && memcmp(left->blocks[i], right->blocks[i], 65536)) return false;
    }
    return true;
}

static void print_difference(const Emu *a, const Emu *b, uint32_t before)
{
    fprintf(stderr, "difference at original PC=%08" PRIx32
        " reference PC=%08" PRIx32 " cycles=%" PRIu64 " psr=%08" PRIx32
        " native PC=%08" PRIx32 " cycles=%" PRIu64 " psr=%08" PRIx32
        " stop=%08" PRIx32 "\n", before, a->pc, a->cycles, tp_psr(a),
        b->pc, b->cycles, tp_psr(b), b->stop_code);
    for (unsigned i = 0; i < 16; ++i)
        if (a->r[i] != b->r[i]) fprintf(stderr, "r%u reference=%08x native=%08x\n", i, a->r[i], b->r[i]);
#define FIELD(name) if (a->name != b->name) fprintf(stderr, #name " reference=%llu native=%llu\n", (unsigned long long)a->name, (unsigned long long)b->name)
    FIELD(sp); FIELD(alr); FIELD(ahr); FIELD(ttbr); FIELD(idir); FIELD(dbbr);
    FIELD(last_tick); FIELD(halted); FIELD(halt_hard); FIELD(wake_at);
    FIELD(pending_irq); FIELD(pending_level); FIELD(wake_req); FIELD(lcd_writes);
    FIELD(flash_state); FIELD(flash_busy); FIELD(flash_autoselect); FIELD(flash_toggle);
    FIELD(rtc_cyc); FIELD(rtc_irq_cyc);
#undef FIELD
    for (unsigned i = 0; i < sizeof a->a0ram; ++i)
        if (a->a0ram[i] != b->a0ram[i]) { fprintf(stderr, "RAM[%04x] reference=%02x native=%02x\n", i, a->a0ram[i], b->a0ram[i]); break; }
    for (unsigned i = 0; i < sizeof a->ioram; ++i)
        if (a->ioram[i] != b->ioram[i]) { fprintf(stderr, "I/O[%04x] reference=%02x native=%02x\n", i, a->ioram[i], b->ioram[i]); break; }
}

static int write_trace(const char *path)
{
    FILE *file = fopen(path, "w");
    if (!file) return -1;
    if (trace_rom_sha256)
        fprintf(file, "{\"type\":\"metadata\",\"format\":1,\"rom_sha256\":\"%s\"}\n", trace_rom_sha256);
    for (size_t i = 0; i < record_capacity; ++i) {
        TraceRecord *r = records + i;
        if (!r->count) continue;
        fprintf(file, "{\"pc\":%" PRIu32 ",\"words\":[", r->pc);
        for (unsigned j = 0; j < r->count; ++j)
            fprintf(file, "%s%u", j ? "," : "", r->words[j]);
        fprintf(file, "],\"in_slot\":%s,\"hits\":%" PRIu64 ",\"successors\":[", r->in_slot ? "true" : "false", r->hits);
        for (unsigned j = 0; j < r->successor_count; ++j)
            fprintf(file, "%s%" PRIu32, j ? "," : "", r->successors[j]);
        fprintf(file, "],\"successor_overflow\":%s}\n", r->successor_overflow ? "true" : "false");
    }
    for (CodeImage *image = code_images; image; image = image->next) {
        fprintf(file, "{\"ram_base\":%" PRIu32 ",\"ram_data\":\"", image->base);
        for (unsigned i = 0; i < image->bytes; ++i) fprintf(file, "%02x", image->data[i]);
        fputs("\",\"entries\":[", file);
        bool first = true;
        for (unsigned i = 0; i < 1024; ++i) if (image->entries[i >> 3] & (1u << (i & 7))) {
            fprintf(file, "%s%" PRIu32, first ? "" : ",", image->base + i); first = false;
        }
        fputs("]}\n", file);
    }
    int result = ferror(file) ? -1 : 0;
    if (fclose(file)) result = -1;
    return result;
}

static int write_reference_frame(const char *trace_path, const Emu *e)
{
    size_t capacity = strlen(trace_path) + 11;
    char *path = malloc(capacity);
    if (!path) return -1;
    snprintf(path, capacity, "%s.frame.txt", trace_path);
    FILE *file = fopen(path, "w");
    free(path);
    if (!file) return -1;
    fprintf(file, "FRAME 128 128 %u %u %u\n", e->lcd.sleep_out && e->lcd.disp_on,
        (unsigned)e->lcd.inverted, !!(e->lcd.madctl & 8));
    for (unsigned y = 0; y < 128; ++y) {
        for (unsigned x = 0; x < 128; ++x) fprintf(file, "%04x", e->lcd.gram[y][x]);
        fputc('\n', file);
    }
    bool ok = !ferror(file);
    if (fclose(file)) ok = false;
    return ok ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: reference_runner ROM MILLISECONDS TRACE_PATH verify|verify-ms|trace [BUTTON_MASK [ROM_SHA256 [BUTTON_EVENT_FILE|- [ORIGINAL_FLASH_ARCHIVE|- [PROFILE]]]]]\n");
        return 2;
    }
    char *end;
    unsigned long milliseconds = strtoul(argv[2], &end, 10);
    if (*end || !milliseconds || milliseconds > 86400000) return 2;
    bool single_step = !strcmp(argv[4], "verify");
    bool verify = single_step || !strcmp(argv[4], "verify-ms");
    if (!verify && strcmp(argv[4], "trace")) return 2;
    unsigned buttons = argc > 5 ? (unsigned)strtoul(argv[5], NULL, 0) : 0;
    if (buttons > 7) return 2;
    if (argc > 6) {
        if (strlen(argv[6]) != 64 || strspn(argv[6], "0123456789abcdef") != 64) return 2;
        trace_rom_sha256 = argv[6];
    }
    if (argc > 7 && strcmp(argv[7], "-") && !load_button_events(argv[7], (unsigned)milliseconds)) {
        fprintf(stderr, "invalid original-game button event file\n"); return 2;
    }
    TpMachineProfile profile = TP_MACHINE_IDL;
    if (argc > 9 && !tp_machine_profile_parse(argv[9], &profile)) {
        fprintf(stderr, "unknown machine profile: %s\n", argv[9]); return 2;
    }
    FILE *input = fopen(argv[1], "rb");
    if (!input) { perror(argv[1]); return 2; }
    DeviceProfile device;
    tp_machine_profile_init(&device, profile);
    uint8_t *rom = malloc(device.rom_size);
    if (profile == TP_MACHINE_TAMAGO || !rom || fread(rom, 1, device.rom_size, input) != device.rom_size || fgetc(input) != EOF) {
        fprintf(stderr, "expected a %u-byte S1C33 firmware image for this profile\n", (unsigned)device.rom_size);
        fclose(input);
        free(rom);
        return 2;
    }
    fclose(input);
    tc_ovl_evict = evict_sector;
    tc_big_erase = erase_block;
    Context *reference = new_context(rom, profile);
    Context *native = verify ? new_context(rom, profile) : NULL;
    if (!reference || (verify && !native)) return 2;
    if (argc > 8 && strcmp(argv[8], "-")) {
        if (!trace_rom_sha256 || !tp_flash_seed_apply(argv[8], trace_rom_sha256, &reference->machine, reference_flash_bytes)
            || (native && !tp_flash_seed_apply(argv[8], trace_rom_sha256, &native->machine, reference_flash_bytes))) {
            fprintf(stderr, "Cannot import the verified original Flash backup\n"); return 2;
        }
        cpu_reset(&reference->machine);
        if (native) cpu_reset(&native->machine);
    }
    record_capacity = 1u << 20;
    records = calloc(record_capacity, sizeof *records);
    if (!records) return 2;
    tracing = true;
    uint32_t remainder = 0;
    uint32_t pcm_hash = 2166136261u;
    uint64_t steps = 0;
    size_t input_event = 0;
    for (unsigned long ms = 0; ms < milliseconds; ++ms) {
        while (input_event < button_event_count && button_events[input_event].millisecond <= ms)
            buttons = button_events[input_event++].buttons;
        Emu *e = &reference->machine;
        periph_buttons(e, (uint8_t)buttons);
        periph_rtc_ms(e);
        if (native) { periph_buttons(&native->machine, (uint8_t)buttons); periph_rtc_ms(&native->machine); }
        unsigned hz = e->cmu.mclk_hz ? e->cmu.mclk_hz : e->dev.osc3_hz;
        remainder += hz;
        uint64_t until = e->cycles + remainder / 1000;
        remainder %= 1000;
        tp_pcm_begin(&reference->pcm, e->cycles, hz, periph_tone_hz(e));
        if (native) tp_pcm_begin(&native->pcm, native->machine.cycles, hz, periph_tone_hz(&native->machine));
        while (e->cycles < until && !e->stopped) {
            uint32_t before = e->pc;
            uint64_t budget = e->cycles + 1;
            if (!single_step && e->halted) budget = until;
            if (tp_prepare(e, budget)) tp_reference_step(e);
            ++steps;
            if (native && single_step) {
                tracing = false;
                tp_native_run(&native->machine, budget);
                tracing = true;
                if (!equal_state(reference, native)) {
                    print_difference(e, &native->machine, before);
                    write_trace(argv[3]);
                    return 1;
                }
            }
        }
        if (e->stopped) {
            fprintf(stderr, "reference stopped PC=%08x code=%08x\n", e->stop_pc, e->stop_code);
            write_trace(argv[3]);
            return 1;
        }
        if (native && !single_step) {
            tracing = false;
            tp_native_run(&native->machine, until);
            tracing = true;
            if (!equal_state(reference, native)) {
                print_difference(e, &native->machine, e->pc);
                write_trace(argv[3]);
                return 1;
            }
        }
        const int16_t *pcm = tp_pcm_finish(&reference->pcm);
        pcm_hash = hash_bytes(pcm_hash, pcm, sizeof reference->pcm.samples);
        if (native && memcmp(pcm, tp_pcm_finish(&native->pcm), sizeof native->pcm.samples)) {
            fprintf(stderr, "source PCM differs at millisecond %lu\n", ms);
            return 1;
        }
    }
    if (write_trace(argv[3])) { perror(argv[3]); return 2; }
    Emu *e = &reference->machine;
    if (write_reference_frame(argv[3], e)) { perror("original frame export"); return 2; }
    printf("{\"mode\":\"%s\",\"milliseconds\":%lu,\"cycles\":%" PRIu64
        ",\"steps\":%" PRIu64 ",\"instructions\":%" PRIu64
        ",\"unique_instructions\":%zu,\"pc\":%" PRIu32
        ",\"gram_hash\":%" PRIu32 ",\"pcm_hash\":%" PRIu32 ",\"lcd_writes\":%" PRIu64 "}\n",
        argv[4], milliseconds, e->cycles, steps, instructions,
        record_count, e->pc, hash_bytes(2166136261u, reference->gram, sizeof reference->gram), pcm_hash, e->lcd_writes);
    while (contexts) {
        Context *next = contexts->next;
        for (unsigned i = 0; i < 128; ++i) free(contexts->blocks[i]);
        free(contexts);
        contexts = next;
    }
    free(records);
    while (code_images) { CodeImage *next = code_images->next; free(code_images); code_images = next; }
    free(rom);
    free(button_events);
    return 0;
}
