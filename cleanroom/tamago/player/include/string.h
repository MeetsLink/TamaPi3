/* Only used for the freestanding WASM player. */
#ifndef TG_WASM_LIBC_H
#define TG_WASM_LIBC_H
#include <stddef.h>
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int value, size_t n);
int memcmp(const void *lhs, const void *rhs, size_t n);
#endif
