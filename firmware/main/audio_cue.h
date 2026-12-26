#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { TpAudioBlock = 48, TpAudioCapacity = 32768, TpCueSamples = 192 * TpAudioBlock };

/* One 48 kHz PCM ring. Both tasks access it under the board audio mutex.
 * Positions are sample counters modulo 2^32. floor is the end of the audio
 * already scheduled ahead of the read head, including earlier button sounds. */
typedef struct {
    int16_t *samples;
    uint32_t read, written, floor, quiet, start, length;
    uint32_t key_at, previous_start, previous_position;
    unsigned buttons, key, cue_key, note_length, notes;
    bool capturing, key_pending, from_key, menu_pattern, have_previous;
} TpAudioCue;

static inline unsigned tp_audio_count(const TpAudioCue *cue) { return cue->written - cue->read; }
unsigned tp_audio_append(TpAudioCue *cue, const int16_t *mono, unsigned count, unsigned buttons);
unsigned tp_audio_take(TpAudioCue *cue, int16_t *mono, unsigned count);
void tp_audio_reset(TpAudioCue *cue);
