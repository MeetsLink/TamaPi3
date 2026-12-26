#ifndef TAMAPI_NATIVE_WAIT_H
#define TAMAPI_NATIVE_WAIT_H
#include <stdint.h>

/* Execute LD.W, CMP #0, JREQ as a unit when its operand is ordinary RAM. */
typedef unsigned (*TpRamWait)(const uint8_t *, uint32_t *, uint32_t *, unsigned);
unsigned tp_ram_wait_core(const uint8_t *ram, uint32_t *value, uint32_t *flags, unsigned budget);
extern TpRamWait tp_ram_wait;

#endif
