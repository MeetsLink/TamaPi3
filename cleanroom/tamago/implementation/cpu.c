#include "core.h"

/* Each bus access here is a programmer-visible transfer. The scheduler
 * receives the whole instruction time, including internal and idle cycles. */
static inline uint8_t fetch(tg_machine *m)
{
    uint16_t pc = m->s.cpu.pc++;
    if (pc >= 0xc000) return m->rom[pc - 0xc000];
    return tg_read(m, pc);
}

static inline uint16_t operand(tg_machine *m)
{
    uint16_t lo = fetch(m);
    return (uint16_t)(lo | (fetch(m) << 8));
}

static inline uint16_t word(tg_machine *m, uint16_t address)
{
    uint16_t lo = tg_read(m, address);
    return (uint16_t)(lo | (tg_read(m, (uint16_t)(address + 1)) << 8));
}

static inline uint16_t ptr_zp(tg_machine *m, uint8_t zp)
{
    uint16_t lo = m->s.ram[zp];
    return (uint16_t)(lo | (m->s.ram[(uint8_t)(zp + 1)] << 8));
}

static inline void push(tg_machine *m, uint8_t value)
{
    m->s.ram[0x100 | m->s.cpu.sp--] = value;
}

static inline uint8_t pop(tg_machine *m)
{
    return m->s.ram[0x100 | ++m->s.cpu.sp];
}

static inline void push_pc(tg_machine *m, uint16_t pc)
{
    push(m, (uint8_t)(pc >> 8));
    push(m, (uint8_t)pc);
}

static inline uint16_t pop_pc(tg_machine *m)
{
    uint16_t lo = pop(m);
    return (uint16_t)(lo | (pop(m) << 8));
}

static inline void flag(tg_cpu *r, uint8_t mask, int set)
{
    r->p = set ? r->p | mask : r->p & ~mask;
}

static inline uint8_t nz(tg_cpu *r, uint8_t value)
{
    r->p = (r->p & ~(P_N | P_Z)) | (value & P_N) | (value ? 0 : P_Z);
    return value;
}

static inline void compare(tg_cpu *r, uint8_t left, uint8_t right)
{
    flag(r, P_C, left >= right);
    nz(r, (uint8_t)(left - right));
}

static unsigned branch(tg_machine *m, int taken)
{
    unsigned encoded = fetch(m);
    if (!taken) return 2;
    int displacement = (int)(encoded ^ 0x80) - 128;
    uint16_t base = m->s.cpu.pc;
    m->s.cpu.pc = (uint16_t)(base + displacement);
    return 2;
}

unsigned tg_interrupt(tg_machine *m, uint16_t vector, int software)
{
    tg_cpu *r = &m->s.cpu;
    push_pc(m, r->pc);
    push(m, (r->p & ~P_B) | P_U | (software ? P_B : 0));
    if (vector != 0xfffa) r->p |= P_I;
    r->pc = word(m, vector);
    r->sleeping = 0;
    return software ? 7 : 0;
}

/* The target latches N, Z and V before any decimal adjustment. */
static void add(tg_cpu *r, uint8_t value)
{
    unsigned a = r->a;
    unsigned carry = r->p & P_C;
    unsigned sum = a + value + carry;
    nz(r, (uint8_t)sum);
    flag(r, P_V, (~(a ^ value) & (sum ^ a) & 0x80) != 0);
    unsigned decimal = (r->p & P_D) != 0;
    if (decimal) {
        unsigned lo = (a & 15) + (value & 15) + carry;
        if (lo > 9) lo = 16 | ((lo + 6) & 15);
        sum = (a & 0xf0) + (value & 0xf0) + lo;
    }
    if (decimal && sum >= 0xa0) sum += 0x60;
    flag(r, P_C, sum > 255);
    r->a = (uint8_t)sum;
}

static void subtract(tg_cpu *r, uint8_t value)
{
    int a = r->a;
    int borrow = !(r->p & P_C);
    int result = a - value - borrow;
    nz(r, (uint8_t)result);
    unsigned decimal = (r->p & P_D) != 0;
    flag(r, P_V, (a ^ value) & (a ^ result) & 0x80);
    flag(r, P_C, result >= 0);
    if (decimal) {
        if (result < 0) result -= 0x60;
        if ((a & 15) - borrow < (value & 15)) result -= 6;
    }
    r->a = (uint8_t)result;
}

/* ORA, AND, EOR, ADC, STA, LDA, CMP and SBC share an address decoder.
 * Indexed stores have a fixed extra cycle. Page changes have no penalty. */
static unsigned alu(tg_machine *m, uint8_t op)
{
    tg_cpu *r = &m->s.cpu;
    unsigned group = op >> 5;
    int store = group == 4;
    uint16_t base, addr;
    unsigned clocks;
    uint8_t data;
    switch (op & 31) {
    case 0x01: addr = ptr_zp(m, (uint8_t)(fetch(m) + r->x)); clocks = 6; break;
    case 0x05: addr = fetch(m); clocks = 3; break;
    case 0x09:
        data = fetch(m);
        clocks = 2;
        goto apply;
    case 0x0d: addr = operand(m); clocks = 4; break;
    case 0x11:
        base = ptr_zp(m, fetch(m));
        addr = (uint16_t)(base + r->y);
        clocks = 5 + store;
        break;
    case 0x15: addr = (uint8_t)(fetch(m) + r->x); clocks = 4; break;
    default: /* abs,Y or abs,X */
        base = operand(m);
        addr = (uint16_t)(base + ((op & 4) ? r->x : r->y));
        clocks = 4 + store;
        break;
    }
    if (store) {
        tg_write(m, addr, r->a);
        return clocks;
    }
    data = tg_read(m, addr);
apply:
    switch (group) {
    case 0: r->a = nz(r, r->a | data); break;
    case 1: r->a = nz(r, r->a & data); break;
    case 2: r->a = nz(r, r->a ^ data); break;
    case 3: add(r, data); break;
    case 5: r->a = nz(r, data); break;
    case 6: compare(r, r->a, data); break;
    case 7: subtract(r, data); break;
    }
    return clocks;
}

static uint8_t change(tg_cpu *r, uint8_t value, unsigned group)
{
    unsigned carry = r->p & P_C;
    switch (group) {
    case 0:
    case 1: /* ASL, ROL */
        flag(r, P_C, value & 0x80);
        return nz(r, (uint8_t)((value << 1) | (group == 1 && carry)));
    case 2:
    case 3: /* LSR, ROR */
        flag(r, P_C, value & 1);
        return nz(r, (uint8_t)((value >> 1) | (group == 3 ? carry << 7 : 0)));
    default: /* DEC, INC */
        return nz(r, (uint8_t)(value + (group == 6 ? -1 : 1)));
    }
}

static unsigned modify(tg_machine *m, uint8_t op)
{
    uint16_t addr;
    unsigned clocks;
    if (op & 8) {
        uint16_t base = operand(m);
        addr = (uint16_t)(base + ((op & 16) ? m->s.cpu.x : 0));
        clocks = 6 + !!(op & 16);
    } else {
        addr = (uint8_t)(fetch(m) + ((op & 16) ? m->s.cpu.x : 0));
        clocks = 5 + !!(op & 16);
    }
    tg_write(m, addr, change(&m->s.cpu, tg_read(m, addr), op >> 5));
    return clocks;
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static unsigned execute_bus(tg_machine *m, uint8_t op)
{
    tg_cpu *r = &m->s.cpu;
    uint16_t addr, base;
    uint8_t value, mask;

    if ((op & 3) == 1 && op != 0x89)
        return alu(m, op);

    if ((op & 31) == 0x10) {
        static const uint8_t conditions[4] = {P_N, P_V, P_C, P_Z};
        mask = conditions[op >> 6];
        return branch(m, !!(r->p & mask) == !!(op & 0x20));
    }

    if ((op & 7) == 6 && (op < 0x80 || op >= 0xc0))
        return modify(m, op);

    switch (op) {
    case 0x00: /* BRK skips a signature byte */
        ++r->pc;
        return tg_interrupt(m, 0xfffe, 1);
    case 0x20: /* JSR */
        addr = operand(m);
        push_pc(m, (uint16_t)(r->pc - 1));
        r->pc = addr;
        return 6;
    case 0x40: /* RTI */
        r->p = (pop(m) & ~P_B) | P_U;
        r->pc = pop_pc(m);
        return 6;
    case 0x60: r->pc = (uint16_t)(pop_pc(m) + 1); return 6;
    case 0x4c: r->pc = operand(m); return 3;
    case 0x6c: /* NMOS indirect JMP wraps the high-byte read within its page. */
        addr = operand(m);
        value = tg_read(m, addr);
        addr = (addr & 0xff00) | (uint8_t)(addr + 1);
        r->pc = (uint16_t)(value | (tg_read(m, addr) << 8));
        return 5;

    case 0x08: push(m, r->p | P_U | P_B); return 3;
    case 0x48: push(m, r->a); return 3;
    case 0x28: r->p = (pop(m) & ~P_B) | P_U; return 4;
    case 0x68: r->a = nz(r, pop(m)); return 4;

    case 0x8a: r->a = nz(r, r->x); return 2;
    case 0x98: r->a = nz(r, r->y); return 2;
    case 0x9a: r->sp = r->x; return 2;
    case 0xa8: r->y = nz(r, r->a); return 2;
    case 0xaa: r->x = nz(r, r->a); return 2;
    case 0xba: r->x = nz(r, r->sp); return 2;

    case 0x0a: case 0x2a: case 0x4a: case 0x6a:
        r->a = change(r, r->a, op >> 5);
        return 2;
    case 0x88: r->y = nz(r, (uint8_t)(r->y - 1)); return 2;
    case 0xc8: r->y = nz(r, (uint8_t)(r->y + 1)); return 2;
    case 0xca: r->x = nz(r, (uint8_t)(r->x - 1)); return 2;
    case 0xe8: r->x = nz(r, (uint8_t)(r->x + 1)); return 2;

    case 0x18: r->p &= ~P_C; return 2;
    case 0x38: r->p |= P_C; return 2;
    case 0x58: r->p &= ~P_I; return 2;
    case 0x78: r->p |= P_I; return 2;
    case 0xb8: r->p &= ~P_V; return 2;
    case 0xd8: r->p &= ~P_D; return 2;
    case 0xf8: r->p |= P_D; return 2;

    case 0x24: case 0x2c: /* BIT */
        addr = op & 8 ? operand(m) : fetch(m);
        value = tg_read(m, addr);
        flag(r, P_Z, !(r->a & value));
        r->p = (r->p & ~(P_N | P_V)) | (value & (P_N | P_V));
        return op & 8 ? 4 : 3;

    case 0x84: tg_write(m, fetch(m), r->y); return 3;
    case 0x86: tg_write(m, fetch(m), r->x); return 3;
    case 0x8c: tg_write(m, operand(m), r->y); return 4;
    case 0x8e: tg_write(m, operand(m), r->x); return 4;
    case 0x94: tg_write(m, (uint8_t)(fetch(m) + r->x), r->y); return 4;
    case 0x96: tg_write(m, (uint8_t)(fetch(m) + r->y), r->x); return 4;

    case 0xa0: r->y = nz(r, fetch(m)); return 2;
    case 0xa2: r->x = nz(r, fetch(m)); return 2;
    case 0xa4: r->y = nz(r, tg_read(m, fetch(m))); return 3;
    case 0xa6: r->x = nz(r, tg_read(m, fetch(m))); return 3;
    case 0xac: r->y = nz(r, tg_read(m, operand(m))); return 4;
    case 0xae: r->x = nz(r, tg_read(m, operand(m))); return 4;
    case 0xb4: r->y = nz(r, tg_read(m, (uint8_t)(fetch(m) + r->x))); return 4;
    case 0xb6: r->x = nz(r, tg_read(m, (uint8_t)(fetch(m) + r->y))); return 4;
    case 0xbc: case 0xbe:
        base = operand(m);
        addr = (uint16_t)(base + (op == 0xbc ? r->x : r->y));
        value = nz(r, tg_read(m, addr));
        if (op == 0xbc) r->y = value;
        else r->x = value;
        return 4;

    case 0xc0: compare(r, r->y, fetch(m)); return 2;
    case 0xc4: compare(r, r->y, tg_read(m, fetch(m))); return 3;
    case 0xcc: compare(r, r->y, tg_read(m, operand(m))); return 4;
    case 0xe0: compare(r, r->x, fetch(m)); return 2;
    case 0xe4: compare(r, r->x, tg_read(m, fetch(m))); return 3;
    case 0xec: compare(r, r->x, tg_read(m, operand(m))); return 4;

    case 0xea: return 2;
    default: /* Undefined opcodes are all single-byte NOPs on this target. */
        return 2;
    }
}

/* The interpreter still fetches and executes one opcode at a time. These
 * common ROM cases share the instruction pointer calculation. No operand
 * access can cross a mapping boundary here. A partial image or a boundary
 * uses the complete bus implementation above.
 *
 * The optional GNU dispatch table holds label differences, so it does
 * not require an absolute code relocation for each opcode in the ELF. */
#ifndef TG_RELATIVE_DISPATCH
# if defined(__GNUC__) && defined(__XTENSA__)
#  define TG_RELATIVE_DISPATCH 1
# else
#  define TG_RELATIVE_DISPATCH 0
# endif
#endif

#if TG_RELATIVE_DISPATCH
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#define TG_CASE(hex) tg_op_##hex:
#else
#define TG_CASE(hex) case 0x##hex:
#endif

unsigned tg_step(tg_machine *m)
{
    tg_cpu *r = &m->s.cpu;
    uint16_t pc = r->pc;
    const uint8_t *page = m->code[pc >> 14];
    unsigned offset = pc & 0x3fff;
    if (!page || offset > 0x3ffd) return execute_bus(m, fetch(m));
    const uint8_t *ip = page + offset;
    uint8_t op = *ip;
    uint8_t *ram = m->s.ram;
    uint16_t addr;

#if TG_RELATIVE_DISPATCH
#define TG_ENTRY(hex) [0x##hex] = (char *)&&tg_op_##hex - (char *)&&tg_generic
    static const int32_t targets[256] = {
        TG_ENTRY(a5), TG_ENTRY(85), TG_ENTRY(d0), TG_ENTRY(f0),
        TG_ENTRY(20), TG_ENTRY(60), TG_ENTRY(18), TG_ENTRY(69),
        TG_ENTRY(e8), TG_ENTRY(a9), TG_ENTRY(ea), TG_ENTRY(8d),
        TG_ENTRY(29), TG_ENTRY(4c), TG_ENTRY(c9), TG_ENTRY(ca),
        TG_ENTRY(ad), TG_ENTRY(68), TG_ENTRY(48), TG_ENTRY(a6),
        TG_ENTRY(a2), TG_ENTRY(86), TG_ENTRY(84), TG_ENTRY(a4),
        TG_ENTRY(a0), TG_ENTRY(88), TG_ENTRY(c8), TG_ENTRY(65),
        TG_ENTRY(45), TG_ENTRY(05), TG_ENTRY(25), TG_ENTRY(c5),
        TG_ENTRY(09), TG_ENTRY(49), TG_ENTRY(8a), TG_ENTRY(aa),
        TG_ENTRY(e6), TG_ENTRY(2c),
    };
    goto *((char *)&&tg_generic + targets[op]);
#else
    switch (op) {
#endif
    TG_CASE(a5) r->pc = pc + 2; r->a = nz(r, ram[ip[1]]); return 3;
    TG_CASE(85) r->pc = pc + 2; ram[ip[1]] = r->a; return 3;
    TG_CASE(e6) {
        r->pc = pc + 2;
        uint8_t zp = ip[1];
        ram[zp] = nz(r, (uint8_t)(ram[zp] + 1));
        return 5;
    }
    TG_CASE(2c) {
        r->pc = pc + 3;
        addr = (uint16_t)(ip[1] | (ip[2] << 8));
        uint8_t data = (addr & 0xf000) == 0x3000
            ? tg_io_read(m, (uint8_t)addr) : tg_read(m, addr);
        r->p = (r->p & ~(P_N | P_V | P_Z)) | (data & (P_N | P_V))
             | ((data & r->a) ? 0 : P_Z);
        return 4;
    }
    TG_CASE(d0)
    TG_CASE(f0)
        r->pc = (uint16_t)(pc + 2);
        if (!!(r->p & P_Z) == !!(op & 0x20))
            r->pc = (uint16_t)(r->pc + ((int)(ip[1] ^ 128) - 128));
        return 2;
    TG_CASE(20)
        push_pc(m, (uint16_t)(pc + 2));
        r->pc = (uint16_t)(ip[1] | (ip[2] << 8));
        return 6;
    TG_CASE(60) r->pc = (uint16_t)(pop_pc(m) + 1); return 6;
    TG_CASE(18) r->pc = pc + 1; r->p &= ~P_C; return 2;
    TG_CASE(69) r->pc = pc + 2; add(r, ip[1]); return 2;
    TG_CASE(e8) r->pc = pc + 1; r->x = nz(r, (uint8_t)(r->x + 1)); return 2;
    TG_CASE(a9) r->pc = pc + 2; r->a = nz(r, ip[1]); return 2;
    TG_CASE(ea) r->pc = pc + 1; return 2;
    TG_CASE(8d)
        r->pc = pc + 3;
        addr = (uint16_t)(ip[1] | (ip[2] << 8));
        if (addr < 1536) ram[addr] = r->a;
        else tg_write(m, addr, r->a);
        return 4;
    TG_CASE(29) r->pc = pc + 2; r->a = nz(r, r->a & ip[1]); return 2;
    TG_CASE(4c) r->pc = (uint16_t)(ip[1] | (ip[2] << 8)); return 3;
    TG_CASE(c9) r->pc = pc + 2; compare(r, r->a, ip[1]); return 2;
    TG_CASE(ca) r->pc = pc + 1; r->x = nz(r, (uint8_t)(r->x - 1)); return 2;
    TG_CASE(ad)
        r->pc = pc + 3;
        addr = (uint16_t)(ip[1] | (ip[2] << 8));
        r->a = nz(r, addr < 1536 ? ram[addr] : tg_read(m, addr));
        return 4;
    TG_CASE(68) r->pc = pc + 1; r->a = nz(r, pop(m)); return 4;
    TG_CASE(48) r->pc = pc + 1; push(m, r->a); return 3;
    TG_CASE(a6) r->pc = pc + 2; r->x = nz(r, ram[ip[1]]); return 3;
    TG_CASE(a2) r->pc = pc + 2; r->x = nz(r, ip[1]); return 2;
    TG_CASE(86) r->pc = pc + 2; ram[ip[1]] = r->x; return 3;
    TG_CASE(84) r->pc = pc + 2; ram[ip[1]] = r->y; return 3;
    TG_CASE(a4) r->pc = pc + 2; r->y = nz(r, ram[ip[1]]); return 3;
    TG_CASE(a0) r->pc = pc + 2; r->y = nz(r, ip[1]); return 2;
    TG_CASE(88) r->pc = pc + 1; r->y = nz(r, (uint8_t)(r->y - 1)); return 2;
    TG_CASE(c8) r->pc = pc + 1; r->y = nz(r, (uint8_t)(r->y + 1)); return 2;
    TG_CASE(65) r->pc = pc + 2; add(r, ram[ip[1]]); return 3;
    TG_CASE(45) r->pc = pc + 2; r->a = nz(r, r->a ^ ram[ip[1]]); return 3;
    TG_CASE(05) r->pc = pc + 2; r->a = nz(r, r->a | ram[ip[1]]); return 3;
    TG_CASE(25) r->pc = pc + 2; r->a = nz(r, r->a & ram[ip[1]]); return 3;
    TG_CASE(c5) r->pc = pc + 2; compare(r, r->a, ram[ip[1]]); return 3;
    TG_CASE(09) r->pc = pc + 2; r->a = nz(r, r->a | ip[1]); return 2;
    TG_CASE(49) r->pc = pc + 2; r->a = nz(r, r->a ^ ip[1]); return 2;
    TG_CASE(8a) r->pc = pc + 1; r->a = nz(r, r->x); return 2;
    TG_CASE(aa) r->pc = pc + 1; r->x = nz(r, r->a); return 2;
#if TG_RELATIVE_DISPATCH
tg_generic:
#else
    default: break;
    }
#endif
    r->pc = pc + 1;
    return execute_bus(m, op);
}

#undef TG_CASE
#if TG_RELATIVE_DISPATCH
#undef TG_ENTRY
#pragma GCC diagnostic pop
#endif
