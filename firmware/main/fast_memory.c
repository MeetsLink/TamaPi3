#include "fast_memory.h"
#include "esp_heap_caps.h"
#include "page_index.h"
#include "tc.h"

/* All callers are on the game task. The ELF verification window is closed
 * before the machine opens, so it can reuse the same internal memory. */
static struct {
    size_t size;
    void *ptr;
    bool in_use;
} slots[] = {
    {128 * 128 * sizeof(uint16_t), NULL, false},
    {sizeof(Emu) > TP_FILE_PAGE_BYTES ? sizeof(Emu) : TP_FILE_PAGE_BYTES, NULL, false}
};

void tp_reserve_game_memory(void)
{
    for (int i = 1; i >= 0; --i)
        slots[i].ptr = heap_caps_malloc(slots[i].size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void *tp_fast_alloc(size_t bytes)
{
    if (bytes >= slots[0].size) {
        for (unsigned i = 0; i < 2; ++i) {
            if (slots[i].ptr && !slots[i].in_use && slots[i].size >= bytes) {
                slots[i].in_use = true;
                return slots[i].ptr;
            }
        }
    }
    return heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void tp_fast_free(void *ptr)
{
    if (!ptr) return;
    for (unsigned i = 0; i < 2; ++i) {
        if (ptr == slots[i].ptr) { slots[i].in_use = false; return; }
    }
    heap_caps_free(ptr);
}
