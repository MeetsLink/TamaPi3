#ifndef TAMAPI_IR_LINK_H
#define TAMAPI_IR_LINK_H
#include "tc.h"

/* Owned by the game task. The radio exchanges bytes only between guest slices. */
typedef struct TpIrWire {
    uint16_t rx_pos, rx_end, tx_end;
    bool online, overflow;
    uint8_t rx[256], tx[256];
} TpIrWire;

typedef void (*TpIrBind)(Emu *, TpIrWire *);
void tp_ir_bind(Emu *machine, TpIrWire *wire);

/* Optional fourth ELF loader argument. A NULL binder selects the host HLE. */
typedef struct TpIrLoad {
    uint32_t size;
    bool supported;
    TpIrBind bind;
} TpIrLoad;
#endif
