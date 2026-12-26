#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_vfs_fat.h"
#include "esp_timer.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#endif
#include "session.h"
#include "pcm.h"
#include "flash_seed.h"

#define ROM_BLOCK_SIZE 65536u
#define ROM_CACHE_MIN_SLOTS 4u
#define ROM_CACHE_MAX_SLOTS 24u
#define ROM_IO_BUFFER_SIZE 16384u
#define SAVE_TASK_STACK_SIZE 12288u
#define SAVE_VERSION 5u

typedef struct RomCache {
    uint8_t *bytes;
    uint32_t block;
    uint64_t used;
    bool dirty;
} RomCache;

struct TpSession {
    Emu *machine;
    TpMachineProfile profile;
    uint8_t *tamago_rom;
    bool tamago_audio;
    uint16_t (*gram)[128];
    uint16_t *preview;
    unsigned preview_madctl;
    bool preview_inverted, preview_valid;
    uint8_t *overlay;
    bool block_present[128];
    bool block_erased[128];
    RomCache cache[ROM_CACHE_MAX_SLOTS];
    uint8_t slot_for_block[128];
    unsigned cache_count;
    uint64_t cache_use;
    uint64_t save_generation;
    uint32_t fixed_payload_bytes;
    struct SaveJob *pending_save;
    uint32_t cycle_remainder;
    TpPcm pcm;
    TpSessionStats stats;
    TpRomVerifier rom_verify;
    void *rom_verify_context;
    int rom_fd;
    int working_fd;
    uint8_t *io_buffer;
    unsigned io_buffer_size;
    char working_path[288];
    char save_directory[256];
    char rom_sha256[65];
    const char *error;
    bool imported_flash;
    TpMemory memory;
    struct TpSession *next;
};

static TpSession *sessions;
static bool finish_autosave(TpSession *s, bool wait);
static bool save_direct(TpSession *s);

static uint64_t storage_time(void)
{
#ifdef ESP_PLATFORM
    return (uint64_t)esp_timer_get_time();
#else
    struct timespec value;
    clock_gettime(CLOCK_MONOTONIC, &value);
    return (uint64_t)value.tv_sec * 1000000u + (uint64_t)value.tv_nsec / 1000u;
#endif
}

static void audio_before(void *context, uint64_t cycles)
{
    TpSession *s = context;
    tp_pcm_advance(&s->pcm, cycles);
}

static void audio_after(void *context, uint32_t frequency)
{
    TpSession *s = context;
    if (frequency && !s->pcm.frequency) ++s->stats.tone_starts;
    tp_pcm_tone(&s->pcm, frequency);
}

static TpSession *session_for(Emu *machine)
{
    for (TpSession *s = sessions; s; s = s->next)
        if (s->machine == machine) return s;
    return NULL;
}

static bool storage_failure(TpSession *s, const char *message)
{
    s->error = message;
    tp_fail(s->machine, s->machine->pc, TP_STOP_STORAGE);
    return false;
}

static bool erased_bytes(const uint8_t *bytes)
{
    for (unsigned i = 0; i < ROM_BLOCK_SIZE; i += sizeof(uint32_t)) {
        uint32_t value;
        memcpy(&value, bytes + i, sizeof value);
        if (value != UINT32_MAX) return false;
    }
    return true;
}

static bool read_rom_block(TpSession *s, int fd, uint32_t block, uint8_t *bytes)
{
    if (lseek(fd, (off_t)block * ROM_BLOCK_SIZE, SEEK_SET) < 0) return false;
    /* Give FatFs the DMA buffer directly. newlib fread refills its own
     * small stream buffer even when the caller requests an entire page. */
    for (unsigned offset = 0; offset < ROM_BLOCK_SIZE;) {
        size_t size = ROM_BLOCK_SIZE - offset;
        if (s->io_buffer && size > s->io_buffer_size) size = s->io_buffer_size;
        ssize_t n = read(fd, s->io_buffer ? s->io_buffer : bytes + offset, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        if (s->io_buffer) memcpy(bytes + offset, s->io_buffer, (size_t)n);
        offset += (unsigned)n;
    }
    return true;
}

static void allocate_rom_io(TpSession *s)
{
#ifdef ESP_PLATFORM
    for (unsigned size = ROM_IO_BUFFER_SIZE; size >= 1024u; size /= 2u) {
        s->io_buffer = heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        if (s->io_buffer) { s->io_buffer_size = size; break; }
    }
#else
    (void)s;
#endif
}

void tp_session_pause_rom_io(TpSession *s, bool paused)
{
#ifdef ESP_PLATFORM
    // The scratch space contains no game state. Return it to the internal
    // DMA heap during phone setup, when the game is already in the menu.
    if (!s) return;
    if (paused) {
        heap_caps_free(s->io_buffer);
        s->io_buffer = NULL;
        s->io_buffer_size = 0;
    } else if (!s->io_buffer) allocate_rom_io(s);
#else
    (void)s;
    (void)paused;
#endif
}

static bool flush_cache(TpSession *s, RomCache *cache)
{
    if (!cache->dirty) return true;
    s->block_erased[cache->block] = erased_bytes(cache->bytes);
    if (s->block_erased[cache->block]) { cache->dirty = false; return true; }
    uint64_t started = storage_time();
    if (lseek(s->working_fd, (off_t)cache->block * ROM_BLOCK_SIZE, SEEK_SET) < 0)
        return storage_failure(s, "Flash working file seek failed");
    for (unsigned offset = 0; offset < ROM_BLOCK_SIZE;) {
        ssize_t n = write(s->working_fd, cache->bytes + offset, ROM_BLOCK_SIZE - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return storage_failure(s, "Flash working file write failed");
        offset += (unsigned)n;
    }
    cache->dirty = false;
    ++s->stats.writes;
    s->stats.io_microseconds += storage_time() - started;
    return true;
}

static RomCache *cache_block(TpSession *s, uint32_t block, bool load)
{
    if (block >= s->machine->dev.rom_size / ROM_BLOCK_SIZE) return NULL;
    unsigned slot = s->slot_for_block[block];
    if (slot) {
        RomCache *cache = &s->cache[slot - 1];
        if (cache->used != s->cache_use) cache->used = ++s->cache_use;
        return cache;
    }
    RomCache *selected = s->cache;
    for (unsigned i = 1; i < s->cache_count; ++i) {
        if (s->cache[i].used < selected->used) selected = s->cache + i;
    }
    if (!flush_cache(s, selected)) return NULL;
    if (selected->block != UINT32_MAX) s->slot_for_block[selected->block] = 0;
    selected->block = UINT32_MAX;
    if (load) {
        if (s->block_erased[block]) memset(selected->bytes, 255, ROM_BLOCK_SIZE);
        else {
            int source = s->block_present[block] ? s->working_fd : s->rom_fd;
            uint64_t started = storage_time();
            if (!read_rom_block(s, source, block, selected->bytes)) {
                storage_failure(s, "ROM or Flash working file read failed");
                return NULL;
            }
            ++s->stats.reads;
            s->stats.io_microseconds += storage_time() - started;
            if (!s->block_present[block] && s->rom_verify
                && !s->rom_verify(s->rom_verify_context, block, selected->bytes, ROM_BLOCK_SIZE)) {
                storage_failure(s, "Original ROM page checksum mismatch");
                return NULL;
            }
        }
    }
    selected->block = block;
    s->slot_for_block[block] = (uint8_t)(selected - s->cache + 1);
    selected->used = ++s->cache_use;
    return selected;
}

static const uint8_t *rom_page(void *context, uint32_t offset)
{
    TpSession *s = context;
    RomCache *cache = cache_block(s, offset >> 16, true);
    if (!cache) {
        memset(s->cache[0].bytes, 255, ROM_BLOCK_SIZE);
        return s->cache[0].bytes + (offset & 65535u);
    }
    return cache->bytes + (offset & 65535u);
}

void tp_session_expand_rom_cache(TpSession *s, size_t extra_bytes)
{
    if (!s || s->profile == TP_MACHINE_TAMAGO) return;
    size_t count = s->cache_count + extra_bytes / ROM_BLOCK_SIZE;
    if (count > ROM_CACHE_MAX_SLOTS) count = ROM_CACHE_MAX_SLOTS;
    while (s->cache_count < count) {
        uint8_t *bytes = s->memory.allocate(ROM_BLOCK_SIZE, false);
        if (!bytes) break;
        s->cache[s->cache_count++] = (RomCache){.bytes = bytes, .block = UINT32_MAX};
    }
}

static uint8_t *writable_block(TpSession *s, unsigned block)
{
    RomCache *cache = cache_block(s, block, true);
    if (!cache) return NULL;
    s->block_present[block] = true;
    s->block_erased[block] = false;
    cache->dirty = true;
    return cache->bytes;
}

static int evict_sector(Emu *machine)
{
    TpSession *s = session_for(machine);
    if (!s) return 0;
    for (int i = 0; i < machine->ovl.n; ++i) {
        unsigned base = machine->ovl.base[i];
        if (base == UINT32_MAX) continue;
        uint8_t *block = writable_block(s, base >> 16);
        if (!block) return 0;
        memcpy(block + (base & 65535u), machine->ovl.mem[i], OVL_SIZE);
        tc_ovl_free(machine, i);
        return 1;
    }
    return 0;
}

static int erase_block(Emu *machine, uint32_t base)
{
    TpSession *s = session_for(machine);
    unsigned block = base >> 16;
    if (!s || block >= machine->dev.rom_size / ROM_BLOCK_SIZE) return 0;
    s->block_present[block] = true;
    s->block_erased[block] = true;
    unsigned slot = s->slot_for_block[block];
    if (slot) {
        RomCache *cache = &s->cache[slot - 1];
        cache->dirty = false;
        memset(cache->bytes, 255, ROM_BLOCK_SIZE);
    }
    return 1;
}

static bool valid_identity(const char *identity)
{
    if (!identity || strlen(identity) != 64) return false;
    for (unsigned i = 0; i < 64; ++i)
        if (!((identity[i] >= '0' && identity[i] <= '9') || (identity[i] >= 'a' && identity[i] <= 'f')))
            return false;
    return true;
}

TpSession *tp_session_open(const char *rom_path, const char *save_directory,
    const char *identity, TpMemory memory)
{
    return tp_session_open_profile(rom_path, save_directory, identity, TP_MACHINE_IDL, memory);
}

TpSession *tp_session_open_profile(const char *rom_path, const char *save_directory,
    const char *identity, TpMachineProfile profile, TpMemory memory)
{
    if (!memory.allocate || !memory.release || !valid_identity(identity)
        || !save_directory || strlen(save_directory) >= 256) return NULL;
    TpSession *s = memory.allocate(sizeof *s, true);
    if (!s) return NULL;
    memset(s, 0, sizeof *s);
    s->memory = memory;
    s->profile = profile;
    s->rom_fd = s->working_fd = -1;
    memcpy(s->rom_sha256, identity, 65);
    strcpy(s->save_directory, save_directory);
    if (mkdir(save_directory, 0755) && errno != EEXIST) { memory.release(s); return NULL; }
    s->rom_fd = open(rom_path, O_RDONLY);
    if (s->rom_fd < 0) { memory.release(s); return NULL; }
    DeviceProfile device;
    tp_machine_profile_init(&device, profile);
    struct stat rom;
    if (fstat(s->rom_fd, &rom) || rom.st_size != device.rom_size) {
        close(s->rom_fd); memory.release(s); return NULL;
    }
    if (profile == TP_MACHINE_TAMAGO) {
        s->machine = memory.allocate(sizeof *s->machine, true);
        s->gram = memory.allocate(sizeof(uint16_t[128][128]), true);
        s->overlay = memory.allocate(OVL_SIZE * OVL_SLOTS, false);
        s->tamago_rom = memory.allocate(TP_TAMAGO_ROM_BYTES, false);
        if (!s->machine || !s->gram || !s->overlay || !s->tamago_rom) {
            tp_session_close(s);
            return NULL;
        }
        allocate_rom_io(s);
        uint64_t started = storage_time();
        for (unsigned offset = 0; offset < TP_TAMAGO_ROM_BYTES; offset += ROM_BLOCK_SIZE) {
            if (!read_rom_block(s, s->rom_fd, offset / ROM_BLOCK_SIZE, s->tamago_rom + offset)) {
                tp_session_close(s);
                return NULL;
            }
            ++s->stats.reads;
        }
        s->stats.io_microseconds += storage_time() - started;
        close(s->rom_fd);
        s->rom_fd = -1;
        memset(s->machine, 0, sizeof *s->machine);
        memset(s->gram, 0, sizeof(uint16_t[128][128]));
        memset(s->overlay, 0, OVL_SIZE * OVL_SLOTS);
        memset(s->machine->ovl.base, 0xff, sizeof s->machine->ovl.base);
        s->machine->dev = device;
        s->machine->rom = s->tamago_rom;
        s->machine->lcd.gram = s->gram;
        s->machine->pc = s->tamago_rom[0x3ffc] | (s->tamago_rom[0x3ffd] << 8);
        return s;
    }
    int path_length = snprintf(s->working_path, sizeof s->working_path, "%s/.working.dat", save_directory);
    if (path_length < 0 || (size_t)path_length >= sizeof s->working_path) {
        close(s->rom_fd); memory.release(s); return NULL;
    }
#ifdef ESP_PLATFORM
    if (remove(s->working_path) && errno != ENOENT) {
        close(s->rom_fd); memory.release(s); return NULL;
    }
    bool reserved = esp_vfs_fat_create_contiguous_file("/sdcard", s->working_path, device.rom_size, true) == ESP_OK;
    s->working_fd = open(s->working_path, reserved ? O_RDWR : (O_RDWR | O_CREAT | O_TRUNC), 0600);
    if (s->working_fd < 0) {
#else
    s->working_fd = open(s->working_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (s->working_fd < 0 || ftruncate(s->working_fd, device.rom_size)) {
#endif
        if (s->working_fd >= 0) close(s->working_fd);
        close(s->rom_fd); remove(s->working_path); memory.release(s); return NULL;
    }
    s->machine = memory.allocate(sizeof *s->machine, true);
    s->gram = memory.allocate(128 * 128 * sizeof(uint16_t), true);
    s->overlay = memory.allocate(OVL_SIZE * OVL_SLOTS, false);
    allocate_rom_io(s);
    if (s->machine && s->gram && s->overlay)
        tp_session_expand_rom_cache(s, ROM_CACHE_MIN_SLOTS * ROM_BLOCK_SIZE);
    s->next = sessions;
    sessions = s;
    if (s->cache_count < ROM_CACHE_MIN_SLOTS) { tp_session_close(s); return NULL; }
    memset(s->machine, 0, sizeof *s->machine);
    memset(s->gram, 0, 128 * 128 * sizeof(uint16_t));
    memset(s->overlay, 0, OVL_SIZE * OVL_SLOTS);
    s->machine->dev = device;
    tc_init(s->machine, NULL, s->gram, s->overlay, OVL_SLOTS);
    s->machine->rom_page = rom_page;
    s->machine->rom_page_context = s;
    s->machine->audio_before = audio_before;
    s->machine->audio_after = audio_after;
    s->machine->audio_context = s;
    cpu_reset(s->machine);
    tc_ovl_evict = evict_sector;
    tc_big_erase = erase_block;
    if (s->error) { tp_session_close(s); return NULL; }
    return s;
}

void tp_session_close(TpSession *s)
{
    if (!s) return;
    finish_autosave(s, true);
    TpSession **link = &sessions;
    while (*link && *link != s) link = &(*link)->next;
    if (*link) *link = s->next;
    if (s->rom_fd >= 0) close(s->rom_fd);
    if (s->working_fd >= 0) close(s->working_fd);
    if (s->working_path[0]) remove(s->working_path);
    for (unsigned i = 0; i < s->cache_count; ++i) s->memory.release(s->cache[i].bytes);
#ifdef ESP_PLATFORM
    heap_caps_free(s->io_buffer);
#endif
    s->memory.release(s->machine);
    s->memory.release(s->gram);
    s->memory.release(s->preview);
    s->memory.release(s->overlay);
    if (s->tamago_rom) s->memory.release(s->tamago_rom);
    s->memory.release(s);
}

Emu *tp_session_machine(TpSession *s) { return s ? s->machine : NULL; }
TpMachineProfile tp_session_profile(const TpSession *s) { return s->profile; }
const uint16_t *tp_session_pixels(TpSession *s) { return s ? s->gram[0] : NULL; }
const int16_t *tp_session_pcm(TpSession *s) { return s ? s->pcm.samples : NULL; }
const char *tp_session_error(TpSession *s) { return s ? s->error : "No session"; }
const TpSessionStats *tp_session_stats(TpSession *s) { return s ? &s->stats : NULL; }
unsigned tp_session_rom_cache_slots(const TpSession *s) { return s ? s->cache_count : 0; }

bool tp_session_set_rom_verifier(TpSession *s, TpRomVerifier verify, void *context)
{
    if (!s || !verify || s->error) return false;
    if (s->profile == TP_MACHINE_TAMAGO) {
        for (unsigned offset = 0; offset < TP_TAMAGO_ROM_BYTES; offset += ROM_BLOCK_SIZE)
            if (!verify(context, offset / ROM_BLOCK_SIZE, s->tamago_rom + offset, ROM_BLOCK_SIZE))
                return storage_failure(s, "Tama-Go ROM page checksum mismatch");
        return true;
    }
    for (unsigned i = 0; i < s->cache_count; ++i) {
        RomCache *cache = s->cache + i;
        if (cache->block != UINT32_MAX && !s->block_present[cache->block]
            && !verify(context, cache->block, cache->bytes, ROM_BLOCK_SIZE))
            return storage_failure(s, "Original ROM page checksum mismatch");
    }
    s->rom_verify = verify;
    s->rom_verify_context = context;
    return true;
}

bool tp_session_millisecond(TpSession *s, void (*run)(Emu *, uint64_t), uint8_t buttons)
{
    if (!s || !run || s->error || s->machine->stopped) return false;
    if (s->pending_save) finish_autosave(s, false);
    Emu *e = s->machine;
    periph_buttons(e, buttons);
    periph_rtc_ms(e);
    s->cycle_remainder += e->cmu.mclk_hz ? e->cmu.mclk_hz : e->dev.osc3_hz;
    uint64_t until = e->cycles + s->cycle_remainder / 1000u;
    s->cycle_remainder %= 1000u;
    tp_pcm_begin(&s->pcm, e->cycles, e->cmu.mclk_hz, periph_tone_hz(e));
    run(e, until);
    tp_pcm_finish(&s->pcm);
    return !e->stopped && !s->error;
}

bool tp_session_tamago_millisecond(TpSession *s, TpTamaGoRun run, uint8_t buttons)
{
    if (!s || s->profile != TP_MACHINE_TAMAGO || !run || s->error || s->machine->stopped)
        return false;
    if (s->pending_save) finish_autosave(s, false);
    run(s->machine, buttons, s->pcm.samples);
    bool audible = false;
    for (unsigned i = 0; i < sizeof s->pcm.samples / sizeof *s->pcm.samples; ++i)
        audible |= s->pcm.samples[i] != 0;
    if (audible && !s->tamago_audio) ++s->stats.tone_starts;
    s->tamago_audio = audible;
    return !s->machine->stopped;
}

typedef struct Codec {
    FILE *file;
    uint32_t crc;
    uint32_t bytes;
    bool reading;
    bool ok;
    bool hash_only;
    uint8_t *output;
    unsigned capacity, used;
    uint32_t rom_bytes;
    bool snapshot;
    uint32_t gram_offset;
} Codec;

static uint32_t crc_update(uint32_t crc, const uint8_t *data, size_t bytes)
{
#ifdef ESP_PLATFORM
    return ~esp_rom_crc32_le(~crc, data, bytes);
#else
    for (size_t i = 0; i < bytes; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc;
#endif
}

static void flush_output(Codec *codec)
{
    if (!codec->file) { codec->ok = false; return; }
    if (codec->used && fwrite(codec->output, 1, codec->used, codec->file) != codec->used)
        codec->ok = false;
    codec->used = 0;
}

static void codec_bytes(Codec *codec, void *data, size_t bytes)
{
    if (!codec->ok || bytes > UINT32_MAX - codec->bytes) { codec->ok = false; return; }
    if (codec->output) {
        size_t offset = 0;
        while (codec->ok && offset < bytes) {
            size_t count = codec->capacity - codec->used;
            if (count > bytes - offset) count = bytes - offset;
            memcpy(codec->output + codec->used, (uint8_t *)data + offset, count);
            offset += count;
            codec->used += (unsigned)count;
            if (codec->used == codec->capacity) flush_output(codec);
        }
    } else if (!codec->hash_only) {
        size_t count = codec->reading ? fread(data, 1, bytes, codec->file)
            : fwrite(data, 1, bytes, codec->file);
        if (count != bytes) { codec->ok = false; return; }
    }
    if (!codec->snapshot) codec->crc = crc_update(codec->crc, data, bytes);
    codec->bytes += (uint32_t)bytes;
}

static uint32_t codec_u32(Codec *codec, uint32_t value)
{
    uint8_t data[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
    codec_bytes(codec, data, 4);
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static uint64_t codec_u64(Codec *codec, uint64_t value)
{
    uint32_t low = codec_u32(codec, (uint32_t)value);
    uint32_t high = codec_u32(codec, (uint32_t)(value >> 32));
    return (uint64_t)low | ((uint64_t)high << 32);
}

static void encode_pixel_row(uint8_t out[128 * 4], const uint16_t pixels[128])
{
    for (unsigned x = 0; x < 128; ++x) {
        out[4*x] = (uint8_t)pixels[x];
        out[4*x+1] = (uint8_t)(pixels[x] >> 8);
        out[4*x+2] = out[4*x+3] = 0;
    }
}

static void codec_gram(TpSession *s, Codec *codec)
{
    if (codec->snapshot) {
        /* The worker expands the captured RGB565 rows backwards inside the
           reserved wire footprint, then checksums the complete save. */
        unsigned wire_bytes = 128 * 128 * 4;
        if (wire_bytes > codec->capacity - codec->used) { codec->ok = false; return; }
        codec->gram_offset = codec->used;
        memcpy(codec->output + codec->used, s->gram, 128 * sizeof *s->gram);
        codec->used += wire_bytes;
        codec->bytes += wire_bytes;
        return;
    }
    for (unsigned y = 0; y < 128 && codec->ok; ++y) {
        uint8_t row[128 * 4];
        if (!codec->reading) encode_pixel_row(row, s->gram[y]);
        codec_bytes(codec, row, sizeof row);
        if (codec->reading && codec->ok) {
            for (unsigned x = 0; x < 128; ++x)
                s->gram[y][x] = row[4*x] | ((uint16_t)row[4*x+1] << 8);
        }
    }
}

static bool state_payload(TpSession *s, Codec *codec, uint32_t version)
{
    Emu *e = s->machine;
    if (e->dev.nfc_pn512 != (version >= 5)) return false;
#define U32(field) field = codec_u32(codec, field)
#define U64(field) field = codec_u64(codec, field)
    for (unsigned i = 0; i < 16; ++i) U32(e->r[i]);
    U32(e->sp); U32(e->alr); U32(e->ahr); U32(e->pc);
    U32(e->ttbr); U32(e->idir); U32(e->dbbr);
    uint32_t psr = codec_u32(codec, tp_psr(e));
    if (codec->reading) tp_set_psr(e, psr);
    U64(e->cycles); U64(e->last_tick); U64(e->wake_at);
    U32(e->halted); U32(e->halt_hard); U32(e->stopped);
    U32(e->stop_pc); U32(e->stop_code);
    U32(e->pending_irq); U32(e->pending_level); U32(e->wake_req); U32(e->btn_mask);
    U32(e->rtc_cyc); U32(e->rtc_irq_cyc);
    U32(e->flash_busy); U32(e->flash_autoselect); U32(e->flash_state);
    U32(e->flash_dirty); U32(e->flash_op_data); U32(e->flash_toggle);
    U32(e->flash_lost_writes); U32(e->flash_big_ops); U64(e->lcd_writes);
    U32(e->cmu.unlocked); U32(e->cmu.sccr); U32(e->cmu.pllc); U32(e->cmu.opt);
    U32(e->cmu.osc3_hz); U32(e->cmu.mclk_hz);
    for (unsigned i = 0; i < 6; ++i) {
        U32(e->t16[i].counter); U32(e->t16[i].a_fired); U32(e->t16[i].accum);
    }
    U32(e->lcd.cmd); U32(e->lcd.argc);
    codec_bytes(codec, e->lcd.args, sizeof e->lcd.args);
    U32(e->lcd.xs); U32(e->lcd.xe); U32(e->lcd.ys); U32(e->lcd.ye);
    U32(e->lcd.cx); U32(e->lcd.cy); U32(e->lcd.madctl); U32(e->lcd.colmod);
    U32(e->lcd.sleep_out); U32(e->lcd.disp_on); U32(e->lcd.inverted);
    codec_bytes(codec, e->lcd.pix_buf, sizeof e->lcd.pix_buf);
    U32(e->lcd.pix_n);
    codec_bytes(codec, e->a0ram, sizeof e->a0ram);
    codec_bytes(codec, e->ivram, sizeof e->ivram);
    codec_bytes(codec, e->dstram, sizeof e->dstram);
    codec_bytes(codec, e->ioram, sizeof e->ioram);
    codec_gram(s, codec);
    U32(s->cycle_remainder);
    U32(s->pcm.phase); U32(s->pcm.frequency); U32(s->pcm.increment);
    U32(e->ovl.n);
    if (e->ovl.n < 0 || e->ovl.n > OVL_SLOTS || s->cycle_remainder >= 1000) return false;
    for (unsigned i = 0; i < OVL_SLOTS; ++i) {
        U32(e->ovl.base[i]);
        if (e->ovl.base[i] != UINT32_MAX && (e->ovl.base[i] >= e->dev.rom_size || (e->ovl.base[i] & (OVL_SIZE - 1)))) return false;
    }
    codec_bytes(codec, s->overlay, OVL_SLOTS * OVL_SIZE);
    for (unsigned i = 0; i < 128; ++i) {
        RomCache *cache = NULL;
        uint32_t kind = 0;
        if (!codec->reading && s->block_present[i]) {
            /* An erased block has no bytes on the wire. Materializing it
               would evict ROM pages that the next animation still needs. */
            if (!s->block_erased[i]) {
                cache = cache_block(s, i, true);
                if (!cache || !flush_cache(s, cache)) return false;
            }
            kind = s->block_erased[i] ? 2u : 1u;
        }
        kind = codec_u32(codec, kind);
        if (kind && (s->profile == TP_MACHINE_TAMAGO || i >= e->dev.rom_size / ROM_BLOCK_SIZE)) return false;
        if (kind > (version >= 3 ? 2u : 1u)) return false;
        if (kind == 2) {
            if (codec->reading && !erase_block(e, i << 16)) return false;
        } else if (kind == 1) {
            codec->rom_bytes += ROM_BLOCK_SIZE;
            if (codec->reading) {
                cache = cache_block(s, i, false);
                if (!cache) return false;
                s->block_present[i] = true;
                s->block_erased[i] = false;
                cache->dirty = true;
            }
            codec_bytes(codec, cache->bytes, ROM_BLOCK_SIZE);
            if (codec->reading && codec->ok && erased_bytes(cache->bytes)) {
                s->block_erased[i] = true;
                cache->dirty = false;
            }
        }
    }
    if (version >= 4) {
        U32(e->ext_count);
        if (e->ext_count < 0 || e->ext_count > 4) return false;
        e->ext_val[0] = codec_u32(codec, e->ext_count ? e->ext_val[0] : 0);
        e->ext_val[1] = codec_u32(codec, e->ext_count ? e->ext_val[1] : 0);
    } else if (codec->reading) {
        e->ext_count = 0;
        e->ext_val[0] = e->ext_val[1] = 0;
    }
    if (version >= 5) {
        TcPn512 *pn = &e->pn512;
        codec_bytes(codec, pn, sizeof *pn);
        if (pn->q_n > sizeof pn->q || pn->fifo_n > 64 || pn->tx > 1) return false;
    }
#undef U32
#undef U64
    if (codec->reading) {
        e->lcd.dx0 = e->lcd.dy0 = 0;
        e->lcd.dx1 = e->lcd.dy1 = 127;
    }
    if (codec->reading && s->profile != TP_MACHINE_TAMAGO) {
        memset(e->ovl_blk, 0, sizeof e->ovl_blk);
        for (int i = 0; i < e->ovl.n; ++i) {
            if (e->ovl.base[i] == UINT32_MAX) continue;
            unsigned block = e->ovl.base[i] >> 16;
            if (e->ovl.base[i] - e->par_base >= ROM_BLOCK_SIZE)
                e->ovl_blk[block >> 5] |= 1u << (block & 31);
        }
        for (unsigned i = 0; i < e->dev.rom_size / ROM_BLOCK_SIZE; ++i) tc_blk_update(e, i);
        e->fw_ptr = NULL;
        e->fw_len = 0;
        e->fw_lo = UINT32_MAX;
    }
    return codec->ok;
}

#define SAVE_HEADER_BYTES 92u

static uint32_t save_version(const TpSession *s)
{
    return s->machine->dev.nfc_pn512 ? SAVE_VERSION : 4u;
}

bool tp_session_fingerprint(TpSession *s, uint32_t *crc, uint32_t *bytes)
{
    if (!s || s->error || !crc || !bytes) return false;
    bool dirty = s->machine->flash_dirty;
    s->machine->flash_dirty = false;
    Codec c = {.crc = UINT32_MAX, .ok = true, .hash_only = true};
    bool ok = state_payload(s, &c, save_version(s));
    s->machine->flash_dirty = dirty;
    if (!ok) return false;
    *crc = ~c.crc;
    *bytes = c.bytes;
    return true;
}

typedef struct SaveInfo {
    uint32_t version;
    uint64_t generation;
    uint32_t payload_bytes;
    uint32_t crc;
} SaveInfo;

static bool save_header(FILE *file, const char *identity, SaveInfo *info, bool reading)
{
    Codec c = {.file = file, .crc = UINT32_MAX, .reading = reading, .ok = true};
    uint32_t magic = codec_u32(&c, TP_MODULE_MAGIC);
    uint32_t version = codec_u32(&c, reading ? 0 : info->version);
    info->version = version;
    char stored_identity[65];
    memcpy(stored_identity, identity, 65);
    codec_bytes(&c, stored_identity, 64);
    info->generation = codec_u64(&c, info->generation);
    info->payload_bytes = codec_u32(&c, info->payload_bytes);
    info->crc = codec_u32(&c, info->crc);
    uint32_t abi = codec_u32(&c, TP_MODULE_ABI);
    return c.ok && magic == TP_MODULE_MAGIC && version >= 2 && version <= SAVE_VERSION
        && abi == TP_MODULE_ABI && !memcmp(stored_identity, identity, 64);
}

static bool save_path(TpSession *s, unsigned slot, char *path, size_t size)
{
    int length = snprintf(path, size, "%s/session-%u.dat", s->save_directory, slot);
    return length > 0 && (size_t)length < size;
}

static bool inspect_generation(const char *identity, const char *path, SaveInfo *info,
    uint8_t *scratch, unsigned scratch_size)
{
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    setvbuf(file, (char *)scratch, _IOFBF, scratch ? scratch_size : 8192);
    bool valid = save_header(file, identity, info, true)
        && info->payload_bytes <= 9u * 1024u * 1024u;
    uint8_t buffer[4096];
    uint32_t crc = UINT32_MAX, remaining = valid ? info->payload_bytes : 0;
    while (remaining) {
        size_t bytes = remaining < sizeof buffer ? remaining : sizeof buffer;
        if (fread(buffer, 1, bytes, file) != bytes) { valid = false; break; }
        crc = crc_update(crc, buffer, bytes);
        remaining -= (uint32_t)bytes;
    }
    valid = valid && !remaining && ~crc == info->crc && fgetc(file) == EOF;
    fclose(file);
    return valid;
}

bool tp_session_valid_slot(const char *path, const char *identity, unsigned slot)
{
    SaveInfo info = {0};
    return inspect_generation(identity, path, &info, NULL, 0) && info.payload_bytes
        && info.generation && info.generation != UINT64_MAX && (info.generation & 1u) == slot;
}

static bool inspect_save(TpSession *s, const char *path, SaveInfo *info)
{
    return inspect_generation(s->rom_sha256, path, info, s->io_buffer, s->io_buffer_size);
}

uint16_t tp_lcd_color(uint16_t pixel, unsigned madctl, bool inverted)
{
    if (inverted) pixel ^= 0xffff;
    if (madctl & 8) pixel = (pixel & 0x07e0) | ((pixel & 31u) << 11) | (pixel >> 11);
    return pixel;
}

enum { PreviewPixels = 128 * 128, PreviewBytes = PreviewPixels * sizeof(uint16_t) };

static bool visible_frame(const TpSession *s)
{
    const Lcd *lcd = &s->machine->lcd;
    if (!lcd->sleep_out || !lcd->disp_on) return false;
    uint16_t black = lcd->inverted ? UINT16_MAX : 0;
    const uint16_t *frame = (const uint16_t *)s->gram;
    for (size_t i = 0; i < PreviewPixels; ++i) if (frame[i] != black) return true;
    return false;
}

void tp_session_note_frame(TpSession *s)
{
    if (!s || !visible_frame(s)) return;
    if (!s->preview) s->preview = s->memory.allocate(PreviewBytes, false);
    if (!s->preview) return;
    memcpy(s->preview, s->gram, PreviewBytes);
    s->preview_madctl = s->machine->lcd.madctl;
    s->preview_inverted = s->machine->lcd.inverted;
    s->preview_valid = true;
}

bool tp_session_preview(TpSession *s, uint16_t pixels[PreviewPixels])
{
    tp_session_note_frame(s);
    if (!s || !s->preview_valid) return false;
    for (size_t i = 0; i < PreviewPixels; ++i)
        pixels[i] = tp_lcd_color(s->preview[i], s->preview_madctl, s->preview_inverted);
    return true;
}

// Only a black save needs a separate thumbnail. Match the thumbnail to the
// verified save, and keep the other generation available during replacement.
static bool thumbnail(const char *directory, const SaveInfo *save, uint16_t *pixels, bool write)
{
    char path[288];
    snprintf(path, sizeof path, "%s/preview-%u.rgb", directory, (unsigned)(save->generation & 1));
    FILE *file = fopen(path, write ? "wb" : "rb");
    if (!file) return false;
    uint32_t header[] = {0x31525054u, (uint32_t)save->generation, (uint32_t)(save->generation >> 32), save->crc, 0};
    bool ok;
    if (write) {
        header[4] = ~crc_update(UINT32_MAX, (const uint8_t *)pixels, PreviewBytes);
        ok = fwrite(header, sizeof header, 1, file) == 1 && fwrite(pixels, PreviewBytes, 1, file) == 1
            && !fflush(file) && !fsync(fileno(file));
    } else {
        uint32_t stored[5];
        ok = fread(stored, sizeof stored, 1, file) == 1 && !memcmp(header, stored, 4*sizeof(uint32_t))
            && fread(pixels, PreviewBytes, 1, file) == 1
            && stored[4] == ~crc_update(UINT32_MAX, (const uint8_t *)pixels, PreviewBytes);
    }
    return fclose(file)==0 && ok;
}

bool tp_session_saved_preview(const char *directory, const char *identity, uint16_t pixels[128 * 128])
{
    /* Offsets shared by all supported wire versions in state_payload(), independent
     * of target structure padding. Each register and saved pixel occupies 4 bytes. */
    const long madctl = SAVE_HEADER_BYTES + 4 * (77 + 6) + sizeof(((Lcd *)0)->args);
    const long gram = madctl + 4 * 6 + sizeof(((Lcd *)0)->pix_buf)
                    + A0RAM_MAX + IVRAM_MAX + DSTRAM_MAX + IORAM_MAX;
    char path[2][288];
    SaveInfo headers[2] = {{0}};
    bool exists[2];
    for (unsigned i = 0; i < 2; ++i) {
        if (snprintf(path[i], sizeof path[i], "%s/session-%u.dat", directory, i) >= sizeof path[i]) return false;
        FILE *file = fopen(path[i], "rb");
        exists[i] = file && save_header(file, identity, &headers[i], true);
        if (file) fclose(file);
    }
    unsigned first = exists[1] && (!exists[0] || headers[1].generation > headers[0].generation);
    for (unsigned k = 0; k < 2; ++k) {
        unsigned i = first ^ k;
        SaveInfo checked = {0};
        if (!exists[i] || !inspect_generation(identity, path[i], &checked, NULL, 0)) continue;
        FILE *file = fopen(path[i], "rb");
        if (!file) continue;
        SaveInfo current = {0};
        uint32_t flags[5], row[128];
        bool ok = save_header(file, identity, &current, true) && current.generation == checked.generation
            && current.crc == checked.crc && fseek(file, madctl, SEEK_SET) == 0
            && fread(flags, sizeof flags, 1, file) == 1 && fseek(file, gram, SEEK_SET) == 0;
        bool lit = false;
        for (unsigned y = 0; ok && flags[2] && flags[3] && y < 128; ++y) {
            ok = fread(row, sizeof row, 1, file) == 1;
            if (ok) for (unsigned x = 0; x < 128; ++x) {
                uint16_t color = tp_lcd_color(row[x], flags[0], flags[4]);
                pixels[y * 128 + x] = color;
                lit |= color != 0;
            }
        }
        fclose(file);
        if (ok && (lit || thumbnail(directory, &checked, pixels, false))) return true;
    }
    return false;
}

static bool verify_and_replace(TpSession *s, const char *temporary, const char *target,
    const SaveInfo *expected, uint8_t *scratch, unsigned scratch_size)
{
    SaveInfo checked = {0};
    if (!inspect_generation(s->rom_sha256, temporary, &checked, scratch, scratch_size)
        || checked.generation != expected->generation || checked.crc != expected->crc
        || checked.payload_bytes != expected->payload_bytes || checked.version != expected->version)
        return false;
    /* The other generation remains usable during replacement on FAT. */
    if (remove(target) && errno != ENOENT) return false;
    return rename(temporary, target) == 0;
}

typedef struct SaveJob {
    TpSession *owner;
    SaveInfo info;
    uint8_t *payload;
    uint16_t *preview;
    uint32_t gram_offset;
    unsigned preview_madctl;
    bool preview_inverted;
    bool ok;
#ifdef ESP_PLATFORM
    SemaphoreHandle_t done;
#endif
} SaveJob;

static void write_snapshot(SaveJob *job)
{
    /* The worker only reads the sealed image and the session's immutable
       paths. The emulation task keeps exclusive ownership of its ROM cache. */
    TpSession *s = job->owner;
    uint8_t *gram = job->payload + job->gram_offset;
    for (unsigned y = 128; y-- > 0;) {
        uint16_t row[128];
        memcpy(row, gram + y * sizeof row, sizeof row);
        encode_pixel_row(gram + y * 128 * 4, row);
    }
    job->info.crc = ~crc_update(UINT32_MAX, job->payload, job->info.payload_bytes);
    char target[288], temporary[300];
    if (mkdir(s->save_directory, 0755) && errno != EEXIST) return;
    if (!save_path(s, job->info.generation & 1u, target, sizeof target)) return;
    snprintf(temporary, sizeof temporary, "%s.tmp", target);
    FILE *file = fopen(temporary, "wb");
    if (!file) return;
    uint8_t *buffer = NULL;
#ifdef ESP_PLATFORM
    buffer = heap_caps_malloc(ROM_IO_BUFFER_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
#endif
    setvbuf(file, (char *)buffer, _IOFBF, buffer ? ROM_IO_BUFFER_SIZE : 8192);
    bool ok = save_header(file, s->rom_sha256, &job->info, false);
    for (size_t offset = 0; ok && offset < job->info.payload_bytes;) {
        size_t size = job->info.payload_bytes - offset;
        if (size > 4096) size = 4096;
        ok = fwrite(job->payload + offset, 1, size, file) == size;
        offset += size;
    }
    ok = ok && !fflush(file) && !fsync(fileno(file));
    if (fclose(file)) ok = false;
    job->ok = ok && verify_and_replace(s, temporary, target, &job->info, buffer, ROM_IO_BUFFER_SIZE);
    free(buffer);
    if (job->ok && job->preview) {
        for (unsigned i = 0; i < PreviewPixels; ++i)
            job->preview[i] = tp_lcd_color(job->preview[i], job->preview_madctl, job->preview_inverted);
        if (!thumbnail(s->save_directory, &job->info, job->preview, true))
            fprintf(stderr, "Could not persist menu thumbnail\n");
    }
}

#ifdef ESP_PLATFORM
static void save_task(void *arg)
{
    SaveJob *job = arg;
    write_snapshot(job);
    xSemaphoreGive(job->done);
    vTaskDelete(NULL);
}
#endif

static void free_save_job(SaveJob *job)
{
#ifdef ESP_PLATFORM
    if (job->done) vSemaphoreDelete(job->done);
#endif
    job->owner->memory.release(job->preview);
    job->owner->memory.release(job->payload);
    free(job);
}

static bool finish_autosave(TpSession *s, bool wait)
{
    SaveJob *job = s->pending_save;
    if (!job) return true;
#ifdef ESP_PLATFORM
    if (xSemaphoreTake(job->done, wait ? portMAX_DELAY : 0) != pdTRUE) return false;
#else
    (void)wait;
#endif
    bool ok = job->ok;
    if (ok) s->save_generation = job->info.generation;
    else s->machine->flash_dirty = true;
    free_save_job(job);
    s->pending_save = NULL;
    return ok;
}

static bool request_save(TpSession *s, bool synchronous)
{
    if (!s || s->error) return false;
    finish_autosave(s, synchronous);
    bool dirty = s->machine->flash_dirty;
    if (s->pending_save || (!dirty && !synchronous)) return true;
#ifdef ESP_PLATFORM
    // WiFi may have started after the ROM read buffer was allocated. Make
    // room for the save worker's 12 KiB stack and SD I/O before taking a
    // snapshot. Only the game task uses this scratch buffer, never the worker.
    const unsigned sector_buffer = 4096;
    if (s->io_buffer_size > sector_buffer &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < SAVE_TASK_STACK_SIZE + 8192u) {
        uint8_t *smaller = heap_caps_realloc(s->io_buffer, sector_buffer,
            MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        if (smaller) {
            s->io_buffer = smaller;
            s->io_buffer_size = sector_buffer;
        }
    }
#endif
    if (!s->fixed_payload_bytes) return save_direct(s);
    uint64_t started = storage_time();
    size_t capacity = s->fixed_payload_bytes + 1u;
    for (unsigned i = 0; i < 128; ++i)
        if (s->block_present[i] && !s->block_erased[i]) capacity += ROM_BLOCK_SIZE;
    SaveJob *job = calloc(1, sizeof *job);
    if (!job) return save_direct(s);
    job->owner = s;
    job->info.version = save_version(s);
    job->info.generation = s->save_generation + 1;
    job->payload = s->memory.allocate(capacity, false);
    if (!job->payload) goto fallback;
    if (visible_frame(s)) tp_session_note_frame(s);
    else if (s->preview_valid) {
        job->preview = s->memory.allocate(PreviewBytes, false);
        if (!job->preview) goto fallback;
        memcpy(job->preview, s->preview, PreviewBytes);
        job->preview_madctl = s->preview_madctl;
        job->preview_inverted = s->preview_inverted;
    }
    s->machine->flash_dirty = false;
    Codec codec = {.output = job->payload, .capacity = capacity, .snapshot = true, .ok = true};
    if (!state_payload(s, &codec, job->info.version)) goto fallback;
    job->info.payload_bytes = codec.bytes;
    job->gram_offset = codec.gram_offset;
#ifdef ESP_PLATFORM
    job->done = xSemaphoreCreateBinary();
    if (!job->done || xTaskCreatePinnedToCore(save_task, "autosave", SAVE_TASK_STACK_SIZE, job, 1, NULL, 0) != pdPASS)
        goto fallback;
#else
    write_snapshot(job);
#endif
    s->pending_save = job;
    ++s->stats.snapshots;
    s->stats.snapshot_microseconds += storage_time() - started;
    if (synchronous) {
        if (!finish_autosave(s, true)) return save_direct(s);
        ++s->stats.saves;
        s->stats.save_microseconds += storage_time() - started;
    } else ++s->stats.autosaves;
    return true;
fallback:
    s->machine->flash_dirty = dirty;
    free_save_job(job);
    return save_direct(s);
}

bool tp_session_save(TpSession *s)
{
    return request_save(s, true);
}

bool tp_session_autosave(TpSession *s)
{
    return request_save(s, false);
}

static bool save_direct(TpSession *s)
{
    if (s->error) return false;
    uint64_t started = storage_time();
    if (mkdir(s->save_directory, 0755) && errno != EEXIST) return false;
    char target[288], temporary[300];
    uint64_t generation = s->save_generation + 1;
    if (!save_path(s, (unsigned)(generation & 1u), target, sizeof target)) return false;
    int count = snprintf(temporary, sizeof temporary, "%s.tmp", target);
    if (count < 0 || (size_t)count >= sizeof temporary) return false;
    FILE *file = fopen(temporary, "wb");
    if (!file) return false;
    /* cache_block can use s->io_buffer during serialization. Keep the
       output buffer independent and start transfers on file-sector boundaries. */
    uint8_t *output = NULL;
    unsigned capacity = 0;
#ifdef ESP_PLATFORM
    for (capacity = ROM_IO_BUFFER_SIZE; capacity >= 1024; capacity /= 2) {
        output = heap_caps_malloc(capacity, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        if (output) break;
    }
#endif
    setvbuf(file, NULL, output ? _IONBF : _IOFBF, 8192);
    bool dirty = s->machine->flash_dirty;
    s->machine->flash_dirty = false;
    SaveInfo info = {.version = save_version(s), .generation = generation};
    Codec codec = {.file = file, .crc = UINT32_MAX, .ok = true, .output = output, .capacity = capacity};
    if (output) {
        memset(output, 0, SAVE_HEADER_BYTES);
        codec.used = SAVE_HEADER_BYTES;
    } else codec.ok = save_header(file, s->rom_sha256, &info, false);
    bool ok = state_payload(s, &codec, info.version);
    flush_output(&codec);
    ok = ok && codec.ok;
    free(output);
    info.crc = ~codec.crc;
    info.payload_bytes = codec.bytes;
    ok = ok && !fseek(file, 0, SEEK_SET) && save_header(file, s->rom_sha256, &info, false);
    ok = ok && !fflush(file) && !fsync(fileno(file));
    if (fclose(file)) ok = false;
    ok = ok && verify_and_replace(s, temporary, target, &info, s->io_buffer, s->io_buffer_size);
    if (ok) {
        s->save_generation = generation;
        s->fixed_payload_bytes = codec.bytes - codec.rom_bytes;
        if (visible_frame(s)) tp_session_note_frame(s);
        else if (s->preview_valid) {
            // Normalize in place once. A later observed frame replaces both flags.
            if (s->preview_inverted || (s->preview_madctl & 8)) {
                for (size_t i=0; i<PreviewPixels; ++i)
                    s->preview[i]=tp_lcd_color(s->preview[i],s->preview_madctl,s->preview_inverted);
                s->preview_inverted=false;
                s->preview_madctl=0;
            }
            if (!thumbnail(s->save_directory,&info,s->preview,true))
                fprintf(stderr,"Could not persist menu thumbnail\n");
        }
    }
    else s->machine->flash_dirty = dirty;
    s->stats.save_microseconds += storage_time() - started;
    ++s->stats.saves;
    return ok;
}

bool tp_session_restore(TpSession *s)
{
    if (!s || s->save_generation) return false;
    char paths[2][288];
    SaveInfo info[2] = {{0}, {0}};
    bool valid[2];
    for (unsigned i = 0; i < 2; ++i)
        valid[i] = save_path(s, i, paths[i], sizeof paths[i]) && inspect_save(s, paths[i], info + i);
    if (!valid[0] && !valid[1]) {
        struct stat attributes;
        if (!stat(paths[0], &attributes) || !stat(paths[1], &attributes)) s->error = "No valid session generation";
        return false;
    }
    unsigned slot = valid[1] && (!valid[0] || info[1].generation > info[0].generation) ? 1 : 0;
    FILE *file = fopen(paths[slot], "rb");
    // A known checkpoint that cannot be reopened must never trigger a fresh boot.
    if (!file) { s->error = "Cannot open saved session"; return false; }
    setvbuf(file, NULL, _IOFBF, 8192);
    bool ok = !fseek(file, SAVE_HEADER_BYTES, SEEK_SET);
    Codec codec = {.file = file, .crc = UINT32_MAX, .reading = true, .ok = ok};
    ok = state_payload(s, &codec, info[slot].version) && codec.bytes == info[slot].payload_bytes && ~codec.crc == info[slot].crc;
    fclose(file);
    if (ok) {
        s->save_generation = info[slot].generation;
        if (info[slot].version == save_version(s)) s->fixed_payload_bytes = codec.bytes - codec.rom_bytes;
        if (visible_frame(s)) tp_session_note_frame(s);
        else {
            if (!s->preview) s->preview=s->memory.allocate(PreviewBytes,false);
            s->preview_valid=s->preview && tp_session_saved_preview(s->save_directory,s->rom_sha256,s->preview);
            s->preview_madctl=0;
            s->preview_inverted=false;
        }
    }
    else s->error = "Session restore failed";
    return ok;
}

static bool import_flash_bytes(void *context, unsigned block, unsigned offset,
    const uint8_t *bytes, size_t count)
{
    TpSession *s = context;
    RomCache *cache = cache_block(s, block, false);
    if (!cache || offset > ROM_BLOCK_SIZE || count > ROM_BLOCK_SIZE - offset) return false;
    s->block_present[block] = true;
    s->block_erased[block] = false;
    cache->dirty = true;
    memcpy(cache->bytes + offset, bytes, count);
    if (offset + count == ROM_BLOCK_SIZE) {
        if (!flush_cache(s, cache)) return false;
        tc_blk_update(s->machine, block);
    }
    return true;
}

bool tp_session_import_flash(TpSession *s, const char *archive)
{
    if (!s || s->profile == TP_MACHINE_TAMAGO || s->error || s->save_generation
        || s->machine->cycles || s->machine->stopped) return false;
    for (unsigned slot = 0; slot < 2; ++slot) {
        char path[288]; SaveInfo info = {0};
        if (!save_path(s, slot, path, sizeof path) || inspect_save(s, path, &info)) return false;
    }
    if (!tp_flash_seed_apply(archive, s->rom_sha256, s, import_flash_bytes))
        return storage_failure(s, "Original Flash archive import failed");
    cpu_reset(s->machine);
    s->machine->flash_dirty = true;
    s->imported_flash = true;
    return true;
}

bool tp_session_commit_import(TpSession *s, const char *destination, const char *backup)
{
    if (!s || s->error || !s->imported_flash || s->save_generation || s->machine->cycles
        || !destination || strlen(destination) >= sizeof s->save_directory || !backup) return false;
    char paths[2][288], copies[2][288];
    SaveInfo info[2] = {{0}, {0}};
    bool valid[2] = {false, false};
    uint64_t previous = 0;
    for (unsigned i = 0; i < 2; ++i) {
        int a = snprintf(paths[i], sizeof paths[i], "%s/session-%u.dat", destination, i);
        int b = snprintf(copies[i], sizeof copies[i], "%s/session-%u.dat", backup, i);
        if (a < 0 || (size_t)a >= sizeof paths[i] || b < 0 || (size_t)b >= sizeof copies[i]) return false;
        valid[i] = inspect_save(s, paths[i], info + i);
        if (valid[i] && info[i].generation > previous) previous = info[i].generation;
    }
    if (!previous || previous == UINT64_MAX || mkdir(backup, 0755)) return false;
    for (unsigned i = 0; i < 2; ++i) {
        if (!valid[i]) continue;
        FILE *input = fopen(paths[i], "rb");
        FILE *output = input ? fopen(copies[i], "wb") : NULL;
        if (!output) { if (input) fclose(input); return false; }
        uint8_t buffer[4096]; size_t count; bool ok = true;
        while ((count = fread(buffer, 1, sizeof buffer, input)))
            if (fwrite(buffer, 1, count, output) != count) { ok = false; break; }
        ok = ok && !ferror(input) && !fflush(output) && !fsync(fileno(output));
        fclose(input);
        if (fclose(output)) ok = false;
        SaveInfo checked = {0};
        if (!ok || !inspect_save(s, copies[i], &checked) || checked.generation != info[i].generation) return false;
    }
    strcpy(s->save_directory, destination);
    s->save_generation = previous;
    if (!tp_session_save(s)) return false;
    s->imported_flash = false;
    return true;
}
