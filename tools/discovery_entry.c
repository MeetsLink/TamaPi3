#include "native_runtime.h"
void tp_native_run(Emu *e, uint64_t until)
{
    (void)until;
    tp_fail(e, e->pc, TP_STOP_UNKNOWN_PC);
}
