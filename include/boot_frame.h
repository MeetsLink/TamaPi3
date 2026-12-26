#pragma once
#include "native_runtime.h"

// Earliest complete splash after the LCD clear and the border writes.
// Tama-Go presents a blank LCD until its first power-on setup screen.
static inline unsigned tp_boot_frame_ms(TpMachineProfile profile)
{
    switch (profile) {
    case TP_MACHINE_TAMAGO: return 3730;
    case TP_MACHINE_IDL: return 380;
    case TP_MACHINE_PLUS_COLOR: return 320;
    default: return 310;
    }
}

