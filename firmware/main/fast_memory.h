#pragma once
#include <stddef.h>
void tp_reserve_game_memory(void);
void *tp_fast_alloc(size_t bytes);
void tp_fast_free(void *ptr);
