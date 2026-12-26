"""Relocated drawing libraries for the five audited 8 MiB colour releases."""
from hashlib import sha256


# Fixed spans in Princess Spacy's second drawing library. A fast path must
# certify every byte it can execute, even when it jumps across a call.
PRINCESS_SPANS = {
    0x77c: ((0x77c, 0x790), (0x584, 0x59a)),
    0x790: ((0x790, 0x7a0),),
    0x5f0: ((0x5f0, 0x5fc), (0x60e, 0x618), (0x422, 0x4c8)),
    0x618: ((0x618, 0x628), (0x638, 0x658)),
    0x652: ((0x652, 0x658),),
    0x84a: ((0x84a, 0x876), (0x8d4, 0x8f6)),
}


def blit_tick(pc, by_pc, spans, cost):
    """Cross one peripheral tick inside a known RAM and ROM only path.

    Prefixes and delayed branches finish as a unit. At an interrupt the
    original instructions run up to its boundary with all registers live.
    """
    elapsed = mask = extra = 0
    for first, end in spans:
        while first < end:
            op, = by_pc[first]
            width = len(op.words)
            first = op.next_pc
            if op.delayed:
                slot, = by_pc[first]
                width += len(slot.words)
                first = slot.next_pc
            assert width <= 3
            if width >= 2:
                mask |= 1 << (elapsed + width - 1)
            if width == 3:
                extra |= 1 << (elapsed + 1)
            elapsed += width
        assert first == end
    assert elapsed < 64
    delay = f"((left < 32 ? 0x{mask & 0xffffffff:x}u : 0x{mask >> 32:x}u) >> (left & 31)) & 1u"
    if extra:
        delay = f"left == {extra.bit_length() - 1} ? 2u : {delay}"
        assert extra.bit_count() == 1
    if pc == 0x5f0:
        assert elapsed == 52
        delay = f"left == 53 && hi ? 1u : {delay}"
    return f"""
        if (left < (int)({cost})) {{
            if (event_cycle != e->last_tick + 256u || until - event_cycle < ({cost}) - left)
                goto slow_blit_{pc:x};
            unsigned delay = {delay};
            if (until - event_cycle <= delay) goto slow_blit_{pc:x};
            e->cycles = event_cycle + delay;
            periph_tick(e, 256u + delay);
            e->last_tick = e->cycles;
            if (e->pending_irq && (psr_control & 16u) &&
                    e->pending_level > ((psr_control >> 8) & 15u)) goto slow_blit_{pc:x};
            uint64_t next = e->last_tick + 256u;
            if (next > until) next = until;
            left += (int)(next - event_cycle);
            event_cycle = next;
        }}"""


def princess_blit(pc, by_pc, bits, code_test, go):
    if -pc not in bits:
        return ""
    bit = bits[-pc]
    word, mask = f"checks->valid[{bit // 32}]", f"0x{1 << (bit % 32):x}u"
    checks = []
    for start, end in PRINCESS_SPANS[pc]:
        items = []
        if start >> 10 != pc >> 10 or (end - 1) >> 10 != pc >> 10:
            return ""
        while start < end:
            if len(by_pc.get(start, ())) != 1:
                return ""
            items.append(by_pc[start][0])
            start = items[-1].next_pc
        if start != end:
            return ""
        checks.append(code_test(items))
    valid = f"(({word} & {mask}) || ({' && '.join(checks)}))"
    mark = f"{word} |= {mask};"
    if pc == 0x77c:
        return f"""
    if (left > 0 && sp >= 0x1400u && sp <= A0RAM_MAX && !(sp & 3u)
            && e->a0ram[0x12f4] && {valid}) {{
        {mark}
        {blit_tick(pc, by_pc, PRINCESS_SPANS[pc], "21")}
        sp -= 20u;
        uint8_t *s = e->a0ram + sp;
        tp_note_ram_write(checks, sp, 20u);
        tp_ram_store(s, 4, r0); tp_ram_store(s + 4, 4, r1 + 0x1300u);
        tp_ram_store(s + 8, 4, (r2 + 1u) & 65535u);
        tp_ram_store(s + 12, 4, r3); tp_ram_store(s + 16, 4, 0x790u);
        r6 = r0; r7 = r3; r5 = 0x1300u;
        r3 = tp_sign(r6 & 65535u, 16); r2 = tp_sign(r7 & 65535u, 16);
        r4 = r1 = e->a0ram[0x12f4] - 1u;
        (void)tp_sub_live(r1, 0u, &flags, 15u);
        left -= 21;
        {go(0x59a)}
    }}
    slow_blit_{pc:x}: ;"""
    if pc == 0x790:
        return f"""
    if (left >= 8 && sp <= A0RAM_MAX - 12u && r1 >= 0x1300u && r1 < A0RAM_MAX && {valid}) {{
        {mark}
        e->a0ram[r1] = (uint8_t)r4;
        tp_note_ram_write(checks, r1, 1u);
        r0 = (r0 + 1u) & 255u;
        r4 = tp_ram_load(e->a0ram + sp + 8, 4);
        r1 = r2;
        (void)tp_sub_live(r0, r4, &flags, 15u);
        left -= 8;
        if (flags & 10u) {{ {go(0x77c)} }}
        {go(0x7a0)}
    }}"""
    if pc == 0x5f0:
        # Packed, unrotated sprites dominate the arcade. Check both the
        # attribute in r5 and the later memory load used by the pixel reader.
        return f"""
    if (left > 0 && !(r5 & 0x1000u) && sp >= 0x1400u && sp <= A0RAM_MAX
            && r0 <= sp - 20u && !e->flash_busy && !e->flash_autoselect && {valid}) {{
        {mark}
        const uint8_t *s = e->a0ram + r0;
        uint32_t obj = tp_ram_load(s, 4);
        if (obj - 0x02000000u < 0x7e0000u && !(tp_ram_load(s + 12, 2) & 0x8070u)) {{
            bool hi = r7 & 1u;
            // Both nibble paths have identical boundaries up to the last
            // branch. Only the upper nibble executes its delay slot.
            {blit_tick(pc, by_pc, ((0x5f0, 0x5fc), (0x60e, 0x618), (0x422, 0x434), (0x43a, 0x446),
                                   (0x450, 0x45a), (0x464, 0x46c), (0x484, 0x4a6)), "54 + hi")}
            sp -= 4u; tp_ram_store(e->a0ram + sp, 4, 0x618u);
            tp_note_ram_write(checks, sp, 4u);
            const uint8_t *page = e->rom_blk[(obj - 0x02000000u) >> 16];
            unsigned width = page ? page[obj & 65535u] : mem_read8(e, obj);
            r7 = (r7 & 255u) >> 1; r8 &= 255u;
            r6 = alr = r8 * (width >> 1); ahr = 0;
            r5 = obj + 2u;
            uint32_t pos = obj + 6u + tp_ram_load(s + 14, 2) + r7 + r6;
            page = e->rom_blk[(pos - 0x02000000u) >> 16];
            uint32_t v = page ? page[pos & 65535u] : mem_read8(e, pos);
            (void)tp_add_live(pos - 4u - r6, r6, &flags, 15u);
            r4 = hi ? tp_nz_live(v >> 4, &flags, 3u) : tp_logic_live(v & 15u, &flags, 7u);
            sp += 4u; left -= hi ? 55 : 54;
            {go(0x618)}
        }}
    }}
    slow_blit_{pc:x}: ;"""
    if pc == 0x618:
        return f"""
    if (left > 0 && r0 <= A0RAM_MAX - 14u && !(e->a0ram[r0 + 13u] & 32u)
            && sp <= A0RAM_MAX - 20u && {valid}) {{
        {mark}
        if (r4 & 255u) {{
            {blit_tick(pc, by_pc, ((0x618, 0x628), (0x638, 0x646), (0x654, 0x658)), "17")}
        }} else if (left < 19) goto slow_blit_{pc:x};
        r6 = r4 & 255u;
        if (r6) {{
            r6 = tp_add_live(r6, e->a0ram[r0 + 11u], &flags, 15u);
            r4 = r6 & 255u;
            left -= 17;
        }} else {{
            r4 = r1 = tp_sign((r1 - 1u) & 65535u, 16);
            (void)tp_sub_live(r1, 0u, &flags, 15u);
            if ((int32_t)r1 >= 0) {{ left -= 16; {go(0x59a)} }}
            r4 = 0; left -= 19;
        }}
        const uint8_t *s = e->a0ram + sp;
        r0 = tp_ram_load(s, 4); r1 = tp_ram_load(s + 4, 4);
        r2 = tp_ram_load(s + 8, 4); r3 = tp_ram_load(s + 12, 4);
        pc = tp_ram_load(s + 16, 4); sp += 20;
        if (pc == 0x790u) {{ {go(0x790)} }}
        goto quiet_transfer;
    }}
    slow_blit_{pc:x}: ;"""
    if pc == 0x652:
        return f"""
    if (left >= 3 && sp <= A0RAM_MAX - 20u && {valid}) {{
        {mark}
        r4 = 0; left -= 3;
        const uint8_t *s = e->a0ram + sp;
        r0 = tp_ram_load(s, 4); r1 = tp_ram_load(s + 4, 4);
        r2 = tp_ram_load(s + 8, 4); r3 = tp_ram_load(s + 12, 4);
        pc = tp_ram_load(s + 16, 4); sp += 20;
        if (pc == 0x790u) {{ {go(0x790)} }}
        goto quiet_transfer;
    }}"""
    return f"""
    if (left >= 27 && r4 < A0RAM_MAX - 0x1300u && r13 == e->dev.lcd_data_addr
            && r14 <= A0RAM_MAX - 256u && r3 <= A0RAM_MAX - 256u && r2 <= A0RAM_MAX - 256u
            && sp <= A0RAM_MAX - 16u && {valid}) {{
        {mark}
        unsigned index = e->a0ram[0x1300u + r4];
        int cost = r10 > index ? 27 : e->dstram[0x2eb] <= index ? 34 :
                   tp_ram_load(e->a0ram + sp + 12, 4) > 63u ? 39 : 0;
        if (cost && left >= cost) {{
            r12 = (r12 + 1u) & 65535u; r5 = 0x1300u; r9 = index;
            lcd_data(e, e->a0ram[r14 + index]); lcd_data(e, e->a0ram[r3 + index]);
            lcd_data(e, e->a0ram[r2 + index]); e->lcd_writes += 3u;
            r11 = (r11 + 1u) & 255u; r4 = r12;
            (void)tp_sub_live(r11, r0, &flags, 15u);
            left -= cost;
            if (flags & 10u) {{ {go(0x84a)} }}
            {go(0x8f6)}
        }}
    }}"""

# (ROM file offset, byte count) copied to A0RAM starting at zero. The
# dispatcher also compares live instruction words before using these paths.
DRAW_LIBRARIES = {
    "eadbfb3db63894dc5c84e7979ffb3405146a37f62836c139f865a22e8fbcc574": (0x4facc6, 0xc70),
    "1d6ffd9390286533320ae2d331a9a89292b736a3f3f68b214aeccec295e273ea": (0x50083e, 0xbe0),
    "fd315af00f99b4acdf73a2b1670c9bdfdb5776c994ba7a03e853fd6688fc4d8c": (0x4fceca, 0xc70),
    "d24de38bac50a9818123a298816c54499d669c60e5c8205f2031a26bf89be192": (0x52aa80, 0xe12),
    "8d4ecee25e0759fcb958e81d8ed98f2457a65698c0c0a97a330b0743170b13b9": (0x562840, 0xd08),
}


# Recognize relocated libraries independently of the rest of a ROM.
# Only enable a hand-optimized pixel routine if its code is also covered by
# the fingerprint. The variable words below are outside that routine.
_DRAW_SIGNATURES = {
    0x50083e: (0xbe0, "3154775623faf8b751b3f7b0096198ea5f82dccb3c6c89017b689ce22f1ef462"),
    0x4fceca: (0xc70, "ee2849bb221c606bc9154937d111f4edd0a13b850aa7e8c4d02f8f7cd5a57ad6"),
    0x4facc6: (0xc70, "ac96aa547d27c729ae45128e7bd41b2e104fc8a840442b0be1b6c457d924d8aa"),
    0x52aa80: (0xe12, "96ca52e3c14a1cd3a59f81797b8bf947b5ba08816e2acea0c4f8e463461969e4"),
    0x562840: (0xd08, "3f2c8833cdedd11b9a1d9d30d75f60050e05ad7f0e4daa926e2c26f9575b4ced"),
}


def drawing_layout(image):
    if len(image) != 8388608:
        return None
    known = DRAW_LIBRARIES.get(sha256(image).hexdigest())
    if known:
        return (*known, known[0])
    marker = bytes.fromhex("6430046800c0a118")
    offset = image.find(marker)
    if offset < 0 or offset & 1 or image.find(marker, offset + 1) >= 0:
        return None
    for template, (size, digest) in _DRAW_SIGNATURES.items():
        block = bytearray(image[offset:offset+size])
        if len(block) != size:
            continue
        if size == 0xbe0:
            for pos in (0x174, 0x176, 0x7a2, 0x7d2, 0x8d8, 0x8da, 0x980, 0x982, 0xb2c):
                block[pos:pos+2] = bytes(2)
        if sha256(block).hexdigest() == digest:
            return offset, size, template
    return None


def drawing_library(image, base):
    if base != 0x02000000 or len(image) != 8388608:
        return ()
    span = drawing_layout(image)
    if span is None:
        return ()
    offset, size, _ = span
    return ((0, image[offset:offset + size]),)


def combine_cold_pages(ranges, compact_pages, page_shift):
    """Share identical cold instruction bodies across adjacent 2 KiB pages."""
    result = []
    for start, end in ranges:
        if (result and result[-1][1] == start and end - result[-1][0] <= 4096
                and start >> page_shift in compact_pages and result[-1][0] >> page_shift in compact_pages):
            result[-1] = result[-1][0], end
        else:
            result.append((start, end))
    return result

# Entry PC and sprite attribute offset in the matching drawing library.
PIXEL_ROUTINES = {
    0x4facc6: (0x422, 12), 0x50083e: (0x392, 12), 0x4fceca: (0x422, 12),
    0x52aa80: (0x52c, 14), 0x562840: (0x422, 14),
}


def pixel_routine(image, base):
    if base != 0x02000000 or len(image) != 8388608:
        return None
    span = drawing_layout(image)
    return PIXEL_ROUTINES.get(span[2]) if span else None


def pixel_pages(routine):
    """Allocate independent validation bits on both sides of a 1 KiB boundary."""
    if routine:
        pc = routine[0]
        while pc < routine[0] + 0xa6:
            yield pc
            pc = (pc | 1023) + 1


def sprite_entries(routine):
    if not routine:
        return {}
    pc, attr = routine
    first = pc + 0xa6
    second = first + (0xbc if attr == 12 else 0xbe)
    return {first: True, second: False}


def sprite_entry(pc, stack, routine, by_pc, bits, code_test, go):
    """Save the four live registers and enter the first nonempty scan."""
    count = 15 if stack else 11
    following = pc + 2 * count
    if -pc not in bits or pc >> 10 != (following - 1) >> 10:
        return ""
    items = []
    addr = pc
    while addr < following:
        if len(by_pc.get(addr, ())) != 1:
            return ""
        items.append(by_pc[addr][0])
        addr = items[-1].next_pc
    if addr != following or len(by_pc.get(addr, ())) != 1:
        return ""
    load = items[6 if stack else 2]
    if not load.code.startswith("r4 = UINT32_C("):
        return ""
    layers = int(load.code.split("(")[1].split(")")[0], 16)
    bit = bits[-pc]
    word, mask = f"checks->valid[{bit // 32}]", f"0x{1 << (bit % 32):x}u"
    size = 24 if stack else 16
    coords = """
        r6 = tp_sign(r6 & 65535u, 16);
        r7 = tp_sign(r7 & 65535u, 16);
        tp_ram_store(saved - 8, 4, r6);
        tp_ram_store(saved - 4, 4, r7);""" if stack else """
        r3 = tp_sign(r6 & 65535u, 16);
        r2 = tp_sign(r7 & 65535u, 16);"""
    return f"""
    if (left >= {count} && sp >= {layers + 1 + size}u && sp <= A0RAM_MAX && !(sp & 3u)
            && e->a0ram[{layers}] && (({word} & {mask}) || ({code_test(items)}))) {{
        {word} |= {mask};
        uint8_t *saved = e->a0ram + sp - 16u;
        sp -= {size}u;
        tp_note_ram_write(checks, sp, {size}u);
        tp_ram_store(saved, 4, r0); tp_ram_store(saved + 4, 4, r1);
        tp_ram_store(saved + 8, 4, r2); tp_ram_store(saved + 12, 4, r3);
        {coords}
        r1 = e->a0ram[{layers}] - 1u;
        r4 = {'r1' if routine[1] == 12 else '20u'};
        (void)tp_sub_live(r1, 0u, &flags, 15u);
        left -= {count};
        {go(following)}
    }}"""


def scan_tick(scan, head):
    """A missed layer ends with the five-word latch, a hit omits it."""
    elapsed = mask = 0
    for item in scan.prefix:
        assert len(item.words) <= 2 and not (item.delayed and len(item.words) == 2)
        if len(item.words) == 2 or item.delayed:
            mask |= 1 << (elapsed + 1)
        elapsed += len(item.words)
    assert elapsed < 60 and sum(len(i.words) for i in scan.latch) == 5
    # At a short budget the scan enters with just one candidate. No guest
    # register has been changed yet, so a due IRQ can resume the scalar path.
    return f"""
                if (left < (int)cost) {{
                    if (event_cycle != e->last_tick + 256u || until - event_cycle < cost - left)
                        goto scalar_{head:x};
                    unsigned delay = !hit && (unsigned)left >= cost - 5u
                        ? (unsigned)left == cost - 1u
                        : ((left < 32 ? 0x{mask & 0xffffffff:x}u : 0x{mask >> 32:x}u) >> (left & 31)) & 1u;
                    if (until - event_cycle <= delay) goto scalar_{head:x};
                    e->cycles = event_cycle + delay;
                    periph_tick(e, 256u + delay);
                    e->last_tick = e->cycles;
                    if (e->pending_irq && (psr_control & 16u) &&
                            e->pending_level > ((psr_control >> 8) & 15u)) goto scalar_{head:x};
                    uint64_t next = e->last_tick + 256u;
                    if (next > until) next = until;
                    left += (int)(next - event_cycle);
                    event_cycle = next;
                }}"""


def pixel_reader(routine, by_pc, bits, code_test, go):
    """Read a sprite in the span before the next event, else use scalar code."""
    start, attr = routine
    conditions, mark = [], []
    for first in pixel_pages(routine):
        items = []
        end = min((first | 1023) + 1, start + 0xa6)
        pc = first
        if -first not in bits:
            return ""
        while pc < end:
            if len(by_pc.get(pc, ())) != 1:
                return ""
            items.append(by_pc[pc][0])
            pc = items[-1].next_pc
        if pc != end:
            return ""
        bit = bits[-first]
        word = f"checks->valid[{bit // 32}]"
        mask = f"0x{1 << (bit % 32):x}u"
        conditions.append(f"(({word} & {mask}) || ({code_test(items)}))")
        mark.append(f"{word} |= {mask};")
    returns = [ins.next_pc + 2 for seq in by_pc.values() for ins in seq
               if ins.flow == "call" and ins.target == start and ins.delayed and ins.pc < 0x800
               and len(by_pc.get(ins.next_pc, ())) == 1 and len(by_pc[ins.next_pc][0].words) == 1]
    shortcuts = " ".join(f"if (pc == {addr}u) {{ {go(addr)} }}" for addr in returns)
    return f"""
    if (left >= 37 && sp <= A0RAM_MAX - 4u && r6 <= A0RAM_MAX - {attr + 4}u &&
        !e->flash_busy && !e->flash_autoselect && {' && '.join(conditions)}) {{
        {' '.join(mark)}
        const uint8_t *s = e->a0ram + r6;
        uint32_t obj = tp_ram_load(s, 4);
        uint32_t attr = tp_ram_load(s + {attr}, 2);
        if (obj - 0x02000000u < 0x800000u) {{
            unsigned x = r7 & 255u, y = r8 & 255u;
            unsigned cost = 37;
            if (attr & 64u) {{ unsigned tmp = x; x = y; y = tmp; cost += 3; }}
            if (attr & 32u) {{ y = (s[9] - 1u - y) & 255u; cost += 5; }}
            if (attr & 16u) {{ x = (s[8] - 1u - x) & 255u; cost += 5; }}
            bool packed = !(attr & 32768u);
            bool upper = packed && (x & 1u);
            if (packed) cost += upper ? 7u : 6u;
            if (left >= (int)cost) {{
                const uint8_t *page = e->rom_blk[(obj - 0x02000000u) >> 16];
                unsigned width = page ? page[obj & 65535u] : mem_read8(e, obj);
                unsigned row = y * (width >> packed);
                x >>= packed;
                uint32_t pos = obj + 6u + tp_ram_load(s + {attr + 2}, 2) + x + row;
                if (pos - 0x02000000u < 0x800000u) {{
                    page = e->rom_blk[(pos - 0x02000000u) >> 16];
                    uint32_t v = page ? page[pos & 65535u] : mem_read8(e, pos);
                    r7 = x; r8 = y; alr = r6 = row; ahr = 0; r5 = obj + 2u;
                    (void)tp_add_live(pos - 4u - row, row, &flags, 15u);
                    r4 = !packed ? v : upper ? tp_nz_live(v >> 4, &flags, 3u)
                                              : tp_logic_live(v & 15u, &flags, 7u);
                    left -= (int)cost;
                    pc = tp_ram_load(e->a0ram + sp, 4); sp += 4;
                    {shortcuts}
                    goto quiet_transfer;
                }}
            }}
        }}
    }}"""
