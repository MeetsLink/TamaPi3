#ifndef TAMAPI_PAGE_INDEX_H
#define TAMAPI_PAGE_INDEX_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#define TP_FILE_PAGE_BYTES 65536u
typedef struct TpPageIndex TpPageIndex;

esp_err_t tp_page_index_load(const char *path, uint32_t file_bytes,
    const char *file_sha256, const char *index_sha256, TpPageIndex **output);
void tp_page_index_free(TpPageIndex *index);
esp_err_t tp_page_index_verify(TpPageIndex *index, uint32_t page,
    const uint8_t *data, size_t bytes);
bool tp_page_index_rom_verify(void *context, uint32_t page,
    const uint8_t *data, size_t bytes);
#endif
