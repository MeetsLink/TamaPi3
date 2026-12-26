/* File I/O and the user interface stay in the host. This bridge only uses tg.h. */
#include "tg.h"
#include <string.h>
#define EXPORT __attribute__((visibility("default")))

void *memcpy(void *d, const void *s, size_t n) {
    uint8_t *p=d;
    const uint8_t *q=s;
    while (n--) *p++=*q++;
    return d;
}
void *memset(void *d, int v, size_t n) {
    uint8_t *p=d;
    while (n--) *p++=(uint8_t)v;
    return d;
}
int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *p=a, *q=b;
    for (size_t i=0; i<n; i++) if (p[i]!=q[i]) return p[i]-q[i];
    return 0;
}

static _Alignas(max_align_t) uint8_t storage[32768], state[32768];
static uint8_t image[655360], cartridge[524288];
static int16_t sound[48*64];
static tg_machine *const game=(tg_machine *)storage;
static unsigned active;

EXPORT uint8_t *rom_address(void) { return image; }
EXPORT uint8_t *chip_address(void) { return cartridge; }
EXPORT int16_t *audio_address(void) { return sound; }
EXPORT const uint8_t *display_address(void) { return tg_display(game); }
EXPORT uint8_t *save_address(void) { return state; }
EXPORT size_t save_length(void) { return tg_snapshot_size(); }
EXPORT unsigned boot(void) {
    active=0;
    if (tg_size()>sizeof storage || tg_snapshot_size()>sizeof state) return 2;
    if (tg_init(game,image,sizeof image)) return 1;
    active=1;
    return 0;
}
EXPORT unsigned connect_chip(unsigned bytes) {
    if (!active || bytes>sizeof cartridge) return 1;
    tg_attach(game,bytes ? cartridge : NULL,bytes);
    return 0;
}
EXPORT unsigned step(unsigned milliseconds, unsigned buttons) {
    if (!active || milliseconds>64) return 1;
    for (unsigned i=0; i<milliseconds; i++)
        if (tg_tick(game,buttons & 7,sound+48*i)) return 2;
    return 0;
}
EXPORT unsigned position(void) {
    tg_cpu cpu;
    tg_inspect(game,&cpu);
    return cpu.pc;
}
EXPORT int capture(void) { return active ? tg_save(game,state,tg_snapshot_size()) : -1; }
EXPORT int restore(void) { return active ? tg_load(game,state,tg_snapshot_size()) : -1; }
