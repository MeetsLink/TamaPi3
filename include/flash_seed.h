#ifndef TAMAPI_FLASH_SEED_H
#define TAMAPI_FLASH_SEED_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef bool (*TpFlashSeedWrite)(void *context, unsigned block, unsigned offset,
    const uint8_t *bytes, size_t count);
bool tp_flash_seed_apply(const char *path, const char *original_sha256,
    void *context, TpFlashSeedWrite write);
#endif
