/* Included only for the identified Princess and 15th Anniversary releases.
 * The second arcade game scans its input flags in a closed loop at 024c7a3e.
 * On the idle path it calls the three byte getters, both flag getters, the
 * charger GPIO check, and the sound and display status routines. These touch
 * r4..r8, NZVC, four scratch stack words and the already-zero charger byte.
 * Holding A also scans the nine note slots until a hit can be processed.
 * The input port is read-only and buttons are stable inside one run call.
 */
#include <string.h>

typedef struct {
    uint32_t pc, sp, psr, regs[5], stack[4];
#ifdef TP_ARCADE_15TH
    uint32_t r1;
#endif
} TpArcadePhase;

enum { ArcadeMaxSteps = 256, ArcadeMaxCycles = 400 };
typedef struct {
    uint32_t r0, local40, local44, status, gpio, a_flag;
} TpArcadeInputs;

typedef struct {
    TpArcadePhase phases[ArcadeMaxSteps];
    uint16_t boundary[ArcadeMaxCycles + 1], at[ArcadeMaxCycles + 1];
    uint32_t r3, notes[7], selected_note;
    TpArcadeInputs inputs;
    unsigned period;
} TpArcadeLoop;

/* The S3 launcher enters a loaded module from its game task. Desktop builds
 * keep a table per thread. All keys and phases contain only guest values. */
#ifdef __XTENSA__
static TpArcadeLoop arcade_loop;
#else
static _Thread_local TpArcadeLoop arcade_loop;
#endif

static void arcade_capture(TpArcadePhase *phase, Emu *e, const uint8_t *stack)
{
    phase->pc = e->pc;
    phase->sp = e->sp;
    phase->psr = tp_psr(e);
#ifdef TP_ARCADE_15TH
    phase->r1 = e->r[1];
#endif
    memcpy(phase->regs, e->r + 4, sizeof phase->regs);
    memcpy(phase->stack, stack, sizeof phase->stack);
}

static bool arcade_idle(Emu *e, TpArcadeInputs *inputs)
{
    /* Keep the scratch stack and the two frame locals in A0RAM or IVRAM,
     * disjoint from the polled globals and from all peripheral registers. */
    uint32_t start = e->sp - 16u;
    if (start > A0RAM_MAX - 88u && start - 0x80000u > IVRAM_MAX - 88u) return false;
    const uint8_t *frame = tp_ram_address(e, start, 88);
    const uint8_t *d = e->dstram;
#ifdef TP_ARCADE_15TH
    /* The puzzle polls three input bytes, the timeout bit, the charger,
     * matching sound cursors and the idle LCD. Only the idle path from
     * 024c2ae4 to 024c294c and back is closed. It also uses r1. */
    if (d[0xdc] || d[0xdd] || d[0xde] || (d[0xdf] & 0x20u) || d[0xe9]
        || (d[0x206] & 15u)) return false;
#else
    if (d[0xdd] || d[0xde] || (d[0xdf] & 0x24u) || d[0xe9]) return false;
#endif
    if (d[0x305] != d[0x306] || d[0x1d6] == ((d[0x206] & 15) ? 1 : 2)) return false;
    inputs->r0 = e->r[0]; /* Saved by the sound callback. */
#ifdef TP_ARCADE_15TH
    (void)frame;
    inputs->local40 = inputs->local44 = 0;
#else
    inputs->local40 = tp_ram_load(frame + 80, 4);
    inputs->local44 = tp_ram_load(frame + 84, 4);
#endif
    inputs->status = (uint32_t)d[0xdf] | ((uint32_t)d[0x305] << 8)
        | ((uint32_t)d[0x1d6] << 16) | ((uint32_t)d[0x206] << 24);
    inputs->gpio = mem_read8(e, 0x300380u);
    inputs->a_flag = d[0xdc];
    return inputs->local40 != 1 && inputs->local44 != 1 && (inputs->gpio & 0x40u);
}

static bool arcade_same_head(const TpArcadePhase *a, const TpArcadePhase *b)
{
#ifdef TP_ARCADE_15TH
    if (a->r1 != b->r1) return false;
#endif
    if (a->pc != b->pc || a->sp != b->sp || a->psr != b->psr) return false;
    for (unsigned i = 0; i < 5; ++i)
        if (a->regs[i] != b->regs[i]) return false;
    for (unsigned i = 0; i < 4; ++i)
        if (a->stack[i] != b->stack[i]) return false;
    return true;
}

/* The A scan reads nine triples at SP+8, the selection at SP+0x24, and
 * r3 in the call's delay slot. stack points to the scratch area at SP-16. */
static bool arcade_same_notes(const TpArcadeLoop *loop, const Emu *e, const uint8_t *stack)
{
    if (loop->r3 != e->r[3] || loop->selected_note != stack[16 + 0x24]) return false;
    for (unsigned i = 0; i < 7; ++i)
        if (loop->notes[i] != tp_ram_load(stack + 24 + i * 4, 4)) return false;
    return true;
}

/* Each phase ends on an original instruction boundary, including prefix words
 * and delay slots. Leave at the first hit or interrupt, before its handler. */
static void arcade_record(TpArcadeLoop *loop, Emu *e, uint8_t *stack, uint64_t until, TpRamChecks *checks)
{
    uint64_t start = e->cycles;
    unsigned count = 0, period = 0;
    loop->period = 0;
    do {
        if (e->pc == 0x024c7a64u) return; /* Fallthrough after the delay slot starts hit processing. */
        if (e->cycles - e->last_tick >= 256u) {
            uint32_t pc = e->pc, sp = e->sp;
            if (!tp_prepare_native(e, until, checks) || pc != e->pc || sp != e->sp) return;
        }
        arcade_capture(&loop->phases[count], e, stack);
        tp_native_run(e, e->cycles + 1u);
        unsigned end = (unsigned)(e->cycles - start);
        if (e->stopped || e->halted || e->ext_count || end <= period || end > ArcadeMaxCycles) return;
        ++count;
        while (period < end) {
            ++period;
            loop->boundary[period] = (uint16_t)end;
            loop->at[period] = (uint16_t)count;
        }
    } while (e->pc != loop->phases[0].pc && count < ArcadeMaxSteps);
    TpArcadePhase end_state;
    arcade_capture(&end_state, e, stack);
    if (arcade_same_head(loop->phases, &end_state)) {
        loop->at[0] = loop->boundary[0] = loop->at[period] = 0;
        loop->period = period;
    }
}

static __attribute__((noinline)) bool arcade_replay(Emu *e, uint64_t until, TpRamChecks *checks)
{
    TpArcadeInputs inputs;
    if (!arcade_idle(e, &inputs)) return false;
    TpArcadeLoop *loop = &arcade_loop;
    uint8_t *stack = tp_ram_address(e, e->sp - 16u, 16);
    TpArcadePhase head;
    arcade_capture(&head, e, stack);
    const TpArcadeInputs *key = &loop->inputs;
    if (!loop->period || key->r0 != inputs.r0 || key->local40 != inputs.local40
        || key->local44 != inputs.local44 || key->status != inputs.status || key->gpio != inputs.gpio
        || key->a_flag != inputs.a_flag || !arcade_same_head(loop->phases, &head)
        || (inputs.a_flag && !arcade_same_notes(loop, e, stack))) {
        loop->inputs = inputs;
        if (inputs.a_flag) {
            loop->r3 = e->r[3];
            loop->selected_note = stack[16 + 0x24];
            for (unsigned i = 0; i < 7; ++i)
                loop->notes[i] = tp_ram_load(stack + 24 + i * 4, 4);
        }
        arcade_record(loop, e, stack, until, checks);
    }
    tp_note_ram_write(checks, head.sp - 16u, 16);
    tp_note_ram_write(checks, 0x840e9u, 1);
    if (!loop->period) return true;
    if (e->cycles - e->last_tick >= 256u
        && (!tp_prepare_native(e, until, checks) || e->pc != head.pc || e->sp != head.sp)) return true;

    /* Reconstruct the complete CPU state before polling at the exact tick or
     * caller deadline. An accepted IRQ returns immediately to normal dispatch. */
    unsigned period = loop->period;
    unsigned phase = 0;
    while (e->cycles < until) {
        uint64_t next = e->last_tick + 256u;
        if (next > until) next = until;
        unsigned distance = (unsigned)(next - e->cycles);
        unsigned offset = (phase + distance) % period;
        unsigned landing = loop->boundary[offset];
        e->cycles = next + landing - offset;
        phase = landing == period ? 0 : landing;
        const TpArcadePhase *p = &loop->phases[loop->at[phase]];
        e->pc = p->pc;
        e->sp = p->sp;
#ifdef TP_ARCADE_15TH
        e->r[1] = p->r1;
#endif
        tp_set_psr(e, p->psr);
        memcpy(e->r + 4, p->regs, sizeof p->regs);
        memcpy(stack, p->stack, sizeof p->stack);
        if (e->cycles >= until || !tp_prepare_native(e, until, checks)
            || e->pc != p->pc || e->sp != p->sp) break;
    }
    return true;
}
