#pragma once
#include "ir_link.h"

void tp_ble_begin(void);
void tp_ble_play(Emu *machine, TpIrBind bind);
void tp_ble_pause(void);
/* Extra wall-clock turnaround requested after an IrLAP discovery slot, in ms. */
unsigned tp_ble_exchange(void);
void tp_ble_status(void);
bool tp_ble_linked(void);
bool tp_ble_idle(void);
