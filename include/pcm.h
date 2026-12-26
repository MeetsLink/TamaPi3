#ifndef TAMAPI_PCM_H
#define TAMAPI_PCM_H
#include <stdint.h>
#include <stdbool.h>

typedef struct TpPcm {
    uint64_t first_cycle;
    uint32_t clock;
    uint32_t phase;
    uint32_t frequency;
    uint32_t increment;
    uint32_t position;
    bool active;
    int16_t samples[48];
} TpPcm;

void tp_pcm_begin(TpPcm *pcm, uint64_t cycle, uint32_t clock, uint32_t frequency);
void tp_pcm_advance(TpPcm *pcm, uint64_t cycle);
void tp_pcm_tone(TpPcm *pcm, uint32_t frequency);
const int16_t *tp_pcm_finish(TpPcm *pcm);
#endif
