#ifndef TAMAPI_SESSION_H
#define TAMAPI_SESSION_H
#include <stddef.h>
#include "module_api.h"

typedef struct TpSession TpSession;
typedef struct TpMemory {
    void *(*allocate)(size_t bytes, bool fast);
    void (*release)(void *memory);
} TpMemory;
typedef struct TpSessionStats {
    uint64_t reads, writes, io_microseconds;
    uint64_t save_microseconds, snapshot_microseconds;
    uint32_t saves, snapshots, autosaves, tone_starts;
} TpSessionStats;
typedef bool (*TpRomVerifier)(void *context, uint32_t page, const uint8_t *data, size_t bytes);

TpSession *tp_session_open(const char *rom_path, const char *save_directory,
    const char *rom_sha256, TpMemory memory);
TpSession *tp_session_open_profile(const char *rom_path, const char *save_directory,
    const char *rom_sha256, TpMachineProfile profile, TpMemory memory);
/* Add 64 KiB cache slots within the caller's spare-memory budget. */
void tp_session_expand_rom_cache(TpSession *session, size_t extra_bytes);
void tp_session_pause_rom_io(TpSession *session, bool paused);
void tp_session_close(TpSession *session);
Emu *tp_session_machine(TpSession *session);
TpMachineProfile tp_session_profile(const TpSession *session);
const uint16_t *tp_session_pixels(TpSession *session);
const int16_t *tp_session_pcm(TpSession *session);
bool tp_session_save(TpSession *session);
bool tp_session_autosave(TpSession *session);
bool tp_session_restore(TpSession *session);
bool tp_session_valid_slot(const char *path, const char *identity, unsigned slot);
/* Read only the LCD image from the newest valid on-card generation. */
bool tp_session_saved_preview(const char *directory, const char *identity, uint16_t pixels[128 * 128]);
void tp_session_note_frame(TpSession *session);
bool tp_session_preview(TpSession *session, uint16_t pixels[128 * 128]);
uint16_t tp_lcd_color(uint16_t pixel, unsigned madctl, bool inverted);
bool tp_session_millisecond(TpSession *session, void (*run)(Emu *, uint64_t), uint8_t buttons);
bool tp_session_tamago_millisecond(TpSession *session, TpTamaGoRun run, uint8_t buttons);
const char *tp_session_error(TpSession *session);
const TpSessionStats *tp_session_stats(TpSession *session);
unsigned tp_session_rom_cache_slots(const TpSession *session);
bool tp_session_set_rom_verifier(TpSession *session, TpRomVerifier verify, void *context);
/* Import original-device Flash only into a fresh, unexecuted session. */
bool tp_session_import_flash(TpSession *session, const char *verified_archive);
/* Archive valid current checkpoints, then commit an imported scene as the next generation. */
bool tp_session_commit_import(TpSession *session, const char *destination, const char *backup_directory);
bool tp_session_fingerprint(TpSession *session, uint32_t *crc, uint32_t *bytes);
#endif
