#ifndef TAMAPI_NATIVE_PROFILE_H
#define TAMAPI_NATIVE_PROFILE_H
#include <stdint.h>

enum { TP_PROF_DISPATCH, TP_PROF_RAM, TP_PROF_ROM, TP_PROF_REGIONS };
enum { TP_PROF_GROUP, TP_PROF_SYNC, TP_PROF_TICK, TP_PROF_MMIO, TP_PROF_BUS, TP_PROF_KINDS };

typedef struct TpNativeProfile {
    uint64_t cycles[TP_PROF_REGIONS][TP_PROF_KINDS];
    uint32_t calls[TP_PROF_REGIONS][TP_PROF_KINDS];
    unsigned region;
} TpNativeProfile;

typedef struct TpProfileLoad {
    uint32_t size;
    void (*set)(TpNativeProfile *);
} TpProfileLoad;

#ifdef TP_PROFILE_NATIVE
extern TpNativeProfile *tp_native_profile;

static inline uint32_t tp_profile_clock(void)
{
    uint32_t cycles;
    __asm__ volatile("rsr.ccount %0" : "=a"(cycles) :: "memory");
    return cycles;
}

static inline void tp_profile_record(TpNativeProfile *profile, unsigned kind, uint32_t start)
{
    uint32_t elapsed = tp_profile_clock() - start;
    profile->cycles[profile->region][kind] += elapsed;
    ++profile->calls[profile->region][kind];
}
#endif
#endif
