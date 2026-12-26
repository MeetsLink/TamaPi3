#ifndef TAMAPI_MODULE_API_H
#define TAMAPI_MODULE_API_H
#include <stdint.h>
#include "native_runtime.h"
#include "native_wait.h"
#include "native_profile.h"
#define TP_MODULE_ABI 1u
#define TP_MODULE_MAGIC UINT32_C(0x54414d41)

typedef struct TpModuleLoad {
    uint32_t magic;
    uint32_t abi;
    uint32_t size;
    uint32_t machine_size;
    void (*run)(Emu *, uint64_t);
} TpModuleLoad;

/* Optional second argument. ABI-1 modules can be retried with argc == 1. */
typedef struct TpModuleOptions {
    uint32_t size;
    TpRamWait ram_wait;
} TpModuleOptions;

/* Fifth loader argument for the Tama-Go module. Each slice produces 48 PCM samples. */
typedef void (*TpTamaGoRun)(Emu *, uint8_t, int16_t *);
typedef void (*TpTamaGoFigureBind)(const uint8_t *, uint32_t);
typedef struct TpTamaGoLoad {
    uint32_t size;
    TpTamaGoRun run;
    TpTamaGoFigureBind bind_figure;
} TpTamaGoLoad;
#endif
