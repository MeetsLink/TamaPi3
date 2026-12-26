"""Recover original menu tables from the instructions which index and call them."""
from struct import iter_unpack, pack, unpack_from

from .isa import DecodeError, decode


def words(*values):
    return pack(f"<{len(values)}H", *values)


def literal_address(hi, mid, op, register):
    if hi >> 13 == mid >> 13 == 6 and (op & 0xfc0f) == (0x6c00 | register):
        return ((hi & 0x1fff) << 19) | ((mid & 0x1fff) << 6) | ((op >> 4) & 63)
    return None


def table_loads(image, base, register, after, before=b"", *, gap=0):
    """Find aligned two-EXT ld.w immediates between matching instructions."""
    if base != 0x02000000:
        return
    cursor = 0
    while (tail := image.find(after, cursor)) >= 0:
        cursor = tail + 1
        pc = tail - 6 - gap
        if pc < len(before) or pc & 1 or image[pc - len(before):pc] != before:
            continue
        hi, mid, op = unpack_from("<3H", image, pc)
        addr = literal_address(hi, mid, op, register)
        if addr is not None and addr % 4 == 0 and base <= addr <= base + len(image) - 4:
            yield addr, pc


def valid_rows(image, base, addr, count, columns):
    """Validate the entire extent before admitting any callback from a table."""
    offset = addr - base
    size = count * columns * 4
    if not 0 < count <= 256 or offset < 0 or offset + size > len(image):
        return []
    rows = list(iter_unpack(f"<{columns}I", image[offset:offset + size]))
    for label, *callbacks in rows:
        if label and not base <= label < base + len(image):
            return []
        if any(pc and (pc & 1 or not base <= pc <= base + len(image) - 2) for pc in callbacks):
            return []
    return rows


def initialized_callback_tables(image, base, instructions):
    """Follow ROM-initialized DSTRAM pointers selected by literal branch slots."""
    # The startup routine sets r8=source, r6=destination, r4=end and copies
    # exactly end-destination bytes. Require the compare, both branches and
    # post-increment stores so adjacent ROM data cannot extend the copy.
    loop = words(0x2e47, 0x2667, 0x6c05, 0x2a75, 0x1206, 0x2584, 0x3564,
                 0x6015, 0x2a75, 0x14fc, 0x0640)
    copies = []
    for source, pc in table_loads(image, base, 8, loop, gap=12):
        immediates = unpack_from("<9H", image, pc)
        if (base + pc, immediates[:3]) not in instructions:
            continue
        start = literal_address(*immediates[3:6], 6)
        end = literal_address(*immediates[6:9], 4)
        if (start is not None and end is not None and 0x84000 <= start < end <= 0x85000
                and source + end - start <= base + len(image)):
            copies.append((start, end, source))
    if not copies:
        return []

    # A taken delayed branch sets r5 to the slot number, then enters
    # r4=r5; r4<<=2; r5=table; r4+=r5; r4=[r4]; call r4.
    # Recover only demonstrated indices. Later writes to the RAM pointers
    # still take effect because generated code performs the original load.
    sites = {}
    suffix = words(0x2254, 0x3044, 0x0604)
    for item in instructions.values():
        if item.words != (0x2e54,) or not base <= item.pc <= base + len(image) - 16:
            continue
        pc = item.pc - base
        shift, hi, mid, op = unpack_from("<4H", image, pc + 2)
        address = literal_address(hi, mid, op, 5)
        if (address is not None and address % 4 == 0 and shift == 0x8c24
                and image[pc+10:pc+16] == suffix):
            sites[item.pc] = address
    rows = {}
    for item in instructions.values():
        if not item.delayed or item.flow not in ("branch", "jump") or item.target not in sites:
            continue
        pos = item.next_pc - base
        if not 0 <= pos <= len(image) - 2:
            continue
        slot, = unpack_from("<H", image, pos)
        if (slot & 0xfc0f) != 0x6c05:
            continue
        index = (slot >> 4) & 63
        table = sites[item.target]
        for start, end, source in copies:
            if start <= table and table + 4 * (index + 1) <= end:
                origin = source + table - start
                target, = unpack_from("<I", image, origin - base + index * 4)
                if base <= target <= base + len(image) - 2 and not target & 1:
                    rows.setdefault((item.target + 14, table, origin), {})[index] = target
    return [{"jump_pc": jump, "address": addr, "rom_address": origin,
             "indices": sorted(values), "targets": [values[i] for i in sorted(values)]}
            for (jump, addr, origin), values in sorted(rows.items())]


def idl_menu_rows(image, base):
    # The 16-byte top-level menu has separate call sites for offsets 4, 8 and 12.
    first = words(0x2264, 0xc004, 0x3044, 0x6804, 0x1806, 0x0604)
    second = words(0x2251, 0xc008, 0x3014, 0x6804, 0x1913, 0x2e07, 0x0604)
    third = words(0xc00c, 0x3014, 0x6804, 0x1904, 0x6ca6, 0x0604)
    primary = {a for a, _ in table_loads(image, base, 6, first, words(0x8c44))}
    secondary = {a for a, pc in table_loads(image, base, 5, second, words(0x8c44, 0x2e41))
                 if image[pc+26:pc+38] == third}
    labels = words(0x2e34, 0x8c24, 0x2214, 0x8c44, 0x2254, 0x3044)
    for addr, pc in table_loads(image, base, 5, labels):
        if addr not in primary or addr not in secondary:
            continue
        # The preceding selector increments r0, compares with the last index,
        # and wraps to zero. Read the bound encoded in that comparison.
        start = image.rfind(words(0x0200, 0x2e60, 0x6010), max(0, pc-384), pc)
        if start < 0 or start & 1 or image[start+8:start+12] != words(0x0e02, 0x6c00):
            continue
        cmp, = unpack_from("<H", image, start+6)
        if cmp & 0xfe0f == 0x6800:
            rows = valid_rows(image, base, addr, 1 + ((cmp >> 4) & 31), 4)
            if rows:
                return [tuple(row[1:]) for row in rows]
    return []


def top_level_menu_rows(image, base):
    rows = idl_menu_rows(image, base)
    if rows:
        return rows

    # The 4U family uses [label, enabled, enter, action, finish] records.
    # Each reader forms 20*i as ((i << 2) + i) << 2. Match the nullable
    # register calls independently so the label column never becomes code.
    enabled = {base + pc - 8: addr for addr, pc in table_loads(
        image, base, 5, words(0x2254, 0xc004, 0x3045, 0x6805, 0x1903, 0x6ff4, 0x0605, 0x0640),
        words(0x2e64, 0x8c24, 0x2264, 0x8c24))}
    if not enabled:
        return []
    stride = words(0x2e04, 0x8c24, 0x2204, 0x8c24)
    enter = {addr for addr, _ in table_loads(
        image, base, 5, words(0x2254, 0xc008, 0x3044, 0x6804, 0x1805, 0x0604), stride)}
    actions = {addr for addr, pc in table_loads(
        image, base, 5, words(0x2250, 0xc00c, 0x3004, 0x6804, 0x1812, 0x0604),
        stride + words(0x2e40))
        if image[pc+24:pc+34] == words(0xc010, 0x3004, 0x6804, 0x1802, 0x0604)}
    # A sibling loop starts at index zero, passes it to enabled() in the
    # call's delay slot, and loops through the immediate upper bound.
    head = words(0x0201, 0x6c01, 0x2e10)
    cursor = 0
    while (pc := image.find(head, cursor)) >= 0:
        cursor = pc + 1
        if pc & 1 or pc + 22 > len(image):
            continue
        call, slot, compare_result, branch, inc_matches, inc_index, bound, back = unpack_from("<8H", image, pc+6)
        if (call >> 8 != 0x1d or slot != 0x2e06 or compare_result & 0xfe0f != 0x6804
                or (branch, inc_matches, inc_index) != (0x1002, 0x6011, 0x6010)
                or bound & 0xfe0f != 0x6800 or back != 0x0ff9):
            continue
        table = enabled.get(decode(base + pc + 6, (call,)).target)
        if table in enter and table in actions:
            rows = valid_rows(image, base, table, 1 + ((bound >> 4) & 31), 5)
            if rows:
                return [tuple(row[1:]) for row in rows]
    return []


def t4u_submenu_tables(image, base):
    # r6 and r7 hold the table and row count. The menu saves them at
    # sp+8/sp+12, selects a 20-byte row and calls its four nullable fields.
    prologue = words(0x0203, 0x8405, 0x5c26, 0x5c37, 0x6c00)
    select = words(0x5026, 0x5038)
    walk = words(0x0202, 0x2e62, 0x2e70, 0x2e81, 0x6010, 0x2a10, 0x0d03, 0x2e26, 0x6c00)
    enabled = words(0x2e74, 0x8c24, 0x2274, 0x8c24, 0x2264, 0xc004, 0x3045, 0x6805,
                    0x1903, 0x6ff4, 0x0605, 0x0640)
    enter = words(0x8c24, 0x2204, 0x8c24, 0x5026, 0x2264, 0xc008, 0x3044, 0x6804, 0x1806, 0x0604)
    action = words(0x2e04, 0x8c24, 0x2204, 0x8c24, 0x2e41, 0x5025, 0x2251, 0xc00c, 0x3014,
                   0x6804, 0x1811, 0x0604, 0xa544, 0x6804, 0x180d, 0xc010, 0x3014, 0x6804,
                   0x1904, 0x6ca6, 0x0604)
    handlers = set()
    cursor = 0
    while (start := image.find(prologue, cursor)) >= 0:
        cursor = start + 1
        if start & 1:
            continue
        p = image.find(enter, start, start + 384)
        if p < 0 or p & 1 or image[p+28:p+28+len(action)] != action:
            continue
        # Follow the row-selection call and then its bounded loop's call to
        # the reader of field +4. The other three are in the handler itself.
        for pos in range(start, p-9, 2):
            if image[pos:pos+4] != select or image[pos+8:pos+10] != words(0x2e07):
                continue
            prefix, op = unpack_from("<HH", image, pos+4)
            if prefix >> 13 != 6 or op >> 8 != 0x1d:
                continue
            loop = decode(base+pos+4, (prefix, op)).target - base
            if loop < 0 or image[loop:loop+len(walk)] != walk or loop+26 > len(image):
                continue
            call, = unpack_from("<H", image, loop+18)
            if call >> 8 != 0x1d or image[loop+20:loop+26] != words(0x2e07, 0x6804, 0x0df8):
                continue
            reader = decode(base+loop+18, (call,)).target - base
            if reader >= 0 and image[reader:reader+len(enabled)] == enabled:
                handlers.add(base + start)
                break
    tables = {}
    if handlers:
        # A two-word delayed call follows the literal table load. Its slot
        # sets r7 to the immediate count, independent of table contents.
        for table, pc in table_loads(image, base, 6, b"\x1d", gap=3):
            if pc + 12 > len(image):
                continue
            prefix, op, slot = unpack_from("<3H", image, pc+6)
            if prefix >> 13 != 6 or slot & 0xfc0f != 0x6c07:
                continue
            if decode(base+pc+6, (prefix, op)).target in handlers:
                rows = valid_rows(image, base, table, (slot >> 4) & 63, 5)
                if rows:
                    tables[table] = [target for _, *callbacks in rows for target in callbacks if target]
    return tables


def t4u_arcade_tables(image, base, arcade_calls=None):
    # The built-in arcade renders labels at [table+8*r1]. Its inner loop
    # increments r1 and compares it with the last built-in row index.
    counts = {}
    label = words(0x2254, 0x3044, 0x5c04, 0x5c13, 0x6c84, 0x5c24)
    for table, pc in table_loads(image, base, 5, label, words(0x2e14, 0x8c34)):
        for end in range(pc + 6 + len(label), min(len(image) - 5, pc + 256), 2):
            inc, bound, back = unpack_from("<3H", image, end)
            if inc != 0x6011 or bound & 0xfe0f != 0x6801 or back >> 8 != 0x0f:
                continue
            start = decode(base + end + 4, (back,)).target - base
            if 0 <= start < pc and image[start:start+8] == words(0x5045, 0x2454, 0x6804, 0x1904):
                counts[table] = 1 + ((bound >> 4) & 31)
                break

    # Load the selected byte from [r1]. The non-null path calls a helper,
    # then repeats the same index and field read before calling r4.
    tables = {}
    access = words(0x2414, 0x8c34, 0x2224, 0xc004, 0x3044)
    for table, pc in table_loads(image, base, 2, access + words(0x6804), gap=6):
        if table not in counts or pc + 46 > len(image):
            continue
        hi, mid, op = unpack_from("<3H", image, pc + 6)
        guard, setup, prefix, call = unpack_from("<4H", image, pc + 24)
        if (hi >> 13, mid >> 13, op & 0xfc0f) != (6, 6, 0x6c01) or guard >> 8 != 0x18:
            continue
        if setup != 0x6c03 or prefix >> 13 != 6:
            continue
        reload = pc + 32
        if call >> 13 == 6:
            call, = unpack_from("<H", image, reload)
            reload += 2
        if call >> 8 != 0x1c or image[reload:reload+12] != access + words(0x0604):
            continue
        exit_pc = decode(base + pc + 24, (guard,)).target
        if not base + reload + 12 <= exit_pc < base + len(image):
            continue
        rows = valid_rows(image, base, table, counts[table], 2)
        if rows:
            tables[table] = [action for _, action in rows if action]
            if arcade_calls is not None:
                arcade_calls.append({"address": table, "entries": len(rows), "guard_load_pc": base + pc + 18,
                                     "load_pc": base + reload + 6, "jump_pc": base + reload + 10,
                                     "null_exit": exit_pc})
    return tables


def idl_choice_tables(image, base, *, arcade_calls=None):
    tables = {}
    # 12-byte choices. Match the two independent callback columns and the loop
    # that walks the label column; its compare supplies the final row index.
    field4 = {a for a, _ in table_loads(image, base, 5, words(0x2254, 0xc004, 0x3044, 0x0604),
                                        words(0x2e24, 0x8c14, 0x2224, 0x8c24))}
    stride = words(0x2e14, 0x8c14, 0x2214, 0x8c24)
    field8 = {a for a, pc in table_loads(image, base, 5, words(0x2254, 0xc008, 0x3044, 0x6804), stride)
              if image[pc+16:pc+20] == words(0x2e18, 0x0604)}
    for addr, pc in table_loads(image, base, 5, words(0x2254, 0x3044, 0x5c04, 0x5c10), stride):
        if addr not in field4 or addr not in field8 or image[pc+24:pc+26] != words(0x6011) or pc + 30 > len(image):
            continue
        compare, branch = unpack_from("<HH", image, pc+26)
        if compare & 0xfe0f == 0x6801 and branch >> 8 == 0x0f and branch & 0x80:
            rows = valid_rows(image, base, addr, 1 + ((compare >> 4) & 31), 3)
            if rows:
                tables[addr] = [pc for _, *callbacks in rows for pc in callbacks if pc]

    # The arcade reads a label from [base+8*i] until zero. Its selection path
    # uses the same base, checks [base+8*i+4], reloads it and calls it via r4.
    labels = {a for a, pc in table_loads(image, base, 5, words(0x2254, 0x3040, 0x6800), words(0x2e14, 0x8c34))
              if image[pc+13:pc+14] == b"\x19"}
    access = words(0x2404, 0x8c34, 0x2214, 0xc004, 0x3044)
    for addr, pc in table_loads(image, base, 1, access + words(0x6804), gap=6):
        hi, mid, op = unpack_from("<3H", image, pc+6)
        if addr not in labels or (hi >> 13, mid >> 13, op & 0xfc0f) != (6, 6, 0x6c00):
            continue
        if image[pc+25:pc+26] != b"\x18" or image[pc+32:pc+44] != access + words(0x0604):
            continue
        guard, = unpack_from("<H", image, pc+24)
        exit_pc = decode(base + pc + 24, (guard,)).target
        if not base + pc + 44 <= exit_pc < base + len(image):
            continue
        offset = addr - base
        for count in range(min(257, (len(image) - offset) // 8)):
            if unpack_from("<I", image, offset + count * 8)[0] == 0:
                rows = valid_rows(image, base, addr, count, 2)
                if rows:
                    tables[addr] = [action for _, action in rows if action]
                    if arcade_calls is not None:
                        arcade_calls.append({"address": addr, "entries": count, "guard_load_pc": base + pc + 18,
                                            "load_pc": base + pc + 38, "jump_pc": base + pc + 42, "null_exit": exit_pc})
                break
    tables.update(t4u_arcade_tables(image, base, arcade_calls))
    return tables


def idl_selector_callbacks(image, base):
    tables = {}
    # Some callers select one of two descriptors in r6. The taken branch
    # skips exactly the second six-byte load and joins at "r7 = sp".
    alternatives = {pc + 10: addr for addr, pc in
                    table_loads(image, base, 6, words(0x6810, 0x1804))}
    # r6 receives the descriptor either directly or from r1 in the call's
    # delay slot. Verify the callee actually checks the count and calls [r1+4].
    for register in (6, 1):
        for addr, pc in table_loads(image, base, register, words(0xa417)):
            if pc + 14 > len(image):
                continue
            prefix, op, slot = unpack_from("<3H", image, pc+8)
            if prefix >> 13 != 6 or op & 0xfe00 != 0x1c00:
                continue
            try:
                call = decode(base + pc + 8, (prefix, op))
            except DecodeError:
                continue
            if call.flow != "call" or call.delayed != (register == 1) or (call.delayed and slot != 0x2e16):
                continue
            handler = call.target - base
            if handler < 0 or handler + 10 > len(image):
                continue
            if image[handler:handler+4] == words(0x0203, 0x2e61):
                load = 0x3014  # descriptor in r1
            elif (image[handler:handler+2] == words(0x6c09)
                  and image[handler+6:handler+10] == words(0x6ca8, 0x0640)):
                # The 4U wrapper sets two arguments and calls the shared
                # selector. Its delay slot keeps the descriptor in r6.
                prefix, op = unpack_from("<HH", image, handler + 2)
                if prefix >> 13 != 6 or op >> 8 != 0x1d:
                    continue
                target = decode(base + handler + 2, (prefix, op))
                handler = target.target - base
                if handler < 0 or image[handler:handler+8] != words(0x0203, 0x8401, 0x2e62, 0x2e70):
                    continue
                load = 0x3024  # descriptor in r2
            else:
                continue
            signature = words(0x3005, load, 0x2a45, 0x0b14, 0x2e56, 0xc004, load, 0x0704, 0x6016)
            match = image.find(signature, handler, handler + 160)
            if match < 0 or match & 1:
                continue
            addresses = [addr]
            if register == 6 and pc in alternatives:
                addresses.append(alternatives[pc])
            for descriptor in addresses:
                if descriptor - base + 8 > len(image):
                    continue
                count, header = unpack_from("<II", image, descriptor - base)
                rows = valid_rows(image, base, descriptor + 8, count, 2)
                if rows and header % 2 == 0 and base <= header <= base + len(image) - 2:
                    tables[descriptor] = [header, *(action for _, action in rows if action)]
    return tables
