#include <stdio.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_rom_crc.h"
#endif
#include "flash_seed.h"

static uint32_t seed_crc(uint32_t crc, const uint8_t *bytes, size_t count)
{
#ifdef ESP_PLATFORM
    return ~esp_rom_crc32_le(~crc, bytes, count);
#else
    while (count--) {
        crc ^= *bytes++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc;
#endif
}

static uint32_t seed_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool tp_flash_seed_apply(const char *path, const char *identity, void *context, TpFlashSeedWrite write)
{
    if (!identity || strlen(identity) != 64 || !write) return false;
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    setvbuf(file, NULL, _IOFBF, 8192);
    bool ok = true;
    /* Validate every record before importing any bytes into the new session. */
    for (unsigned pass = 0; pass < 2 && ok; ++pass) {
        uint8_t header[76];
        uint32_t seen[4] = {0, 0, 0, 0};
        if (fseek(file, 0, SEEK_SET) || fread(header, 1, sizeof header, file) != sizeof header
            || memcmp(header, "TPFS", 4) || seed_u32(header + 4) != 1
            || !seed_u32(header + 8) || seed_u32(header + 8) > 128
            || memcmp(header + 12, identity, 64)) { ok = false; break; }
        unsigned blocks = seed_u32(header + 8);
        for (unsigned i = 0; i < blocks && ok; ++i) {
            uint8_t record[8], buffer[4096];
            if (fread(record, 1, sizeof record, file) != sizeof record) { ok = false; break; }
            unsigned block = seed_u32(record);
            if (block >= 128 || (seen[block / 32] & (1u << (block % 32)))) { ok = false; break; }
            seen[block / 32] |= 1u << (block % 32);
            uint32_t crc = seed_crc(UINT32_MAX, record, 4);
            for (unsigned offset = 0; offset < 65536; offset += sizeof buffer) {
                if (fread(buffer, 1, sizeof buffer, file) != sizeof buffer) { ok = false; break; }
                crc = seed_crc(crc, buffer, sizeof buffer);
                if (pass && !write(context, block, offset, buffer, sizeof buffer)) { ok = false; break; }
            }
            if (~crc != seed_u32(record + 4)) ok = false;
        }
        if (ferror(file) || fgetc(file) != EOF) ok = false;
    }
    fclose(file);
    return ok;
}
