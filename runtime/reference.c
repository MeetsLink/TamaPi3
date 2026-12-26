/* This translation unit is linked only into computer discovery and verification. */
#define TC_HOST 1
#include "reference_trace.h"
#define TC_INSTRUCTION_OBSERVER tp_observe_instruction
#define cpu_reset tp_reference_reset
#define cpu_step tp_reference_step_impl
#include "../third_party/paramix/core/tc_cpu.c"

extern void tp_observe_successor(Emu *e);
void tp_reference_step(Emu *e)
{
    tp_reference_step_impl(e);
    tp_observe_successor(e);
}
