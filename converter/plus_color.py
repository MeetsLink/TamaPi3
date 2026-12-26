"""Event-bounded translations of Plus Color v040 ZH r6 drawing and card loops."""


def card_wait():
    # Read the timer byte, call the key test, return and branch back. The
    # return address remains observable even when every iteration polls zero.
    return """
    if (left >= 17 && r0 == 0x840b2u && !e->dstram[0xb2] && !(e->dstram[0xb3] & 32u)
        && sp - 4u < A0RAM_MAX - 3u) {
        tp_note_ram_write(CHECKS, sp - 4u, 4);
        tp_ram_store(e->a0ram + sp - 4u, 4, 0xc32bf0u);
        r4 = 0; (void)tp_sub_live(0, 0, &flags, 15u);
        left %= 17;
    }"""


def drawing_paths(by_pc, bits, normal_jump, code_test):
    """Only run complete sections that fit before the next interrupt/tick.

    Each entry guards exactly the RAM instructions it replaces. Falling
    through to the normal translation preserves all intermediate exits.
    """
    paths, hot = {}, []
    heads = {0x380a, 0x389e, 0x38b8, 0x38fe, 0x3906, 0x3940, 0x396a, 0x3980}
    # A single code-page certificate protects all the edges in the pixel
    # loop. Keep the scalar translation available at every entry.
    pc = 0x380a
    library = []
    while pc < 0x3aa8:
        if len(by_pc.get(pc, ())) != 1:
            return {}, []
        instruction = by_pc[pc][0]
        if pc < 0x398e:
            library.append(instruction)
        pc = instruction.next_pc
    if not heads.issubset(bits) or any(0xc00 <= pc < 0x3000 or 0x4000 <= pc < 0x8000 for pc in bits):
        return {}, []
    bit = bits[0x396a]
    valid = f"checks->valid[{bit // 32}]"
    flag = f"0x{1 << (bit % 32):x}u"

    def go(pc):
        if pc == 0x396a:
            return "goto color_row;"
        return f"goto color_{pc:x};" if pc in heads else normal_jump(pc)

    def guard_words(items, address):
        # Keep the comparison out of the hot instruction stream. The RAM
        # page is invalidated on any guest write or interrupt stack push.
        words = [word for ins in items for word in ins.words]
        assert len(words) % 2 == 0 and address % 4 == 0
        pairs = ", ".join(f"0x{lo | hi << 16:08x}u" for lo, hi in zip(words[::2], words[1::2]))
        return f"tp_color_words(e->a0ram + {address}u, (const uint32_t[]){{{pairs}}}, {len(words)//2}u)"

    def split_mask(*ranges):
        """Cycle offsets inside an indivisible instruction or delay pair."""
        mask = cycles = 0
        for begin, end in ranges:
            while begin < end:
                ins = by_pc[begin][0]
                begin = ins.next_pc
                if ins.delayed:
                    begin = by_pc[begin][0].next_pc
                size = (begin - ins.pc) // 2
                if size == 3 and ins.pc == 0x3a08:
                    # The index loop falls back at the first prefix.
                    mask |= 1 << (cycles + 2)
                elif size == 2:
                    mask |= 1 << (cycles + 1)
                elif size != 1:
                    raise ValueError("unexpected Plus Color instruction width")
                cycles += size
            assert begin == end
        return f"UINT64_C(0x{mask:x})"

    def section(start, end, budget, body, guard="1"):
        if start not in bits or start >> 10 != (end - 1) >> 10:
            return
        items = []
        pc = start
        while pc < end:
            if len(by_pc.get(pc, ())) != 1:
                return
            items.append(by_pc[pc][0])
            pc = items[-1].next_pc
        if pc != end:
            return
        word = f"checks->valid[{bits[start] // 32}]"
        mask = f"0x{1 << (bits[start] % 32):x}u"
        condition = f"left >= {budget}"
        if start in (0x389e, 0x38fe, 0x3940, 0x396a, 0x3980):
            condition = f"COLOR_FITS({budget}, {split_mask((start, end))})"
        if start in heads:
            paths[start] = f"    if ({valid} & {flag}) goto color_{start:x};"
            if start == 0x396a:
                paths[start] += f"""
    if (tp_code_word(e, 0x380au) == {library[0].words[0]}u &&
        {guard_words(library[1:-1], 0x380c)} && tp_code_word(e, 0x398cu) == {library[-1].words[0]}u) {{
        {valid} |= {flag};
        goto color_396a;
    }}"""
            paths[start] += f"\nscalar_{start:x}:"
            hot.append(f"""
color_{start:x}:
    if (({guard}) && {condition}) {{
        {body}
    }}
    goto scalar_{start:x};""")
            return
        paths[start] = f"""
    if (left >= 0 && ({guard}) && (({word} & {mask}) || ({guard_words(items, start)})) && {condition}) {{
        {word} |= {mask};
        {body}
    }}"""

    # Stack frame of the back-to-front sprite lookup. Keep all pushes in
    # memory, including the local x coordinate and the nested return PC.
    section(0x389e, 0x38b8, 13, f"""
        sp -= 20u;
        uint8_t *s = e->a0ram + sp;
        tp_ram_store(s+4, 4, r0); tp_ram_store(s+8, 4, r1);
        tp_ram_store(s+12, 4, r2); tp_ram_store(s+16, 4, r3);
        r6 = tp_sign(r6 & 65535u, 16);
        tp_ram_store(s, 4, r6);
        r4 = r1 = (uint32_t)e->a0ram[0x66c] - 1u;
        r3 = tp_sign(r7 & 65535u, 16);
        (void)tp_sub_live(r1, 0, &flags, 15u);
        if (r1 == UINT32_MAX) {{ left -= 12; {go(0x393e)} }}
        left -= 13; {go(0x38b8)}
    """, "sp >= 0x4014u && sp <= A0RAM_MAX")

    # The rectangle test has four early rejects. Compute the actual cost
    # before advancing the guest clock, so empty/transparent entries don't
    # force the scalar path at every 256-cycle boundary.
    section(0x38b8, 0x393e, 0, f"""
        const uint32_t index = r1, addr = 0x36cu + index * 16u;
        const uint8_t *entry = e->a0ram + addr;
        const uint32_t object = tp_ram_load(entry, 4);
        uint32_t dx = r7, dy = r8, delta = 0x36cu;
        unsigned cost = 14;
        if (object) {{
            delta = r3 - tp_ram_load(entry + 6, 2);
            dy = tp_sign(delta & 65535u, 16);
            cost = (int32_t)dy < 0 ? 22 : 27;
            if (dy < entry[9]) {{
                delta = tp_ram_load(e->a0ram + sp, 4) - tp_ram_load(entry + 4, 2);
                dx = tp_sign(delta & 65535u, 16);
                cost = (int32_t)dx < 0 || dx < entry[8] ? 35 : 40;
            }}
        }}
        bool hit = cost == 35 && dx < entry[8];
        uint64_t splits = 0;
        if (left < (int)cost) {{
            splits = hit ? {split_mask((0x38b8,0x38fe))} :
                cost == 14 ? {split_mask((0x38b8,0x38ca),(0x3934,0x393e))} :
                cost == 22 ? {split_mask((0x38b8,0x38da),(0x3934,0x393e))} :
                cost == 27 ? {split_mask((0x38b8,0x38e4),(0x3934,0x393e))} :
                cost == 35 ? {split_mask((0x38b8,0x38f4),(0x3934,0x393e))} :
                {split_mask((0x38b8,0x38fe),(0x3934,0x393e))};
        }}
        if (COLOR_FITS(cost, splits)) {{
            left -= cost;
            r0 = addr; r2 = object; r5 = delta; r7 = dx; r8 = dy;
            if (hit) {{
                (void)tp_sub_live(entry[8], dx, &flags, 15u);
                {go(0x38fe)}
            }}
            r4 = r1 = index - 1u;
            (void)tp_sub_live(r1, 0, &flags, 15u);
            if (index == 0) {{ {go(0x393e)} }}
            {go(0x38b8)}
        }}
    """, "r4 == r1 && r1 <= (A0RAM_MAX - 0x37cu) / 16u && sp <= A0RAM_MAX - 4u")

    section(0x38fe, 0x3906, 4, f"""
        r7 &= 255u; r8 &= 255u; r6 = r0;
        sp -= 4u;
        tp_ram_store(e->a0ram + sp, 4u, 0x3906u);
        left -= 4; {go(0x380a)}
    """, "sp >= 0x4004u && sp <= A0RAM_MAX")

    # The source is a ROM address. Respect overlays, flash modes, swapped
    # blocks and 64 KiB crossings. Non-ROM sources use the original loads.
    section(0x380a, 0x389e, 0, f"""
        const uint8_t *sprite = e->a0ram + r6;
        const uint32_t object = tp_ram_load(sprite, 4);
        if (object - 0xc00000u < 0x400000u) {{
            unsigned attr = sprite[12], x = r7 & 255u, y = r8 & 255u;
            unsigned cost = 18;
            if (attr & 32u) {{ y = (sprite[9] - y - 1u) & 255u; cost += 5; }}
            if (attr & 16u) {{ x = (sprite[8] - x - 1u) & 255u; cost += 5; }}
            const uint8_t *src = e->rom_blk[(object - 0xc00000u) >> 16];
            unsigned stride = src ? src[object & 65535u] : mem_read8(e, object);
            bool packed = !(attr & 128u), high = packed && (x & 1u);
            if (packed) {{ x >>= 1; stride >>= 1; }}
            uint32_t row = y * stride;
            uint32_t offset = object + 6u + tp_ram_load(sprite+14, 2) + x + row;
            unsigned cycles = cost + (packed ? (high ? 20u : 19u) : 13u);
            uint64_t splits = 0;
            if (left < (int)cycles) {{
                unsigned flip_y = (attr & 32u) ? 5 : 0;
                splits = {split_mask((0x380a,0x381c))};
                if (flip_y) splits |= {split_mask((0x381c,0x3826))} << 9;
                splits |= {split_mask((0x3826,0x3830))} << (9 + flip_y);
                if (attr & 16u) splits |= {split_mask((0x3830,0x383a))} << (14 + flip_y);
                splits |= {split_mask((0x383a,0x3842))} << (cost - 4);
                splits |= (!packed ? {split_mask((0x3842,0x385a))} :
                    high ? {split_mask((0x385a,0x3880))} :
                    {split_mask((0x385a,0x3862),(0x3880,0x389c))}) << cost;
            }}
            if (offset - 0xc00000u < 0x400000u && COLOR_FITS(cycles, splits)) {{
                src = e->rom_blk[(offset - 0xc00000u) >> 16];
                uint32_t color = src ? src[offset & 65535u] : mem_read8(e, offset);
                r7 = x; r8 = y; alr = r6 = row; ahr = 0; r5 = object + 2u;
                (void)tp_add_live(offset - 4u - row, row, &flags, 15u);
                if (packed) {{
                    r4 = high ? tp_nz_live(color >> 4, &flags, 3u) : tp_logic_live(color & 15u, &flags, 7u);
                }} else {{ r4 = color; }}
                left -= cycles;
                pc = tp_ram_load(e->a0ram + sp, 4); sp += 4;
                if (pc == 0x3906u) {{ {go(0x3906)} }}
                goto quiet_transfer;
            }}
        }}
    """, "r6 <= A0RAM_MAX - 16u && sp <= A0RAM_MAX - 4u && !e->flash_busy && !e->flash_autoselect")

    section(0x3906, 0x393e, 0, f"""
        unsigned cost = (r4 & 255u) ? 15 : 16;
        uint32_t splits = cost == 15 ? {split_mask((0x3906,0x3916),(0x3924,0x3932))} :
                                       {split_mask((0x3906,0x3916),(0x3924,0x3928),(0x3932,0x393e))};
        if (COLOR_FITS(cost, splits)) {{
        r6 = r4 & 255u;
        if (r6) {{
            r6 = tp_add_live(r6, e->a0ram[r0+11], &flags, 15u);
            r4 = r6 & 255u; left -= 15; {go(0x3940)}
        }}
        r4 = r1 = tp_sign((r1 - 1u) & 65535u, 16);
        (void)tp_sub_live(r1, 0, &flags, 15u);
        left -= 16;
        if ((int32_t)r1 < 0) {{ {go(0x393e)} }}
        {go(0x38b8)}
        }}
    """, "r0 <= A0RAM_MAX - 13u && !(e->a0ram[r0 + 12u] & 64u)")

    section(0x3940, 0x3946, 3, f"""
        const uint8_t *s = e->a0ram + sp;
        r0 = tp_ram_load(s+4, 4); r1 = tp_ram_load(s+8, 4);
        r2 = tp_ram_load(s+12, 4); r3 = tp_ram_load(s+16, 4);
        pc = tp_ram_load(s+20, 4); sp += 24; left -= 3;
        if (pc == 0x3980u) {{ {go(0x3980)} }}
        goto quiet_transfer;
    """, "sp <= A0RAM_MAX - 24u")

    section(0x396a, 0x3980, 11, f"""
        r1 = tp_ram_load(e->a0ram + sp + 12u, 4);
        r4 = (r1 + 1u) & 65535u;
        tp_ram_store(e->a0ram + sp + 12u, 4, r4);
        r5 = 0xcf4u; r1 = tp_add_live(r1, r5, &flags, 15u);
        r6 = r0; r7 = r3; sp -= 4;
        tp_ram_store(e->a0ram + sp, 4, 0x3980u);
        left -= 11; {go(0x389e)}
    """, "sp >= 0x4004u && sp <= A0RAM_MAX - 16u")
    section(0x3980, 0x398e, 7, f"""
        e->a0ram[r1] = (uint8_t)r4;
        r0 = (r0 + 1u) & 255u;
        (void)tp_sub_live(r0, r2, &flags, 15u);
        r4 = r3; left -= 7;
        if (r0 <= r2) {{ {go(0x396a)} }}
        {go(0x398e)}
    """, "r1 >= 0xcf4u && r1 < 0x3000u")
    # Unmodified colors follow the short arm and stream two palette bytes.
    # Preserve clipping and palette effects via scalar exits. In RGB565 mode
    # the first byte only fills pix_buf. Let the controller commit the pair.
    section(0x39f8, 0x3aa8, 0, f"""
        uint8_t *cursor = e->a0ram + sp + 12u;
        unsigned index = tp_ram_load(cursor, 4);
        bool rgb565 = e->lcd.cmd == 0x2c && e->lcd.pix_n == 0 && (e->lcd.colmod & 15u) == 5;
        while (index < 0x3000u - 0xcf4u) {{
            unsigned pixel = e->a0ram[0xcf4u + index];
            if (r11 <= pixel && e->dstram[0x1d2] > pixel) break;
            unsigned next = (r7 + 1u) & 65535u;
            bool wrap = r13 <= next;
            unsigned cost = (r11 > pixel ? 31 : 38) + (wrap ? 3 : 0);
            if (left < (int)cost) {{
                if (r11 <= pixel && left == 9) break;
                uint64_t splits = r11 > pixel ?
                    {split_mask((0x39f8,0x3a08),(0x3a74,0x3a96),(0x3a9c,0x3aa8))} :
                    {split_mask((0x39f8,0x3a16),(0x3a74,0x3a96),(0x3a9c,0x3aa8))};
                if (!COLOR_FITS(cost, splits)) break;
            }}
            left -= cost;
            uint8_t high = e->a0ram[0xbf4u + pixel];
            if (rgb565) {{ e->lcd.pix_buf[0] = high; e->lcd.pix_n = 1; }}
            else lcd_data(e, high);
            lcd_data(e, e->a0ram[0xaf4u + pixel]);
            e->lcd_writes += 2u;
            if (wrap) {{ next = 0; r3 = (r3 + 1u) & 255u; }}
            r7 = next; r6 = pixel; r5 = 0xaf4u; r4 = ++index;
            tp_ram_store(cursor, 4, index);
            (void)tp_sub_live(index, r12, &flags, 15u);
            if (index >= r12) {{ {go(0x3aa8)} }}
        }}
    """, "sp >= 0x4000u && sp <= A0RAM_MAX - 16u && r8 == e->dev.lcd_data_addr && !NEEDS_POLL()")
    # Keep the common row writer contiguous. Discard the paged ROM hint
    # whenever control returns to arbitrary translated code. No guest flash
    # writes, storage accesses outside the renderer or IRQ entries can occur
    # inside these straight-line paths.
    hot.insert(0, row_loop(split_mask, normal_jump))
    paths[0x396a] = paths[0x396a].replace("goto color_396a;", "goto color_row;")
    return paths, hot


def row_loop(mask, go):
    """Draw consecutive ordinary ROM sprites with live values held locally.

    Exit at an original instruction boundary for every interrupt, uncommon
    sprite mode, page crossing or end-of-budget. Stack stores remain visible
    even if the lookup completes and restores all four saved registers.
    """
    return f"""
color_row:
    if (sp >= 0x401cu && sp <= A0RAM_MAX - 16u && r0 <= r2 && r2 < 255u &&
        !(((uintptr_t)e->a0ram | sp) & 3u) &&
        e->a0ram[0x66c] && e->a0ram[0x66c] <= 48 && !e->flash_busy && !e->flash_autoselect) {{
        uint8_t *ram = __builtin_assume_aligned(e->a0ram, 4);
        uint8_t *frame = __builtin_assume_aligned(ram + sp - 24u, 4);
        const uint32_t x_end = r2;
        uint32_t slot = tp_ram_load(frame + 36, 4);
        const uint32_t y = tp_sign(r3 & 65535u, 16);
        const uint8_t *page = NULL;
        uint32_t page_base = UINT32_MAX;
        /* y is constant across the scanline. Consecutive empty entries and
         * vertical rejects are identical for all x. Pack each run's total
         * cycles and last nonempty layer. If a tick intervenes, follow the
         * original per-sprite path with its exact instruction boundaries. */
        uint32_t skip[48];
        unsigned layers = e->a0ram[0x66c];
        unsigned span = 0;
        for (unsigned k = 0; k < layers; k++) {{
            const uint8_t *s = ram + 0x36cu + k * 16u;
            if (!tp_ram_load(s, 4)) span += (1u << 16) + 14u;
            else {{
                uint32_t dy = tp_sign((y - tp_ram_load(s + 6, 2)) & 65535u, 16);
                if (dy < s[9]) span = 0;
                else {{
                    if (!(span & 0xff000000u)) span |= (k + 1u) << 24;
                    span += (1u << 16) + ((int32_t)dy < 0 ? 22u : 27u);
                }}
            }}
            skip[k] = span;
        }}
        while (slot < 0x3000u - 0xcf4u) {{
            if (!COLOR_FITS(24, {mask((0x396a,0x3980),(0x389e,0x38b8))})) break;
            left -= 24;
            const uint32_t x = r0;
            tp_color_store_word(frame + 36, slot + 1u);
            tp_color_store_word(frame + 20, 0x3980u);
            tp_color_store_word(frame + 16, r3); tp_color_store_word(frame + 12, x_end);
            tp_color_store_word(frame + 8, 0xcf4u + slot);
            tp_color_store_word(frame + 4, x); tp_color_store_word(frame, x);
            r5 = 0xcf4u; r6 = x; r7 = r3;
            unsigned i = layers - 1u;
            for (;;) {{
                unsigned run = skip[i];
                if (run && left >= (int)(run & 65535u)) {{
                    left -= run & 65535u;
                    unsigned last = run >> 24;
                    if (last) {{
                        const uint8_t *s = ram + 0x36cu + (last - 1u) * 16u;
                        r8 = tp_sign((y - tp_ram_load(s + 6, 2)) & 65535u, 16);
                    }}
                    i -= (run >> 16) & 255u;
                    r0 = 0x36cu + (i + 1u) * 16u;
                    r2 = tp_ram_load(ram + r0, 4);
                    r5 = r2 ? y - tp_ram_load(ram + r0 + 6, 2) : 0x36cu;
                    if (i == UINT32_MAX) {{ r4 = 0; break; }}
                    continue;
                }}
                const uint32_t addr = 0x36cu + i * 16u;
                const uint8_t *sprite = ram + addr;
                const uint32_t obj = tp_ram_load(sprite, 4);
                unsigned cost = 14;
                uint32_t delta = 0x36cu, dx = r7, dy = r8;
                bool hit = false;
                if (obj) {{
                    delta = y - tp_ram_load(sprite + 6, 2);
                    dy = tp_sign(delta & 65535u, 16);
                    cost = (int32_t)dy < 0 ? 22 : 27;
                    if (dy < sprite[9]) {{
                        delta = x - tp_ram_load(sprite + 4, 2);
                        dx = tp_sign(delta & 65535u, 16);
                        hit = dx < sprite[8];
                        cost = (int32_t)dx < 0 ? 35 : 40;
                    }}
                }}
                if (!hit) {{
                    if (left < (int)cost) {{
                        uint64_t splits = cost == 14 ? {mask((0x38b8,0x38ca),(0x3934,0x393e))} :
                            cost == 22 ? {mask((0x38b8,0x38da),(0x3934,0x393e))} :
                            cost == 27 ? {mask((0x38b8,0x38e4),(0x3934,0x393e))} :
                            cost == 35 ? {mask((0x38b8,0x38f4),(0x3934,0x393e))} :
                            {mask((0x38b8,0x38fe),(0x3934,0x393e))};
                        if (!COLOR_FITS(cost, splits)) goto row_scan_exit;
                    }}
                    left -= cost; r0 = addr; r2 = obj;
                    r5 = delta; r7 = dx; r8 = dy;
                }} else {{
                    unsigned attr = sprite[12];
                    if ((attr & 0x70u) || obj - 0xc00000u >= 0x400000u) goto row_scan_exit;
                    if ((obj & 0xffff0000u) != page_base) {{
                        page_base = obj & 0xffff0000u;
                        unsigned block = (page_base - 0xc00000u) >> 16;
                        page = e->rom_blk[block];
                        if (!page) {{
                            if (!e->rom_page || e->rom_src[block] || (block << 16) == e->par_base ||
                                ((e->ovl_blk[block >> 5] | e->pg_blk[block >> 5]) >> (block & 31) & 1u))
                                goto row_scan_exit;
                            page = e->rom_page(e->rom_page_context, block << 16);
                            if (!page || e->stopped) goto row_scan_exit;
                        }}
                    }}
                    unsigned packed = !(attr & 128u);
                    unsigned high = packed && (dx & 1u);
                    unsigned row = dy * (page[obj & 65535u] >> packed);
                    unsigned offset = (obj & 65535u) + 6 + tp_ram_load(sprite + 14, 2) + (dx >> packed) + row;
                    if (offset >= 65536u || !COLOR_FITS(39, {mask((0x38b8,0x3906))})) goto row_scan_exit;
                    left -= 39;
                    tp_color_store_word(frame - 4, 0x3906u);
                    uint32_t v = page[offset];
                    if (packed) v = high ? v >> 4 : v & 15u;
                    unsigned read_cost = !packed ? 31 : high ? 38 : 37;
                    unsigned tail = v ? 15 : 16;
                    if (left < (int)(read_cost + tail)) {{
                        uint64_t splits = !packed ? {mask((0x380a,0x381c),(0x3826,0x3830),(0x383a,0x385a),(0x389c,0x389e))} :
                            high ? {mask((0x380a,0x381c),(0x3826,0x3830),(0x383a,0x3842),(0x385a,0x3880),(0x389c,0x389e))} :
                            {mask((0x380a,0x381c),(0x3826,0x3830),(0x383a,0x3842),(0x385a,0x3862),(0x3880,0x389e))};
                        splits |= (v ? {mask((0x3906,0x3916),(0x3924,0x3932))} :
                                   {mask((0x3906,0x3916),(0x3924,0x3928),(0x3932,0x393e))}) << read_cost;
                        if (!COLOR_FITS(read_cost + tail, splits)) {{
                            sp -= 28; r0 = r6 = addr; r1 = r4 = i; r2 = obj; r3 = y;
                            r5 = delta; r7 = dx; r8 = dy;
                            (void)tp_sub_live(sprite[8], dx, &flags, 15u);
                            goto color_380a;
                        }}
                    }}
                    left -= read_cost + tail;
                    r7 = dx >> packed; r8 = dy; alr = row; ahr = 0; r5 = obj + 2;
                    r0 = addr; r2 = obj; r6 = v;
                    if (v) {{
                        r6 += sprite[11];
                        r4 = r6 & 255u;
                        break;
                    }}
                }}
                if (i-- == 0) {{ r4 = 0; break; }}
                continue;
row_scan_exit:
                sp -= 24; r1 = r4 = i; r3 = y;
                (void)tp_sub_live(i, 0, &flags, 15u);
                goto color_38b8;
            }}
            if (!COLOR_FITS(10, {mask((0x3940,0x3946),(0x3980,0x398e))})) {{
                sp -= 24; r3 = y;
                if (i == UINT32_MAX) {{ r1 = i; (void)tp_sub_live(i, 0, &flags, 15u); }}
                else {{ r1 = i; flags = 0; }}
                goto color_3940;
            }}
            left -= 10;
            r1 = 0xcf4u + slot++;
            ram[r1] = (uint8_t)r4;
            r0 = x + 1u; r2 = x_end;
            r4 = r3;
            (void)tp_sub_live(r0, r2, &flags, 15u);
            if (r0 > r2) {{ {go(0x398e)} }}
        }}
    }}
    goto color_396a;
"""
