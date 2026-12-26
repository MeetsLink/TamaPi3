#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mbedtls/sha256.h"
#include "page_index.h"

#define INDEX_HEADER_BYTES 48u
#define INDEX_MAX_PAGES 256u
struct TpPageIndex {
    uint32_t file_bytes, pages;
    uint32_t verified[INDEX_MAX_PAGES / 32];
    uint8_t hashes[];
};

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool hash_equal(const uint8_t *digest, const char *hex)
{
    static const char digits[] = "0123456789abcdef";
    if (!hex || strlen(hex) != 64) return false;
    for (unsigned i = 0; i < 32; ++i)
        if (digits[digest[i] >> 4] != hex[i * 2] || digits[digest[i] & 15] != hex[i * 2 + 1]) return false;
    return true;
}

esp_err_t tp_page_index_load(const char *path, uint32_t file_bytes,
    const char *file_sha256, const char *index_sha256, TpPageIndex **output)
{
    *output = NULL;
    if (!file_bytes || file_bytes > INDEX_MAX_PAGES * TP_FILE_PAGE_BYTES) return ESP_ERR_INVALID_SIZE;
    uint32_t pages = (file_bytes + TP_FILE_PAGE_BYTES - 1u) / TP_FILE_PAGE_BYTES;
    if (!file_bytes || !pages || pages > INDEX_MAX_PAGES) return ESP_ERR_INVALID_SIZE;
    size_t bytes = INDEX_HEADER_BYTES + pages * 32u;
    uint8_t *raw = malloc(bytes);
    if (!raw) return ESP_ERR_NO_MEM;
    FILE *file = fopen(path, "rb");
    if (!file) { free(raw); return ESP_ERR_NOT_FOUND; }
    bool complete = fread(raw, 1, bytes, file) == bytes && fgetc(file) == EOF && !ferror(file);
    fclose(file);
    uint8_t digest[32];
    bool valid = complete && !mbedtls_sha256(raw, bytes, digest, 0)
        && hash_equal(digest, index_sha256)
        && !memcmp(raw, "TPGH", 4) && read32(raw + 4) == 1
        && read32(raw + 8) == TP_FILE_PAGE_BYTES && read32(raw + 12) == file_bytes
        && hash_equal(raw + 16, file_sha256);
    if (!valid) { free(raw); return ESP_ERR_INVALID_CRC; }
    TpPageIndex *index = calloc(1, sizeof *index + pages * 32u);
    if (!index) { free(raw); return ESP_ERR_NO_MEM; }
    index->file_bytes = file_bytes;
    index->pages = pages;
    memcpy(index->hashes, raw + INDEX_HEADER_BYTES, pages * 32u);
    free(raw);
    *output = index;
    return ESP_OK;
}

void tp_page_index_free(TpPageIndex *index) { free(index); }

esp_err_t tp_page_index_verify(TpPageIndex *index, uint32_t page,
    const uint8_t *data, size_t bytes)
{
    if (!index || page >= index->pages) return ESP_ERR_INVALID_ARG;
    size_t expected = index->file_bytes - page * TP_FILE_PAGE_BYTES;
    if (expected > TP_FILE_PAGE_BYTES) expected = TP_FILE_PAGE_BYTES;
    if (bytes != expected) return ESP_ERR_INVALID_SIZE;
    /* Package files are read-only for the lifetime of an open session.
     * Uploads require that session to be closed. */
    if (index->verified[page >> 5] & (1u << (page & 31))) return ESP_OK;
    uint8_t digest[32];
    if (mbedtls_sha256(data, bytes, digest, 0)
        || memcmp(digest, index->hashes + page * 32u, 32)) return ESP_ERR_INVALID_CRC;
    index->verified[page >> 5] |= 1u << (page & 31);
    return ESP_OK;
}

bool tp_page_index_rom_verify(void *context, uint32_t page, const uint8_t *data, size_t bytes)
{
    return tp_page_index_verify(context, page, data, bytes) == ESP_OK;
}
