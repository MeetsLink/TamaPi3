#include "audio_cue.h"
#include <string.h>

enum {
    QuietBefore = 250 * TpAudioBlock, QuietAfter = 120 * TpAudioBlock,
    MenuQuiet = 16 * TpAudioBlock, KeyWindow = 80 * TpAudioBlock,
    RepeatWindow = 500 * TpAudioBlock
};

static unsigned smaller(unsigned a, unsigned b) { return a < b ? a : b; }
static unsigned index_of(uint32_t sample) { return sample % TpAudioCapacity; }

/* The iD L cursor/cancel clicks are E5/F#5. The four-note confirmation
 * plays E5, C6, E6, G6. Measure the pitch in the already generated PCM
 * before using the short end guard. Other sounds keep the full guard. */
static bool is_menu_note(const TpAudioCue *c, uint32_t start)
{
    static const unsigned confirm_hz[] = {659, 1046, 1318, 1567};
    if (!c->notes || c->notes > 4 || c->note_length < 21 * TpAudioBlock ||
        c->note_length > 26 * TpAudioBlock) return false;
    unsigned hz = c->cue_key == 4 && c->notes == 1 ? 739 : confirm_hz[c->notes - 1];
    int last = 0;
    unsigned first = 0, end = 0, edges = 0;
    for (unsigned i = 0; i < c->note_length; ++i) {
        int sample = c->samples[index_of(start + i)];
        if (sample && last && (sample < 0) != (last < 0)) {
            if (!edges) first = i;
            end = i;
            ++edges;
        }
        last = sample;
    }
    if (edges < 2) return false;
    unsigned expected = (edges - 1) * 24000;
    unsigned measured = (end - first) * hz;
    return measured + hz >= expected && measured <= expected + hz;
}

static void protect_through(TpAudioCue *c, uint32_t end)
{
    if (end - c->read <= tp_audio_count(c) && end - c->read > c->floor - c->read)
        c->floor = end;
}

static void finish_cue(TpAudioCue *c)
{
    c->capturing = false;
    uint32_t lead = c->start - c->read;
    unsigned protected_length = c->length + smaller(c->quiet, MenuQuiet);
    if (lead > tp_audio_count(c)) {
        /* Some of the original has already played. Never replay its attack. */
        protect_through(c, c->start + protected_length);
        c->have_previous = false;
        return;
    }
    uint32_t offset = c->floor - c->read;
    if (c->have_previous && c->start - c->previous_start <= RepeatWindow) {
        /* Keep the game's spacing when several complete cues are available
         * at once. If the speaker has passed that slot, use the next free one. */
        uint32_t aligned = c->previous_position + (c->start - c->previous_start) - c->read;
        if (aligned <= lead && aligned > offset) offset = aligned;
    }
    if (offset >= lead) {
        protect_through(c, c->start + protected_length);
        c->have_previous = false;
        return;
    }

    uint32_t dest = c->read + offset;
    /* The destination is earlier in the same unread interval. Copy forwards,
     * splitting at both ring boundaries; the two PCM ranges may overlap. */
    for (unsigned done = 0; done < c->length;) {
        unsigned src_i = index_of(c->start + done), dst_i = index_of(dest + done);
        unsigned n = smaller(c->length - done, TpAudioCapacity - src_i);
        n = smaller(n, TpAudioCapacity - dst_i);
        memmove(c->samples + dst_i, c->samples + src_i, n * sizeof(*c->samples));
        done += n;
    }
    unsigned erase = smaller(c->length, lead - offset);
    uint32_t tail = c->start + c->length - erase;
    unsigned first = smaller(erase, TpAudioCapacity - index_of(tail));
    memset(c->samples + index_of(tail), 0, first * sizeof(*c->samples));
    memset(c->samples, 0, (erase - first) * sizeof(*c->samples));
    c->floor = dest + protected_length;
    c->previous_start = c->start;
    c->previous_position = dest;
    c->have_previous = true;
}

unsigned tp_audio_append(TpAudioCue *c, const int16_t *mono, unsigned count, unsigned buttons)
{
    uint32_t pos = c->written;
    unsigned queued = tp_audio_count(c);
    unsigned n = smaller(count, TpAudioCapacity - queued);
    unsigned first = smaller(n, TpAudioCapacity - index_of(pos));
    memcpy(c->samples + index_of(pos), mono, first * sizeof(*mono));
    memcpy(c->samples, mono + first, (n - first) * sizeof(*mono));
    c->written += n;
    if (buttons & ~c->buttons) {
        c->key = buttons & ~c->buttons;
        c->key_at = pos;
        c->key_pending = true;
    }
    c->buttons = buttons;
    if (pos - c->key_at > KeyWindow) c->key_pending = false;
    if (c->have_previous && pos - c->previous_start > RepeatWindow) c->have_previous = false;
    if (n != TpAudioBlock) {
        c->capturing = c->key_pending = c->have_previous = false;
        c->quiet = 0;
        c->floor = c->written;
        return n;
    }

    unsigned i = 0;
    while (i < n && !mono[i]) ++i;
    if (i < n) {
        bool key_attack = c->key_pending && c->quiet >= (c->have_previous ? MenuQuiet : QuietAfter);
        if (!c->capturing && (key_attack || c->quiet >= queued + QuietBefore)) {
            c->capturing = true;
            c->from_key = key_attack;
            c->cue_key = c->key;
            c->menu_pattern = true;
            c->start = pos;
            c->notes = c->note_length = 0;
        }
        if (key_attack) c->key_pending = false;
        if (c->capturing) {
            if (c->quiet) {
                if (c->notes && (c->quiet < 5 * TpAudioBlock || c->quiet > 11 * TpAudioBlock))
                    c->menu_pattern = false;
                ++c->notes;
                c->note_length = 0;
            }
            c->note_length += n;
            c->length = c->written - c->start;
            if (c->length > TpCueSamples) c->capturing = false;
        }
        c->quiet = 0;
        if (!c->capturing) {
            c->floor = c->written;
            c->have_previous = false;
        }
    } else {
        if (!c->quiet && c->capturing && c->from_key && c->menu_pattern)
            c->menu_pattern = is_menu_note(c, pos - c->note_length);
        if (!c->capturing && !c->have_previous && c->quiet < MenuQuiet)
            protect_through(c, c->written);
        if (c->quiet < TpAudioCapacity + QuietBefore) c->quiet += n;
        /* The original menu click is one ~23 ms note, and confirm is four
         * such notes with ~8 ms rests. Only shorten the end guard on a real
         * input-associated, fully buffered pattern. Other phrases keep 120 ms. */
        bool single = c->notes == 1 && (c->cue_key == 1 || c->cue_key == 4);
        bool click = c->from_key && c->menu_pattern && (single || c->notes == 4);
        if (c->capturing && c->quiet >= (click ? MenuQuiet : QuietAfter)) finish_cue(c);
    }
    return n;
}

unsigned tp_audio_take(TpAudioCue *c, int16_t *mono, unsigned count)
{
    unsigned n = smaller(count, tp_audio_count(c));
    unsigned first = smaller(n, TpAudioCapacity - index_of(c->read));
    memcpy(mono, c->samples + index_of(c->read), first * sizeof(*mono));
    memcpy(mono + first, c->samples, (n - first) * sizeof(*mono));
    if (c->floor - c->read < n) c->floor = c->read + n;
    c->read += n;
    return n;
}

void tp_audio_reset(TpAudioCue *c)
{
    int16_t *samples = c->samples;
    *c = (TpAudioCue){.samples = samples};
}
