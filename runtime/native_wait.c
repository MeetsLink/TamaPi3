#include "native_wait.h"

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define IRAM_ATTR
#endif

unsigned IRAM_ATTR tp_ram_wait_core(const uint8_t *ram, uint32_t *value, uint32_t *flags, unsigned budget)
{
    uint32_t read = (uint32_t)ram[0] | ((uint32_t)ram[1] << 8)
        | ((uint32_t)ram[2] << 16) | ((uint32_t)ram[3] << 24);
    *value = read;
    *flags = read ? read >> 31 : 2u;
    return read ? 3u : budget;
}

TpRamWait tp_ram_wait = tp_ram_wait_core;
