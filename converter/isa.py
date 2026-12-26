"""S1C33 PE instruction decoding and direct scalar C expressions.

Only the offline converter imports this module. The emitted source contains one
line per 16-bit instruction, including separate ext prefix lines.
"""
from dataclasses import dataclass


class DecodeError(ValueError):
    pass


def u32(value):
    return value & 0xffffffff


def sign(value, bits):
    mask = 1 << (bits - 1)
    return (value ^ mask) - mask


def constant(value):
    return f"UINT32_C(0x{u32(value):08x})"


@dataclass(frozen=True)
class Instruction:
    pc: int
    words: tuple
    name: str
    code: str
    flow: str = "next"
    target: object = None
    condition: str = "1"
    delayed: bool = False
    changes_interrupt_mask: bool = False

    @property
    def address(self):
        return self.pc + 2 * (len(self.words) - 1)

    @property
    def next_pc(self):
        return self.pc + 2 * len(self.words)


CONDITIONS = {
    4: "(!(psr & 2u) && ((psr ^ (psr >> 2)) & 1u) == 0)",
    5: "(((psr ^ (psr >> 2)) & 1u) == 0)",
    6: "(((psr ^ (psr >> 2)) & 1u) != 0)",
    7: "((psr & 2u) || ((psr ^ (psr >> 2)) & 1u))",
    8: "((psr & 10u) == 0)",
    9: "(!(psr & 8u))",
    10: "(psr & 8u)",
    11: "(psr & 10u)",
    12: "(psr & 2u)",
    13: "(!(psr & 2u))",
}


def decode(pc, words):
    words = tuple(words)
    if not words or len(words) > 3:
        raise DecodeError(f"{pc:08x} invalid instruction length")
    if any(w >> 13 != 6 for w in words[:-1]) or words[-1] >> 13 == 6:
        raise DecodeError(f"{pc:08x} invalid ext sequence")
    hw = words[-1]
    ext = [w & 0x1fff for w in words[:-1]]
    n = len(ext)
    ext_value = (ext[0] if n == 1 else (ext[0] << 13) | ext[1]) if n else 0
    rd, rs = hw & 15, (hw >> 4) & 15
    dst, src = f"r{rd}", f"r{rs}"
    cls = hw >> 13
    op1, op2 = (hw >> 10) & 7, (hw >> 8) & 3
    address = pc + 2 * n

    def ins(name, code="", **flow):
        return Instruction(pc, words, name, code, **flow)

    def bad(reason):
        raise DecodeError(f"{pc:08x} {hw:04x} {reason}")

    def alu(op, left, right, target=dst):
        if op == 2:
            return ins("cmp", f"(void)tp_sub({left}, {right}, &psr);")
        operations = {
            0: f"tp_add({left}, {right}, &psr)",
            1: f"tp_sub({left}, {right}, &psr)",
            3: right,
            4: f"tp_logic({left} & {right}, &psr)",
            5: f"tp_logic({left} | {right}, &psr)",
            6: f"tp_logic({left} ^ {right}, &psr)",
            7: f"tp_logic(~({right}), &psr)",
        }
        names = {0: "add", 1: "sub", 3: "ld.w", 4: "and", 5: "or", 6: "xor", 7: "not"}
        return ins(names[op], f"{target} = {operations[op]};")

    def shift(op, amount):
        amount = f"(({amount}) & 31u)"
        expressions = {
            0: f"{dst} >> {amount}", 1: f"{dst} << {amount}",
            2: f"tp_asr({dst}, {amount})", 3: f"{dst} << {amount}",
            4: f"tp_ror({dst}, {amount})", 5: f"tp_rol({dst}, {amount})",
        }
        return ins(("srl", "sll", "sra", "sla", "rr", "rl")[op],
                   f"{dst} = tp_nz({expressions[op]}, &psr);")

    def memory(op, addr, post=False):
        widths = (1, 1, 2, 2, 4, 1, 2, 4)
        width = widths[op]
        code = f"address = {addr}; "
        if post:
            code += f"value = {src} + {width}u; "
        if op < 5:
            expr = f"RD{width * 8}(address)"
            if op in (0, 2):
                expr = f"tp_sign({expr}, {width * 8})"
            code += f"{dst} = {expr};"
        else:
            code += f"WR{width * 8}(address, {dst});"
        if post:
            code += f" {src} = value;"
        return ins(("ld.b", "ld.ub", "ld.h", "ld.uh", "ld.w", "st.b", "st.h", "st.w")[op], code)

    if cls == 0:
        group, delayed = (hw >> 9) & 15, bool(hw & 0x100)
        if group >= 4:
            low = hw & 255
            if n == 0:
                offset = sign(low, 8) * 2
            elif n == 1:
                offset = (sign(ext[0], 13) << 9) | (low << 1)
            else:
                offset = ((ext[0] & 0x1ff8) << 19) | (ext[1] << 9) | (low << 1)
            flow = "call" if group == 14 else "jump" if group == 15 else "branch"
            return ins(flow, flow=flow, target=u32(address + offset),
                       condition=CONDITIONS.get(group, "1"), delayed=delayed)
        cnst = (hw >> 4) & 3
        if cnst == 0:
            operation = group * 8 + int(delayed) * 4 + ((hw >> 6) & 3)
            if operation == 0:
                return ins("nop", "(void)0;")
            if operation in (1, 2):
                code = "e->halted = true; "
                code += "e->halt_hard = !(e->cmu.opt & 0x3e00u); e->wake_at = CYC() + 20000u;" if operation == 1 else "e->halt_hard = true;"
                return ins("slp" if operation == 1 else "halt", code, flow="sleep")
            if operation == 8:
                return ins("pushn", " ".join(f"PUSH(r{i});" for i in range(rd, -1, -1)))
            if operation == 9:
                return ins("popn", " ".join(f"r{i} = POP();" for i in range(rd + 1)))
            if operation in (11, 15):
                return ins("jpr", flow="jump", target=f"{constant(address)} + {dst}", delayed=operation == 15)
            if operation in (16, 17):
                return ins("brk" if operation == 16 else "retd", "e->stopped = true; e->stop_pc = pc;", flow="stop")
            if operation == 18:
                return ins("int", f"PUSH(pc); PUSH(psr); psr &= ~16u; pc = RD32(ttbr + {(12 + (hw & 3)) * 4}u);", flow="computed")
            if operation == 19:
                return ins("reti", "psr = POP(); pc = POP();", flow="computed")
            flows = {24: "call", 25: "return", 26: "jump", 28: "call", 29: "return", 30: "jump"}
            if operation in flows:
                return ins(flows[operation], flow=flows[operation], target=dst,
                           delayed=operation in (28, 29, 30))
            return bad("unsupported class 0 operation")
        if cnst == 1 and group == 0:
            operation = (hw >> 6) & 7
            if operation == 0:
                return ins("push", f"PUSH({dst});")
            if operation == 1:
                return ins("pop", f"{dst} = POP();")
            if operation == 2 and rd in (2, 3):
                return ins("pushs", "PUSH(alr);" if rd == 2 else "PUSH(ahr); PUSH(alr);")
            if operation == 3 and rd in (2, 3):
                return ins("pops", "alr = POP();" if rd == 2 else "alr = POP(); ahr = POP();")
            if operation == 7:
                return ins("ld.cf", "psr &= ~15u;")
        return bad("unsupported class 0 encoding")
    if cls == 1:
        if op2 == 3:
            if op1 > 5:
                return bad("reserved shift")
            return shift(op1, str(rs + 16) + "u")
        if op2 == 2:
            if n and op1 in (3, 7):
                return bad("ext on register move or not")
            return alu(op1, src if n else dst, constant(ext_value) if n else src)
        if n and op2 == 1:
            return bad("ext on post-increment")
        return memory(op1, f"{src} + {constant(ext_value)}", op2 == 1)
    if cls == 2:
        low = (hw >> 4) & 63
        offset = low * (1, 1, 2, 2, 4, 1, 2, 4)[op1] if not n else (
            (ext[0] << 6) | low if n == 1 else (ext[0] << 19) | (ext[1] << 6) | low)
        return memory(op1, f"sp + {constant(offset)}")
    if cls == 3:
        low = (hw >> 4) & 63
        value = low if not n else ((ext[0] << 6) | low if n == 1 else (ext[0] << 19) | (ext[1] << 6) | low)
        if op1 not in (0, 1) and n < 2:
            value = sign(value, 6 if not n else 19)
        return alu(op1, dst, constant(value))
    if cls == 4:
        if op1 in (0, 1):
            return ins("add.sp" if op1 == 0 else "sub.sp", f"sp {'+=' if op1 == 0 else '-='} {(hw & 1023) * 4}u;")
        if op2 == 2 and op1 in (4, 6):
            if op1 == 4:
                expr = f"({src} << 24) | (({src} & 0xff00u) << 8) | (({src} >> 8) & 0xff00u) | ({src} >> 24)"
            else:
                expr = f"(({src} & 0x00ff0000u) << 8) | (({src} >> 8) & 0x00ff0000u) | (({src} & 0xffu) << 8) | (({src} >> 8) & 0xffu)"
            return ins("swap" if op1 == 4 else "swaph", f"{dst} = {expr};")
        return shift(op1 - 2, str(rs) + "u" if op2 == 0 else src)
    if cls == 5:
        operation = op1 * 4 + op2
        special = {0: "psr", 1: "sp", 2: "alr", 3: "ahr", 8: "ttbr", 10: "idir", 11: "dbbr", 15: "pc"}
        if operation == 0:
            if rd not in special:
                return bad("invalid special destination register")
            return ins("ld.special", f"{special[rd]} = {src};", flow="computed" if rd == 15 else "next",
                       changes_interrupt_mask=rd == 0)
        if operation == 4:
            if rs not in special:
                return bad("invalid special source register")
            value = constant(address) if rs == 15 else special[rs]
            return ins("ld.special", f"{dst} = {value};")
        if operation in (1, 5, 9, 13):
            bits = 8 if operation in (1, 5) else 16
            expr = f"tp_sign({src} & {constant((1 << bits) - 1)}, {bits})" if operation in (1, 9) else f"{src} & {constant((1 << bits) - 1)}"
            return ins("ld.extend", f"{dst} = {expr};")
        if operation in (2, 6):
            a, b = f"({dst} & 0xffffu)", f"({src} & 0xffffu)"
            if operation == 2:
                a, b = f"(int32_t)tp_sign({a}, 16)", f"(int32_t)tp_sign({b}, 16)"
            return ins("mlt.h", f"alr = (uint32_t)({a} * {b});")
        if operation in (10, 14):
            expr = f"(int64_t)(int32_t){dst} * (int32_t){src}" if operation == 10 else f"(uint64_t){dst} * {src}"
            return ins("mlt.w", f"product = (uint64_t)({expr}); alr = (uint32_t)product; ahr = (uint32_t)(product >> 32);")
        if operation in (8, 12, 16, 20):
            pos = hw & 7
            code = f"address = {src} + {constant(ext_value)}; value = RD8(address); "
            if operation == 8:
                code += f"psr = (psr & ~2u) | ((uint32_t)((value & {1 << pos}u) == 0) << 1);"
            else:
                expr = {12: f"value & ~{1 << pos}u", 16: f"value | {1 << pos}u", 20: f"value ^ {1 << pos}u"}[operation]
                code += f"WR8(address, {expr});"
            return ins({8: "btst", 12: "bclr", 16: "bset", 20: "bnot"}[operation], code)
        if operation in (17, 21):
            return ins("ld.c", "(void)0;")
        if operation in (24, 28):
            return ins("adc" if operation == 24 else "sbc", f"{dst} = tp_{'adc' if operation == 24 else 'sbc'}({dst}, {src}, &psr);")
        if operation == 31:
            op3, bit = (hw >> 6) & 3, hw & 31
            if op3 == 0:
                return ins("do.c", "(void)0;")
            if op3 in (1, 2):
                code = f"psr {'|=' if op3 == 1 else '&='} {'~' if op3 == 2 else ''}{1 << bit}u;" if bit <= 4 else "(void)0;"
                return ins("psrset" if op3 == 1 else "psrclr", code, changes_interrupt_mask=bit == 4)
        return bad("unsupported class 5 encoding")
    return bad("reserved instruction class")
