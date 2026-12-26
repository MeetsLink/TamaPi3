/* Tama-Go public execution and observation interface. C11, no platform headers. */
#ifndef TAMAPI_CLEAN_TG_H
#define TAMAPI_CLEAN_TG_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct tg_machine tg_machine;
typedef struct {
    uint64_t cycles;             /* actual processor clock count, including sleep */
    uint16_t pc;
    uint8_t a, x, y, sp, p;      /* P as on a 6502, bits 4 and 5 ignored on comparison */
    uint8_t bank;
    uint8_t sleeping;
    uint8_t fault;               /* zero for normal operation */
} tg_cpu;

/* Memory owned by the caller. Allocate tg_size() bytes aligned to max_align_t.
   ROM and chip memory must remain readable until detached. */
size_t tg_size(void);
int tg_init(tg_machine *m, const uint8_t *rom, size_t bytes);
void tg_attach(tg_machine *m, const uint8_t *data, size_t bytes); /* NULL,0 ejects */
int tg_tick(tg_machine *m, uint8_t keys, int16_t pcm[48]); /* one ms, pressed A=1 B=2 C=4 */
void tg_inspect(const tg_machine *m, tg_cpu *state);
const uint8_t *tg_ram(const tg_machine *m);       /* 1536 bytes */
const uint8_t *tg_lcd(const tg_machine *m);       /* 512 bytes of live LCD RAM */
const uint8_t *tg_display(const tg_machine *m);   /* 512 bytes latched for display */
const uint8_t *tg_eeprom(const tg_machine *m);    /* 4096 bytes */
uint8_t tg_read(tg_machine *m, uint16_t address); /* bus access with side effects */
void tg_write(tg_machine *m, uint16_t address, uint8_t value);

/* All int functions use 0 for success. Snapshot excludes pointers and ROMs.
   Load on a machine initialized with the same ROM and currently attached chip. */
size_t tg_snapshot_size(void);
int tg_save(const tg_machine *m, void *dst, size_t bytes);
int tg_load(tg_machine *m, const void *src, size_t bytes);

#ifdef __cplusplus
}
#endif
#endif
