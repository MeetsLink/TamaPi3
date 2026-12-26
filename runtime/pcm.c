#include <string.h>
#include "pcm.h"

static void fill(TpPcm *pcm, uint32_t end)
{
    if (end <= pcm->position) return;
    if (!pcm->frequency) {
        memset(pcm->samples + pcm->position, 0, (end - pcm->position) * sizeof pcm->samples[0]);
        pcm->position = end;
        return;
    }
    while (pcm->position < end) {
        pcm->phase += pcm->increment;
        pcm->samples[pcm->position++] = (pcm->phase & 0x80000000u) ? 28000 : -28000;
    }
}

void tp_pcm_tone(TpPcm *pcm, uint32_t frequency)
{
    if (frequency == pcm->frequency) return;
    if (!pcm->frequency) pcm->phase = 0;
    pcm->frequency = frequency;
    pcm->increment = frequency ? (uint32_t)(((uint64_t)frequency << 32) / 48000u) : 0;
}

void tp_pcm_begin(TpPcm *pcm, uint64_t cycle, uint32_t clock, uint32_t frequency)
{
    pcm->first_cycle = cycle;
    pcm->clock = clock ? clock : 1;
    pcm->position = 0;
    pcm->active = true;
    tp_pcm_tone(pcm, frequency);
}

void tp_pcm_advance(TpPcm *pcm, uint64_t cycle)
{
    if (!pcm->active) return;
    uint64_t elapsed = cycle > pcm->first_cycle ? cycle - pcm->first_cycle : 0;
    uint64_t target = elapsed * 48000u / pcm->clock;
    fill(pcm, target < 48 ? (uint32_t)target : 48);
}

const int16_t *tp_pcm_finish(TpPcm *pcm)
{
    fill(pcm, 48);
    pcm->active = false;
    return pcm->samples;
}
