"""Emit native C with original-PC mappings and observable-state checkpoints."""
from collections import defaultdict
from hashlib import sha256
import re
from .isa import CONDITIONS, DecodeError, constant, decode
from .plus_color import card_wait, drawing_paths
from .menu import (
    idl_choice_tables, idl_selector_callbacks, initialized_callback_tables, t4u_submenu_tables, top_level_menu_rows,
)
from .profiles import (PLUS_COLOR_BASE, PRINCESS_SPACY, confirmed_menu_callbacks, idl_link_callbacks,
                       plus_color_code, princess_timer_overlays, vector_offset)
from .scan import LOAD as SCAN_LOAD, SIGNED_LOAD, find_field_tests, find_palette_loops, find_ram_scans, input_wait, sprite_rectangle
from .color_models import combine_cold_pages, drawing_library, pixel_pages, pixel_reader, pixel_routine, scan_tick
from .color_models import PRINCESS_SPANS, princess_blit, sprite_entries, sprite_entry


REGISTERS = [f"r{i}" for i in range(16)] + ["sp", "alr", "ahr", "ttbr", "idir", "dbbr", "pc", "flags", "psr_control"]
LOCAL_STATE = {"pc", "flags", "psr_control"}


def pointer_table(image, base, instruction, code_banks):
    """Recover dense code-pointer tables actually referenced by original code."""
    if instruction.name != "ld.w":
        return None
    match = re.fullmatch(r"r\d+ = UINT32_C\(0x([0-9a-f]{8})\);", instruction.code)
    if not match:
        return None
    table = int(match[1], 16)
    offset = table - base
    if table & 3 or not 0 <= offset < len(image) - 7:
        return None
    targets = []
    for position in range(offset, min(offset + 4096 * 4, len(image) - 3), 4):
        target = int.from_bytes(image[position:position + 4], "little")
        if target & 1 or not base <= target < base + len(image) or target >> 20 not in code_banks:
            break
        try:
            decode(target, read_words(image, base, target))
        except DecodeError:
            break
        targets.append(target)
    if len(targets) < 2 or len(set(targets)) < 2:
        return None
    return table, targets


def read_words(image, base, pc):
    words = []
    for offset in range(0, 6, 2):
        pos = pc - base + offset
        if pos < 0 or pos + 2 > len(image):
            raise DecodeError(f"{pc:08x} instruction outside image")
        word = int.from_bytes(image[pos:pos + 2], "little")
        words.append(word)
        if word >> 13 != 6:
            return tuple(words)
    raise DecodeError(f"{pc:08x} excessive ext prefixes")


def literal_register_transfer(image, base, load):
    """Follow a literal code pointer across straight-line argument setup."""
    if load.name != "ld.w" or not base <= load.pc < base + len(image):
        return None
    match = re.fullmatch(r"(r\d+) = UINT32_C\(0x([0-9a-f]{8})\);", load.code)
    if not match:
        return None
    register, value = match.groups()
    target = int(value, 16)
    if target & 1 or not base <= target < base + len(image):
        return None
    try:
        if read_words(image, base, load.pc) != load.words:
            return None
        jump = decode(load.next_pc, read_words(image, base, load.next_pc))
        while jump.flow == "next":
            # In addition to immediates, the compiler sets up r6..r9 with
            # register arguments and pointers to locals before calling.
            arg = re.fullmatch(r"(r\d+) = UINT32_C\(0x[0-9a-f]{8}\);", jump.code)
            if not arg:
                arg = re.fullmatch(r"(r[6-9]) = (?:sp|r\d+|tp_add\(\1, UINT32_C\(0x[0-9a-f]{8}\), &psr\));",
                                   jump.code)
            if not arg or arg[1] == register:
                return None
            jump = decode(jump.next_pc, read_words(image, base, jump.next_pc))
        if jump.flow not in ("call", "jump") or jump.target != register:
            return None
        decode(target, read_words(image, base, target))
    except DecodeError:
        return None
    return {"load_pc": load.pc, "jump_pc": jump.pc, "target": target}


def is_scaled_index(suffix, scaled_register, bounded_register):
    """Follow the table index back through register copies and one shift by two."""
    register = scaled_register
    scaled = False
    for item in reversed(suffix):
        if not re.search(r"\b" + register + r"\s*(?:[+\-*/&|^<>]*=|\+\+|--)", item.code):
            continue
        shift = f"{register} = tp_nz({register} << ((2u) & 31u), &psr);"
        if not scaled and item.code == shift:
            scaled = True
            continue
        copy = re.fullmatch(register + r" = (r\d+);", item.code)
        if not copy:
            return False
        register = copy[1]
    return scaled and register == bounded_register


def indexed_table_read(image, base, instruction, code=None):
    code_image, code_base = code if code is not None else (image, base)
    load = re.fullmatch(r"(r\d+) = UINT32_C\(0x([0-9a-f]{8})\);", instruction.code)
    if not load or instruction.name != "ld.w" or not code_base <= instruction.pc < code_base + len(code_image):
        return None
    table_register, encoded_table = load.groups()
    table = int(encoded_table, 16)
    if table & 3 or not base <= table < base + len(image) - 3:
        return None
    try:
        add = decode(instruction.next_pc, read_words(code_image, code_base, instruction.next_pc))
        match = re.fullmatch(r"(r\d+) = tp_add\((r\d+), (r\d+), &psr\);", add.code)
        if not match:
            return None
        address_register, a, b = match.groups()
        if a == table_register and b != table_register:
            index_register = b
        elif b == table_register and a != table_register:
            index_register = a
        else:
            return None
        word = decode(add.next_pc, read_words(code_image, code_base, add.next_pc))
        match = re.fullmatch(r"address = " + address_register + r" \+ UINT32_C\(0x([0-9a-f]{8})\); (r\d+) = RD32\(address\);", word.code)
        if not match:
            return None
        return table, index_register, word, int(match[1], 16), match[2]
    except DecodeError:
        return None


def bounded_dispatch_table(image, base, instruction, predecessors, *, ram_code=None):
    """Recognize bounded word-table transfers, including null-checked callbacks."""
    indexed = indexed_table_read(image, base, instruction, ram_code)
    if not indexed:
        return None
    table, index_register, word, field, target_register = indexed
    if field:
        return None
    try:
        code_image, code_base = ram_code if ram_code is not None else (image, base)
        jump = decode(word.next_pc, read_words(code_image, code_base, word.next_pc))
        nullable = jump.code == f"(void)tp_sub({target_register}, UINT32_C(0x00000000), &psr);"
        if nullable:
            null_guard = decode(jump.next_pc, read_words(code_image, code_base, jump.next_pc))
            if null_guard.flow != "branch" or null_guard.condition != CONDITIONS[12] or null_guard.delayed:
                return None
            jump = decode(null_guard.next_pc, read_words(code_image, code_base, null_guard.next_pc))
            if jump.flow != "call" or jump.delayed or null_guard.target < jump.next_pc:
                return None
        if jump.flow not in ("jump", "call") or jump.target != target_register:
            return None
    except DecodeError:
        return None
    before = []
    pc = instruction.pc
    for _ in range(12):
        choices = predecessors.get(pc, ())
        if len(choices) != 1:
            break
        previous = choices[0]
        before.append(previous)
        pc = previous.pc
        if previous.flow in ("jump", "call", "return", "computed", "stop"):
            break
    before.reverse()
    for position, compare in enumerate(before[:-1]):
        bound = re.fullmatch(r"\(void\)tp_sub\((r\d+), UINT32_C\(0x([0-9a-f]{8})\), &psr\);", compare.code)
        if not bound:
            continue
        guard = before[position + 1]
        if guard.flow != "branch" or guard.condition != "((psr & 10u) == 0)":
            continue
        if (ram_code is not None or nullable) and not (isinstance(guard.target, int) and guard.target >= jump.next_pc):
            continue
        suffix = before[position + 2:]
        if any(item.flow != "next" for item in suffix):
            continue
        if not is_scaled_index(suffix, index_register, bound[1]):
            continue
        count = int(bound[2], 16) + 1
        offset = table - base
        if count > 4096 or offset + count * 4 > len(image):
            continue
        targets = [int.from_bytes(image[offset + index * 4:offset + index * 4 + 4], "little") for index in range(count)]
        if nullable:
            targets = [target for target in targets if target]
        # The extra 12 bytes in a captured page only complete trailing instructions.
        ram_limit = code_base + min(1024, len(code_image)) if ram_code is not None else code_base
        if any(target & 1 or not (base <= target < base + len(image) or code_base <= target < ram_limit)
               for target in targets):
            continue
        return {"address": table, "targets": targets, "entries": count,
                "index_register": index_register, "compare_pc": compare.pc,
                "guard_pc": guard.pc, "load_pc": instruction.pc, "jump_pc": jump.pc}
    return None


def record_callback_tables(image, base, instructions, predecessors):
    """Pair a counted menu's resource column with its nullable callback column."""
    back_edges = defaultdict(list)
    for item in instructions:
        if item.flow == "branch" and item.delayed and item.condition in (CONDITIONS[7], CONDITIONS[11]):
            back_edges[item.target].append(item)

    row_counts = defaultdict(set)
    calls = []
    for load in instructions:
        if load.name != "ld.w":
            continue
        indexed = indexed_table_read(image, base, load)
        previous = predecessors.get(load.pc, ())
        if not indexed or len(previous) != 1:
            continue
        table, index, word, field, target = indexed
        shift = previous[0]
        scale = re.fullmatch(fr"{index} = tp_nz\({index} << \(\(([3-6])u\) & 31u\), &psr\);", shift.code)
        if not scale:
            continue
        stride = 1 << int(scale[1])
        if field == 0:
            for branch in back_edges[shift.pc]:
                if not word.next_pc <= branch.pc <= word.pc + 256:
                    continue
                compare = predecessors.get(branch.pc, ())
                if len(compare) != 1:
                    continue
                bound = re.fullmatch(r"\(void\)tp_sub\((r\d+), UINT32_C\(0x([0-9a-f]{8})\), &psr\);", compare[0].code)
                increment = predecessors.get(compare[0].pc, ())
                if not bound or len(increment) != 1:
                    continue
                counter = bound[1]
                count = int(bound[2], 16) + 1
                if not 2 <= count <= 256 or counter == index or increment[0].code != (
                        f"{counter} = tp_add({counter}, UINT32_C(0x00000001), &psr);"):
                    continue
                try:
                    slot = decode(branch.next_pc, read_words(image, base, branch.next_pc))
                except DecodeError:
                    continue
                if slot.code == f"{index} = {counter};":
                    row_counts[table, stride].add(count)
        elif field % 4 == 0 and field < stride:
            try:
                compare = decode(word.next_pc, read_words(image, base, word.next_pc))
                guard = decode(compare.next_pc, read_words(image, base, compare.next_pc))
                call = decode(guard.next_pc, read_words(image, base, guard.next_pc))
            except DecodeError:
                continue
            if (compare.code == f"(void)tp_sub({target}, UINT32_C(0x00000000), &psr);"
                    and guard.flow == "branch" and guard.condition == CONDITIONS[12] and not guard.delayed
                    and guard.target != call.pc and call.flow == "call" and call.target == target):
                calls.append((table, stride, field, load, call))

    tables = []
    for table, stride, field, load, call in calls:
        counts = row_counts[table, stride]
        if len(counts) != 1:
            continue
        count = next(iter(counts))
        if table - base + count * stride > len(image):
            continue
        targets = []
        for offset in range(table - base, table - base + count * stride, stride):
            resource = int.from_bytes(image[offset:offset + 4], "little")
            callback = int.from_bytes(image[offset + field:offset + field + 4], "little")
            if (resource and not base <= resource < base + len(image)
                    or callback and (callback & 1 or not base <= callback < base + len(image))):
                break
            if callback:
                try:
                    decode(callback, read_words(image, base, callback))
                except DecodeError:
                    break
                targets.append(callback)
        else:
            if targets:
                tables.append({"address": table, "stride": stride, "field": field, "entries": count,
                               "targets": targets, "load_pc": load.pc, "jump_pc": call.pc})
    return sorted(tables, key=lambda table: table["jump_pc"])


def collect(image, base, trace_records, static=True, entry_points=(), *, dispatch_entries=None,
            ram_dispatch_tables=None, literal_transfers=None):
    """Decode reachable code and optionally record independently reachable PCs."""
    instructions = {}
    issues = []
    if dispatch_entries is None:
        dispatch_entries = set()
    dispatch_entries.update(entry_points)
    for record in trace_records:
        if "ram_data" in record or record.get("type") == "metadata":
            continue
        instruction = decode(record["pc"], record["words"])
        instructions[(instruction.pc, instruction.words)] = instruction
        dispatch_entries.update(target for target in record.get("successors", ())
                                if isinstance(target, int) and not target & 1)
    vectors = set()
    table_offset = vector_offset(base)
    if 0 <= table_offset < len(image):
        for offset in range(table_offset, min(table_offset + 512, len(image) - 3), 4):
            address = int.from_bytes(image[offset:offset + 4], "little")
            if base <= address < base + len(image) and not address & 1:
                vectors.add(address)
    dispatch_entries.update(vectors)
    if not static:
        return instructions, issues
    menu_entries = confirmed_menu_callbacks(top_level_menu_rows(image, base), trace_records)
    scene_entries, overlays = plus_color_code(image, base)
    for start, code in (*overlays, *drawing_library(image, base), *princess_timer_overlays(image, base)):
        pc = start
        dispatch_entries.add(start)
        while pc < start + len(code):
            item = decode(pc, read_words(code, start, pc))
            instructions[(pc, item.words)] = item
            pc = item.next_pc
            if item.flow == "return" and pc < start + len(code):
                dispatch_entries.add(pc)
    choice_tables = idl_choice_tables(image, base)
    selectors = idl_selector_callbacks(image, base)
    submenus = t4u_submenu_tables(image, base)
    callbacks = (pc for table in (choice_tables, selectors, submenus) for targets in table.values() for pc in targets)
    link_entries = idl_link_callbacks(image, base)
    link_low = min(link_entries, default=0)
    link_high = max(link_entries, default=-1)
    entry_points = tuple(dict.fromkeys((*entry_points, *menu_entries, *callbacks, *link_entries, *scene_entries)))
    dispatch_entries.update(entry_points)
    for pc in entry_points:
        if pc & 1 or not base <= pc < base + len(image):
            raise DecodeError(f"invalid additional original ROM entry {pc:08x}")
        instruction = decode(pc, read_words(image, base, pc))
        instructions[(instruction.pc, instruction.words)] = instruction
    queue = list(instructions.values())
    queued = {item.pc for item in queue}
    queued.update(vectors)
    pending = list(queued)
    observed_entries = {record["pc"] for record in trace_records if "pc" in record}
    code_banks = {item.pc >> 20 for item in queue if base <= item.pc < base + len(image)}
    recovered_tables = defaultdict(set)
    literal_loads = set()
    predecessors = defaultdict(list)
    for item in queue:
        predecessors[item.next_pc].append(item)

    def remember(item):
        same_end = predecessors[item.next_pc]
        if not any(prior.pc == item.pc and prior.words == item.words for prior in same_end):
            same_end.append(item)

    def add_table_targets(table, targets):
        new_targets = set(targets) - recovered_tables[table]
        recovered_tables[table].update(new_targets)
        dispatch_entries.update(new_targets)
        pending.extend(sorted(new_targets))

    def follow_indirect(item):
        transfer = literal_register_transfer(image, base, item)
        if transfer and item.pc not in literal_loads:
            literal_loads.add(item.pc)
            target = transfer["target"]
            dispatch_entries.add(target)
            pending.append(target)
            if literal_transfers is not None:
                literal_transfers.append(transfer)
        # Both sides of the IR protocol store callbacks in RAM from immediate
        # loads, then invoke them with a register call many frames later.
        if link_low <= item.pc <= link_high and item.name == "ld.w":
            match = re.fullmatch(r"r\d+ = UINT32_C\(0x([0-9a-f]{8})\);", item.code)
            if match:
                handler = int(match[1], 16)
                if link_low <= handler <= link_high and not handler & 1 and handler not in dispatch_entries:
                    dispatch_entries.add(handler)
                    pending.append(handler)
        bounded = bounded_dispatch_table(image, base, item, predecessors)
        if bounded:
            table, targets = bounded["address"], bounded["targets"]
        else:
            result = pointer_table(image, base, item, code_banks)
            if not result or not observed_entries.intersection(result[1]):
                return
            table, targets = result
        add_table_targets(table, targets)

    for item in queue:
        follow_indirect(item)
    for record in trace_records:
        for target in record.get("successors", ()):
            if isinstance(target, int) and not target & 1 and base <= target < base + len(image):
                pending.append(target)
    # RAM code is copied or patched by the original program. Explore both
    # sides of direct branches in snapshots captured before real execution,
    # including the continuation after a delayed conditional branch.
    for record in trace_records:
        if "ram_data" not in record:
            continue
        ram = bytes.fromhex(record["ram_data"])
        ram_base = int(record["ram_base"])
        if ram_base & 1023 or not 0 < len(ram) <= 1036:
            raise DecodeError("invalid captured original RAM code page")
        ram_pending = list(record["entries"])
        ram_visited = set()
        ram_end = ram_base + min(1024, len(ram))
        ram_predecessors = defaultdict(list)
        ram_loads = []
        while True:
            if not ram_pending:
                # Bounds, index scaling and the indirect jump must come from the
                # same captured code variant. Table words themselves are in ROM.
                for load in ram_loads:
                    table = bounded_dispatch_table(image, base, load, ram_predecessors, ram_code=(ram, ram_base))
                    if not table:
                        continue
                    targets = set(table["targets"])
                    add_table_targets(table["address"], {t for t in targets if base <= t < base + len(image)})
                    local_targets = {t for t in targets if ram_base <= t < ram_end}
                    dispatch_entries.update(local_targets)
                    ram_pending.extend(sorted(local_targets - ram_visited))
                    if ram_dispatch_tables is not None and table not in ram_dispatch_tables:
                        ram_dispatch_tables.append(table)
                if not ram_pending:
                    break
            pc = ram_pending.pop()
            if pc in ram_visited or not ram_base <= pc < ram_end:
                continue
            ram_visited.add(pc)
            try:
                item = decode(pc, read_words(ram, ram_base, pc))
                following = item.next_pc
                slot = None
                if item.delayed:
                    slot = decode(following, read_words(ram, ram_base, following))
                    if slot.flow != "next":
                        raise DecodeError(f"{slot.pc:08x} control flow in captured delayed slot")
                    following = slot.next_pc
            except DecodeError as error:
                issues.append({"pc": pc, "reason": str(error), "memory": "captured RAM"})
                continue
            instructions[(item.pc, item.words)] = item
            remember(item)
            if item not in ram_predecessors[item.next_pc]:
                ram_predecessors[item.next_pc].append(item)
            if item.name == "ld.w":
                ram_loads.append(item)
            follow_indirect(item)
            if slot:
                instructions[(slot.pc, slot.words)] = slot
                remember(slot)
                if slot not in ram_predecessors[slot.next_pc]:
                    ram_predecessors[slot.next_pc].append(slot)
            successors = []
            if item.flow in ("next", "branch", "call", "sleep"):
                successors.append(following)
            if isinstance(item.target, int):
                successors.append(item.target)
            for successor in successors:
                if ram_base <= successor < ram_end:
                    ram_pending.append(successor)
                elif base <= successor < base + len(image):
                    pending.append(successor)
    visited = set()
    while True:
        while pending:
            pc = pending.pop()
            if pc in visited or not base <= pc < base + len(image):
                continue
            visited.add(pc)
            try:
                instruction = decode(pc, read_words(image, base, pc))
            except DecodeError as error:
                issues.append({"pc": pc, "reason": str(error)})
                continue
            instructions[(pc, instruction.words)] = instruction
            remember(instruction)
            code_banks.add(pc >> 20)
            follow_indirect(instruction)
            following = instruction.next_pc
            if instruction.delayed:
                try:
                    slot = decode(following, read_words(image, base, following))
                    instructions[(slot.pc, slot.words)] = slot
                    remember(slot)
                    following = slot.next_pc
                    if slot.flow not in ("next",):
                        issues.append({"pc": slot.pc, "reason": "control flow in delayed slot"})
                except DecodeError as error:
                    issues.append({"pc": following, "reason": str(error)})
            if instruction.flow in ("next", "branch", "call", "sleep"):
                pending.append(following)
            if isinstance(instruction.target, int):
                pending.append(instruction.target)
        # A table load can be visited before its bounds-check predecessors.
        # Revisit candidates after each closure so recovery does not depend on
        # trace order or on which side of a branch was visited first.
        for instruction in list(instructions.values()):
            if instruction.name == "ld.w":
                follow_indirect(instruction)
        for table in record_callback_tables(image, base, instructions.values(), predecessors):
            add_table_targets(table["address"], table["targets"])
        for table in initialized_callback_tables(image, base, instructions):
            add_table_targets(table["rom_address"], table["targets"])
        if not pending:
            break
    return instructions, issues


BUS_ACCESS = re.compile(r"\b(?:RD8|RD16|RD32|WR8|WR16|WR32|POP|PUSH)\(")
FLAG_ALU = re.compile(r"\btp_(add|sub|adc|sbc|nz|logic)\((.+), &psr\);$")
FLAG_WRITES = {"add": 15, "sub": 15, "adc": 15, "sbc": 15, "nz": 3, "logic": 7}
PSR_BIT_WRITE = re.compile(r"psr (?:\|= |&= ~)(\d+)u;")
COMPARE_OPERATORS = (">", ">=", "<", "<=", ">", ">=", "<", "<=", "==", "!=")
RAM_WINDOWS = ((0, 0x8000), (0x80000, 0x83000), (0x84000, 0x85000))
RAM_CODE_PAGE_SHIFT = 10
REGISTER_USE = re.compile(r"\br(?:1[0-5]|[0-9])\b")


def select_hot_bus_sites(instructions, trace_records):
    hits = defaultdict(int)
    for record in trace_records:
        if "pc" not in record:
            continue
        item = instructions.get((record["pc"], tuple(record["words"])))
        if item and (BUS_ACCESS.search(item.code) or item.flow in ("call", "return")):
            hits[item.pc] += record.get("hits", 0)
    ranked = sorted((pc for pc, count in hits.items() if count >= 1024), key=lambda pc: (-hits[pc], pc))
    return set(ranked[:96])


def select_hot_pages(trace_records, page_shift):
    hits = defaultdict(int)
    for record in trace_records:
        if "pc" in record:
            hits[record["pc"] >> page_shift] += record.get("hits", 0)
    total = sum(hits.values())
    ranked = sorted(hits, key=lambda page: (-hits[page], page))
    # Bound the size cost. Only optimize regions that matter to the input profile.
    return {page for page in ranked[:2] if hits[page] > 0 and 20 * hits[page] >= total}


def select_hot_ram_registers(instructions, records, page_shift):
    ram_records = [record for record in records if "pc" in record
                   and any(start <= record["pc"] < end for start, end in RAM_WINDOWS)]
    hot_pages = select_hot_pages(ram_records, page_shift)
    uses = defaultdict(lambda: defaultdict(int))
    for record in ram_records:
        page = record["pc"] >> page_shift
        if page not in hot_pages:
            continue
        item = instructions.get((record["pc"], tuple(record["words"])))
        if item:
            for register in REGISTER_USE.findall(f"{item.code} {item.target}"):
                uses[page][register] += record.get("hits", 0)
    return {page: min(hits, key=lambda register: (-hits[register], register)) for page, hits in uses.items()}


def select_hot_ram_returns(instructions, records, hot_bus):
    """Keep short lists of locally observed return destinations for hot RAM code."""
    targets = defaultdict(set)
    for record in records:
        pc = record.get("pc")
        if pc not in hot_bus or not 0 <= pc < 0x8000:
            continue
        item = instructions.get((pc, tuple(record["words"])))
        if item and item.flow == "return" and not item.delayed:
            targets[pc].update(target for target in record.get("successors", ())
                               if isinstance(target, int) and 0 <= target < 0x8000 and not target & 1)
    return {pc: sorted(values) for pc, values in targets.items() if 0 < len(values) <= 2}


def select_ram_waits(instructions, trace_records, base, image_end):
    """Find immutable, side-effect-free loops that poll one RAM word."""
    variants = defaultdict(list)
    hits = defaultdict(int)
    for item in instructions.values():
        variants[item.pc].append(item)
    for record in trace_records:
        if "pc" in record:
            hits[record["pc"]] += record.get("hits", 0)

    # Plus Color waits for its T16 interrupt at these two sites only in
    # the link menu, outside boot traces. Validate each loop as usual.
    candidates = [0xc31cbc, 0xc31d76] if base == PLUS_COLOR_BASE else []
    candidates.extend(pc for pc in sorted(hits, key=lambda pc: (-hits[pc], pc)) if hits[pc] >= 1024)
    waits = {}
    for pc in candidates:
        if len(waits) == 4:
            break
        if not base <= pc <= image_end - 6:
            continue
        sequence = [variants.get(pc + offset, ()) for offset in (0, 2, 4)]
        if any(len(items) != 1 or len(items[0].words) != 1 or items[0].delayed for items in sequence):
            continue
        load, compare, branch = (items[0] for items in sequence)
        read = re.fullmatch(r"address = (r\d+) \+ UINT32_C\(0x00000000\); (r\d+) = RD32\(address\);", load.code)
        if not read or read[1] == read[2] or load.flow != "next" or compare.flow != "next":
            continue
        if compare.code != f"(void)tp_sub({read[2]}, UINT32_C(0x00000000), &psr);":
            continue
        if branch.flow == "branch" and branch.target == pc and branch.condition == "(psr & 2u)":
            waits[pc] = (read[1], read[2], branch.next_pc)
    return waits


def dstram_byte_getter(by_pc, target, base, end):
    """Recognize a ROM leaf returning a zero-extended byte from fixed data RAM."""
    if not isinstance(target, int) or not base <= target < end:
        return None
    body = []
    pc = target
    for _ in range(4):
        variants = by_pc.get(pc, ())
        if len(variants) != 1 or variants[0].next_pc > end:
            return None
        body.append(variants[0])
        pc = variants[0].next_pc
    address, load, extend, ret = body
    match = re.fullmatch(r"r4 = UINT32_C\(0x([0-9a-f]{8})\);", address.code)
    if (not match or address.name != "ld.w"
            or load.code != "address = r4 + UINT32_C(0x00000000); r4 = RD8(address);"
            or extend.code != "r4 = r4 & UINT32_C(0x000000ff);"
            or ret.flow != "return" or ret.delayed):
        return None
    start, limit = RAM_WINDOWS[2]
    source = int(match[1], 16)
    if start <= source < limit:
        return source - start, (pc - target) // 2
    return None


def prefix_code(block):
    """Drop flag writes that are overwritten before the next observation."""
    live = 15
    code = []
    # The branch predicate and slot can both observe the incoming flags.
    # The ordinary terminal instruction also runs on the short-budget path.
    analyzed = block[:-1] if block[-1].delayed else block
    for item in reversed(analyzed):
        match = FLAG_ALU.search(item.code)
        bit_write = PSR_BIT_WRITE.fullmatch(item.code)
        if match:
            helper, operands = match.groups()
            written = FLAG_WRITES[helper]
            read = 8 if helper in ("adc", "sbc") else 0
            needed = live & written
            if not needed and item.name == "cmp":
                code.append("")
            elif needed != written:
                code.append(f"{item.code[:match.start()]}tp_{helper}_live({operands}, &flags, {needed}u);")
            else:
                code.append(item.code)
            live = (live & ~written) | read
        elif bit_write:
            written = int(bit_write[1]) & 15
            code.append(item.code if not written or live & written else "")
            live &= ~written
        else:
            code.append(item.code)
            if "psr" in item.code:
                live = 15
    code.reverse()
    return code[:len(block) - 1]


def split_psr(code):
    if code.startswith("psr = ") and code.endswith(";") and not code.startswith("psr = (psr"):
        code = f"SET_PSR({code[6:-1]});"
    code = code.replace("psr = POP();", "SET_PSR(POP());")
    code = code.replace("&psr", "&flags").replace("PUSH(psr)", "PUSH(PSR())")
    code = code.replace("= psr;", "= PSR();").replace("psr = (psr", "flags = (flags")
    return re.sub(r"psr ((?:\|= |&= ~)(\d+)u;)",
                  lambda match: ("flags " if int(match[2]) < 16 else "psr_control ") + match[1], code)


def direct_comparison(block):
    if len(block) < 2 or block[-1].flow != "branch" or block[-2].name != "cmp":
        return None
    compare, branch = block[-2:]
    left, right = FLAG_ALU.search(compare.code)[2].split(", ")
    condition = (branch.words[-1] >> 9) & 15
    if condition < 8:
        left, right = f"(int32_t){left}", f"(int32_t){right}"
    return f"{left} {COMPARE_OPERATORS[condition - 4]} {right}"


def block_plan(by_pc, base, image_end, groups, dispatch_entries):
    """Find straight-line prefixes with no observable boundary inside."""
    slots = {}
    leaders = set(dispatch_entries)
    for values in by_pc.values():
        for item in values:
            following = item.next_pc
            if item.delayed:
                matches = tuple(slot for slot in by_pc.get(following, ()) if slot.flow == "next")
                if not matches:
                    raise DecodeError(f"{item.pc:08x} has no translated delay slot at {following:08x}")
                slots[following] = matches
                leaders.add(following)
                leaders.update(slot.next_pc for slot in matches)
            elif item.flow != "next":
                leaders.add(following)
            if isinstance(item.target, int):
                leaders.add(item.target)

    regions = {}
    for pc, values in by_pc.items():
        if len(values) != 1:
            continue
        for start, end in ((base, image_end), *RAM_WINDOWS):
            if start <= pc < values[0].next_pc <= end:
                regions[pc] = start
                break

    predecessors = defaultdict(list)
    for pc, values in by_pc.items():
        item = values[0]
        following = item.next_pc
        if (pc in regions and pc not in slots and item.flow == "next"
                and not item.changes_interrupt_mask and not BUS_ACCESS.search(item.code)
                and regions[pc] == regions.get(following) and following not in leaders
                and groups[pc] == groups.get(following)):
            predecessors[following].append(pc)

    links = {prior[0]: pc for pc, prior in predecessors.items() if len(prior) == 1}
    interiors = set(links.values())
    blocks = {}
    for pc, values in by_pc.items():
        if pc in interiors:
            continue
        for first in values:
            block = [first]
            prefix_cycles = 0
            # The timer period is 256 cycles. Keep long straight-line regions
            # eligible for the fast path even with part of that budget spent.
            while block[-1].pc in links:
                prefix_cycles += len(block[-1].words)
                following = links[block[-1].pc]
                if prefix_cycles >= 24:
                    interiors.remove(following)
                    break
                block.append(by_pc[following][0])
            blocks[(pc, first.words)] = block
    return blocks, slots, interiors


def ram_code_page(block):
    start, end = block[0].pc, block[-1].next_pc
    for first, limit in RAM_WINDOWS:
        if first <= start < end <= limit and start >> RAM_CODE_PAGE_SHIFT == (end - 1) >> RAM_CODE_PAGE_SHIFT:
            return start >> RAM_CODE_PAGE_SHIFT
    return None


def generate(image, base, instructions, function_name="tp_native_run", owned_range=None, page_shift=10,
             direct_state=False, *, dispatch_entries=(), layout=None, hot_bus=(), ram_waits=None, ram_bits=None,
             cached_register=None, inline_lcd=False, ram_scans=None, field_tests=None, palette_loops=None,
             rgb_triplets=True, return_targets=None, compact_rom=False, plus_color=False, pixel=None, princess=False):
    if layout is None:
        layout, _ = translation_layout(image, base, instructions, page_shift, dispatch_entries, "pages")
    by_pc, blocks, slots, interiors = layout
    image_end = base + len(image)
    ram_waits = ram_waits or {}
    ram_bits = ram_bits or {}
    ram_scans = ram_scans or {}
    return_targets = return_targets or {}
    field_tests = field_tests or {}
    palette_loops = palette_loops or {}
    local_state = LOCAL_STATE | {cached_register} if cached_register else LOCAL_STATE

    def local(pc):
        return owned_range is None or owned_range[0] <= pc < owned_range[1]

    def immutable(pc):
        return base <= pc < image_end and len(by_pc[pc]) == 1

    def label(item):
        return f"L_{item.pc:08x}_{by_pc[item.pc].index(item)}"

    def tail_label(item):
        return f"T_{item.pc:08x}"

    def code_test(item):
        return " && ".join(f"tp_code_word(e, {constant(item.pc + index * 2)}) == 0x{word:04x}u"
                           for index, word in enumerate(item.words))

    def block_code_test(block):
        words = [word for item in block for word in item.words]
        pc = block[0].pc
        checks = []
        index = 0
        while index < len(words):
            address = pc + 2 * index
            if not address & 3 and index + 1 < len(words):
                pair = words[index] | (words[index + 1] << 16)
                checks.append(f"tp_code_pair(e, {constant(address)}) == {constant(pair)}")
                index += 2
            else:
                checks.append(f"tp_code_word(e, {constant(address)}) == 0x{words[index]:04x}u")
                index += 1
        return " && ".join(checks)

    def go(target, *, poll=None):
        if not compact_rom and isinstance(target, int) and local(target) and target not in interiors and len(by_pc.get(target, ())) == 1:
            check = ""
            if poll == "bus":
                check = f"if (bus_slow) {{ pc = {constant(target)}; goto transfer; }} "
            elif poll == "always":
                check = f"POLL_TO({constant(target)}); "
            return check + f"goto {label(by_pc[target][0])};"
        pc = constant(target) if isinstance(target, int) else target
        if not isinstance(target, int) or local(target):
            if poll == "always":
                return f"pc = {pc}; goto transfer;"
            check = "if (bus_slow) goto transfer; " if poll == "bus" else ""
            return f"pc = {pc}; {check}goto quiet_transfer;"
        return f"pc = {pc}; goto finished;"

    def instruction_lines(item, code, indent="    "):
        if item.pc in hot_bus:
            code = BUS_ACCESS.sub(lambda match: f"HOT_{match[0]}", code)
        comments = [f"{item.pc + index * 2:08x} {word:04x} {item.name if index == len(item.words) - 1 else 'ext'}"
                    for index, word in enumerate(item.words)]
        return [f"{indent}{split_psr(code)} /* {' | '.join(comments)} */"]

    def region_scalar(ins):
        # Give the compiler the arithmetic and flag writes together so it can
        # eliminate results overwritten before an observable exit.
        return FLAG_ALU.sub(lambda m: f"tp_{m[1]}_live({m[2]}, &flags, {FLAG_WRITES[m[1]]}u);", ins.code)

    def region_branch(sequence, i):
        condition = direct_comparison(sequence[max(0, i - 1):i + 1]) or sequence[i].condition.replace("psr", "flags")
        return f"branch_taken = {condition};"

    def field_test_lines(arms, word, mask):
        budget = sum(len(ins.words) for arm in arms for ins in arm)
        check = " && ".join(f"({block_code_test(arm)})" for arm in arms)
        out = [f"    if (left >= {budget} && (({word} & {mask}) || ({check}))) {{", f"        {word} |= {mask};"]
        elapsed = 0
        for arm in arms:
            load = SCAN_LOAD.fullmatch(arm[0].code) or SIGNED_LOAD.fullmatch(arm[0].code)
            base_reg, offset, dest, bits = load.groups()
            width = int(bits) // 8
            if not elapsed:
                out += [f"        const uint8_t *field = tp_ram_address(e, {base_reg} + 0x{offset}u, {width}u);",
                        "        if (field) {", f"            uint32_t raw = tp_ram_load(field, {width}u);"]
            value = f"tp_sign(raw, {bits}u)" if load.re is SIGNED_LOAD else "raw"
            out += instruction_lines(arm[0], f"{dest} = {value};", "            ")
            for i, ins in enumerate(arm[1:], 1):
                code = region_branch(arm, i) if ins.flow == "branch" else region_scalar(ins)
                out += instruction_lines(ins, code, "            ")
            elapsed += sum(len(ins.words) for ins in arm)
            out.append(f"            if (!branch_taken) {{ left -= {elapsed}; {go(arm[-1].next_pc)} }}")
        final_arm = arms[-1]
        branch = final_arm[-1] if final_arm[-1].flow == "branch" else final_arm[-2]
        out += [f"            left -= {budget}; {go(branch.target)}", "        }", "    }"]
        return out

    def rectangle_lines(scan, word, mask, base, stack, stride=20):
        head = scan.prefix[0].pc
        check = f"({block_code_test(scan.prefix)}) && ({block_code_test(scan.latch)})"
        compact = stride == 16 and scan.prefix[2].words == (0xc00d, 0x6ec5)
        idl = stride == 16 and not compact
        # Plus Color uses a shift, omits the attribute test and carries y in r3.
        # Each cost includes the executed delay slots and any latch.
        budget = 40 if compact else 48 if idl else 49
        tick = scan_tick(scan, head) if pixel and not compact else ""
        guard = 'r4 == r1' if stride == 16 else 'r4 == 20u'
        attr_test = '' if compact else f"""
                    attr = tp_ram_load(entry + {12 if idl else 14}, 2);
                    cost = {budget - 26};
                    if ((attr & 0x4000u) {'!=' if stack else '=='} 0) """
        restore = ('r2 = object; r5 = delta;' if compact else
                   ('' if idl else 'alr = offset; ') + ('r2 = object; r3 = attr; r5 = delta;' if stack else
                                                        'r5 = attr; r6 = delta;'))
        # Ordinary RAM cannot change within this event budget. Keep the last
        # value of every live register, including the unclipped subtraction.
        return f"""
    if (left >= {1 if tick else budget} && {guard} && r1 <= (A0RAM_MAX - {constant(base)} - 16u) / {stride}u && (({word} & {mask}) || ({check}))) {{
        {word} |= {mask};
        const uint8_t *table = e->a0ram + {constant(base)};
        {(f'const uint8_t *coords = tp_ram_address(e, sp, {4 if compact else 8}u);' if stack else '')}
        if (table{(' && coords' if stack else '')}) {{
            const uint32_t x = {('tp_ram_load(coords, 4)' if stack else 'r3')};
            const uint32_t y = {('r3' if compact else 'tp_ram_load(coords + 4, 4)' if stack else 'r2')};
            uint32_t index = r1, offset, width = 0, dx = r7, dy = r8;
            uint32_t {('' if compact else 'attr = r3, ' if stack else 'attr = r5, ')}delta = {('r5' if stack else 'r6')};
            uint32_t object;
            bool hit = false;
            do {{
                offset = index * {stride}u;
                const uint8_t *entry = table + offset;
                object = tp_ram_load(entry, 4);
                unsigned cost = {14 if stride == 16 else 15};
                {('delta' if stack else 'attr')} = {constant(base)};
                if (object) {{
                    {attr_test}{{
                        delta = y - tp_ram_load(entry + 6, 2);
                        dy = tp_sign(delta & 0xffffu, 16);
                        cost = {budget - 18};
                        if ((int32_t)dy >= 0) {{
                            cost = {budget - 13};
                            if (dy < entry[9]) {{
                                delta = x - tp_ram_load(entry + 4, 2);
                                dx = tp_sign(delta & 0xffffu, 16);
                                cost = {budget - 5};
                                if ((int32_t)dx >= 0) {{
                                    width = entry[8];
                                    hit = dx < width;
                                    cost = hit ? {budget - 5} : {budget};
                                }}
                            }}
                        }}
                    }}
                }}
                {tick}
                left -= cost;
                if (hit) break;
                --index;
            }} while (index != UINT32_MAX && left >= {budget});
            r0 = {constant(base)} + offset; r1 = index;
            {restore}
            r7 = dx; r8 = dy;
            if (hit) {{
                r4 = index;
                (void)tp_sub_live(width, dx, &flags, 15u);
                {go(scan.prefix[-1].next_pc)}
            }}
            r4 = {'index' if stride == 16 else '20u'};
            (void)tp_sub_live(index, 0u, &flags, 15u);
            if (index == UINT32_MAX) {{ {go(scan.latch[-1].next_pc)} }}
            {go(head)}
        }}
    }}
    {f'scalar_{head:x}: ;' if tick else ''}""".strip("\n").splitlines()

    def scan_lines(scan, word, mask):
        rectangle = sprite_rectangle(scan)
        if rectangle:
            return rectangle_lines(scan, word, mask, *rectangle)
        prefix, latch = scan.prefix, scan.latch
        head = prefix[0].pc
        loop = f"scan_{head:08x}"
        reject = f"reject_{head:08x}"
        prefix_cost = (prefix[-1].next_pc - head) // 2
        latch_cost = (latch[-1].next_pc - latch[0].pc) // 2
        budget = prefix_cost + latch_cost
        check = f"({block_code_test(prefix)}) && ({block_code_test(latch)})"
        out = [f"    if (left >= {budget} && (({word} & {mask}) || ({check}))) {{",
               f"        {word} |= {mask};", f"{loop}: ;"]
        proven = set()
        for sequence in (prefix, latch):
            for i, ins in enumerate(sequence):
                if ins.flow == "branch":
                    code = region_branch(sequence, i)
                elif load := SCAN_LOAD.fullmatch(ins.code):
                    base_reg, offset, dest, bits = load.groups()
                    pointer = f"scan_{base_reg}"
                    if base_reg not in proven:
                        out += [f"        const uint8_t *{pointer} = tp_ram_address(e, {base_reg}, {scan.spans[base_reg]}u);",
                                f"        if (!{pointer}) {{ left -= {(ins.pc - head) // 2}; pc = {constant(ins.pc)}; goto dispatch; }}"]
                        proven.add(base_reg)
                    code = f"{dest} = tp_ram_load({pointer} + {int(offset, 16)}u, {int(bits) // 8}u);"
                else:
                    code = region_scalar(ins)
                out += instruction_lines(ins, code, "        ")
                if i and sequence[i-1].flow == "branch" and sequence is prefix:
                    out.append(f"        if (branch_taken) {{ left -= {(ins.next_pc - head) // 2}; goto {reject}; }}")
            if sequence is prefix:
                out += [f"        left -= {prefix_cost};", "        " + go(prefix[-1].next_pc), f"{reject}:"]
        out += [f"        left -= {latch_cost};", f"        if (branch_taken && left >= {budget}) goto {loop};",
                f"        if (branch_taken) {{ {go(head)} }}", "        " + go(latch[-1].next_pc), "    }"]
        return out

    def palette_lines(body, word, mask):
        head, end, cost = body[0].pc, body[-1].next_pc, len(body)
        # A full iteration overwrites r4, r5, r6 and NZVC. The three LCD
        # calls only observe the bytes and LCD state. Ordinary RAM reads and
        # these calls cannot raise an interrupt or change instruction words.
        channels = ["                lcd_data(e, red[index]);", "                lcd_data(e, green[index]);"]
        if rgb_triplets:
            # In aligned three-byte GRAM writes the first two calls only
            # fill pix_buf. The third byte still uses the reference controller
            # for conversion, cursor advance and dirty-region accounting.
            channels = [
                "                if (whole_rgb) {",
                "                    e->lcd.pix_buf[0] = red[index];",
                "                    e->lcd.pix_buf[1] = green[index];",
                "                    e->lcd.pix_n = 2;",
                "                } else {",
                *["    " + line for line in channels],
                "                }",
            ]
        return [
            f"    if (left >= {cost} && r4 == r6 && r6 < r8 && r8 <= UINT16_MAX",
            "        && r7 == e->dev.lcd_data_addr && !NEEDS_POLL()",
            f"        && (({word} & {mask}) || ({block_code_test(body)}))) {{",
            f"        {word} |= {mask};",
            f"        unsigned count = (unsigned)left / {cost}u;",
            "        if (count > r8 - r6) count = r8 - r6;",
            "        const uint8_t *pixels = tp_ram_address(e, r13 + r6, count);",
            "        const uint8_t *red = tp_ram_address(e, r12, 256u);",
            "        const uint8_t *green = tp_ram_address(e, r11, 256u);",
            "        const uint8_t *blue = tp_ram_address(e, r9, 256u);",
            "        if (pixels && red && green && blue) {",
            "            unsigned index;",
            *(["            bool whole_rgb = e->lcd.cmd == 0x2c && e->lcd.pix_n == 0 && (e->lcd.colmod & 15u) != 5;"]
              if rgb_triplets else []),
            "            for (unsigned i = 0; i < count; ++i) {",
            "                index = pixels[i];",
            *channels,
            "                lcd_data(e, blue[index]);",
            "            }",
            "            e->lcd_writes += 3u * count;",
            "            r5 = r9 + index;",
            "            r6 += count; r4 = r6;",
            "            (void)tp_sub_live(r6, r8, &flags, 15u);",
            f"            left -= {cost} * (int32_t)count;",
            f"            if (r6 < r8) {{ {go(head)} }}",
            "            " + go(end),
            "        }",
            "    }",
        ]

    def effect(item, code=None, *, pc_advanced=False):
        if code is None:
            code = item.code
        if not code:
            return ""
        following = constant(item.next_pc)
        if BUS_ACCESS.search(code):
            if direct_state and item.name in ("pushn", "popn"):
                action = "push" if item.name == "pushn" else "pop"
                count = (item.words[-1] & 15) + 1
                tracking = ", CHECKS" if action == "push" else ""
                code = f"tp_bus_{action}_registers(e, {count}u, pc, CYC(), &bus_slow{tracking});"
                if cached_register and int(cached_register[1:]) < count:
                    field = f"e->r[{cached_register[1:]}]"
                    code = (f"{field} = {cached_register}; " + code if action == "push"
                            else code + f" {cached_register} = {field};")
            publish = "" if pc_advanced else f"pc = {following}; "
            return f"bus_slow = false; {publish}{code}"
        if item.flow == "stop":
            return f"pc = {following}; {code}"
        return code

    share_calls = compact_rom and pixel is not None and owned_range is not None
    shared_push = False

    def end_instruction(item, following, *, slot=None):
        nonlocal shared_push
        flow, target = item.flow, item.target
        effects = slot if slot is not None else item
        poll = None
        if effects.changes_interrupt_mask:
            poll = "always"
        elif flow == "call" or BUS_ACCESS.search(effects.code):
            poll = "bus"
        if flow == "next":
            return go(following, poll=poll)
        if flow == "branch":
            condition = "branch_taken" if item.delayed or item.pc in comparisons else item.condition.replace("psr", "flags")
            return f"if ({condition}) {{ {go(target, poll=poll)} }} {go(following, poll=poll)}"
        if flow in ("call", "jump"):
            capture = ""
            if not isinstance(target, int):
                if not item.delayed:
                    capture = f"branch_target = {target}; "
                target = "branch_target"
            if flow == "call":
                if (share_calls and isinstance(target, int) and not local(target)
                        and item.pc not in hot_bus and (slot is None or slot.flow == "next")):
                    # The compact dispatcher enters at the exact call PC.
                    # Bus effects in the delay slot already publish following.
                    advance = ("" if slot and BUS_ACCESS.search(slot.code)
                               else f"pc += {following - item.pc}u; ")
                    shared_push = True
                    return advance + f"branch_target = {constant(target)}; goto push_return;"
                if not item.delayed:
                    capture += "bus_slow = false; "
                push = "HOT_PUSH" if item.pc in hot_bus else "PUSH"
                capture += f"pc = {constant(following)}; {push}(pc); "
                getter = None if item.delayed else dstram_byte_getter(by_pc, target, base, image_end)
                if getter:
                    offset, cost = getter
                    # The real push has already stored the return address and
                    # invalidated RAM code. Even an aliased load sees those bytes.
                    capture += (f"if (!bus_slow && left >= {cost} && !NEEDS_POLL()) {{ "
                                f"r4 = e->dstram[{offset}u]; sp += 4u; left -= {cost}; {go(following)} }} ")
            return capture + go(target, poll=poll)
        if flow == "return":
            pop = "HOT_POP" if item.pc in hot_bus else "POP"
            reset = "" if item.delayed else "bus_slow = false; "
            targets = [pc for pc in return_targets.get(item.pc, ()) if local(pc)
                       and pc not in interiors and len(by_pc.get(pc, ())) == 1]
            if targets and not item.delayed:
                # Always pop the guest stack. A slow read still uses the normal
                # poll path, and an unobserved return address still dispatches.
                checks = " ".join(f"if (pc == {constant(pc)}) goto {label(by_pc[pc][0])};" for pc in targets)
                return (f"bus_slow = false; pc = {constant(following)}; pc = {pop}(); "
                        f"if (bus_slow) goto transfer; if (left > 0) {{ {checks} }} goto quiet_transfer;")
            return reset + f"pc = {constant(following)}; " + go(f"{pop}()", poll="always" if poll == "always" else "bus")
        if flow == "computed":
            return "goto transfer;"
        return f"pc = {constant(following)}; goto synchronize;"

    entries = {pc: values for pc, values in by_pc.items() if local(pc) and (compact_rom or pc not in interiors)}
    local_blocks = [([item] if compact_rom else blocks[(pc, item.words)])
                    for pc, values in entries.items() for item in values]
    exact_entries = {}
    comparisons = {}
    compact_groups = defaultdict(list)
    regular_blocks = []
    for block in local_blocks:
        item = block[0]
        if (compact_rom and immutable(item.pc) and item.flow == "next" and not item.changes_interrupt_mask
                and item.pc not in hot_bus and item.pc not in ram_waits):
            # Only immutable singleton instructions use this path. The caller
            # has the actual PC, so one native fragment can serve multiple
            # original addresses with identical effects in this translation unit.
            compact_groups[item.code, len(item.words)].append(item)
        else:
            regular_blocks.append(block)
    color_paths, color_loop = {}, []
    if plus_color and local(0x389e) and local(0x3aa8) and inline_lcd:
        color_paths, color_loop = drawing_paths(by_pc, ram_bits, go, block_code_test)
    for block in regular_blocks:
        if len(block) > 1:
            # A timer, interrupt return or restored session can enter any
            # translated PC, including the suffix of a straight-line block.
            exact_entries.update((item.pc, (item, index == len(block) - 1))
                                 for index, item in enumerate(block))
            comparison = direct_comparison(block)
            if comparison:
                comparisons[block[-1].pc] = comparison
    local_slots = sorted(pc for pc in slots if local(pc))
    has_code_checks = any(not immutable(pc) for pc in entries)

    checks = ', TpRamChecks *checks' if owned_range is not None else ''
    prepare = 'tp_prepare_native(e, until, checks)' if ram_bits else 'tp_prepare(e, until)'
    lines = ['/* Generated native blocks with original addresses and guest words. */',
             '#include "native_runtime.h"', '#include "native_ops.h"', '#include "native_wait.h"',
             *(['#include "plus_color_tick.h"'] if color_paths else []),
             '#if defined(TP_HOT_NATIVE) && defined(__GNUC__) && !defined(__clang__)',
             '__attribute__((optimize("O2")))',
             '#endif',
             f'void {function_name}(Emu *e, uint64_t until{checks})', '{',
             '#define CHECKS ' + ('checks' if ram_bits else '0')]
    def state_read(register):
        if register.startswith("r"):
            return f"e->r[{register[1:]}]"
        if register == "flags":
            return "tp_psr(e) & 15u"
        if register == "psr_control":
            return "tp_psr(e) & ~15u"
        return f"e->{register}"

    for register in REGISTERS:
        expr = state_read(register)
        if direct_state and register not in local_state:
            lines.append(f"#define {register} ({expr})")
        else:
            lines.append(f"    uint32_t {register} = {expr};")
    lines += ['    uint64_t event_cycle = e->last_tick + 256u;',
              '    if (event_cycle > until) event_cycle = until;',
              '    int32_t left = (int32_t)(int64_t)(event_cycle - e->cycles);',
              '    uint64_t product = 0;',
              '    uint32_t address = 0, value = 0, branch_target = 0;',
              '    bool branch_taken = false;',
              '    uint32_t bus_address, popped;',
              '    uint8_t *bus_ram;',
              '    bool bus_slow = false;',
              '    (void)product; (void)address; (void)value; (void)branch_target; (void)branch_taken;',
              '    (void)bus_address; (void)popped; (void)bus_ram; (void)bus_slow;',
              '#define CYC() (event_cycle - (uint64_t)(int64_t)left)',
              '#define PSR() (psr_control | flags)',
              '#define SET_PSR(v) do { uint32_t packed = (v); flags = packed & 15u; psr_control = packed & ~15u; } while (0)',
              '#define SAVE() do { \\']
    for register in REGISTERS:
        if register in ("flags", "psr_control") or direct_state and register not in local_state:
            continue
        lines.append(f"    {state_read(register)} = {register}; \\")
    lines += ['    tp_set_psr(e, PSR()); e->cycles = CYC(); \\', '} while (0)', '#define LOAD() do { \\']
    for register in REGISTERS:
        if register in ("flags", "psr_control") or direct_state and register not in local_state:
            continue
        lines.append(f"    {register} = {state_read(register)}; \\")
    lines += ['    SET_PSR(tp_psr(e)); \\',
              '    event_cycle = e->last_tick + 256u; if (event_cycle > until) event_cycle = until; \\',
              '    left = (int32_t)(int64_t)(event_cycle - e->cycles); \\', '} while (0)',
              '#define NEEDS_POLL() (e->stopped || e->halted || (e->pending_irq && (psr_control & 16u) && e->pending_level > ((psr_control >> 8) & 15u)))',
              '#define POLL_TO(a) do { if (NEEDS_POLL()) { pc = (a); goto synchronize; } } while (0)',
              '#define BUS_RAM(a, width) (bus_address = (a), bus_ram = tp_ram_address(e, bus_address, width))',
              '#define BUS_SLOW() (bus_slow = true, e->cycles = CYC(), e->pc = pc)',
              '#define BUS_RD(a, width, helper) (BUS_RAM(a, width) ? tp_ram_load(bus_ram, width) : (BUS_SLOW(), helper(e, bus_address)))',
              '#define BUS_WR(a, v, width, helper) do { if (BUS_RAM(a, width)) tp_ram_store(bus_ram, width, (v)); \\',
              '    else { BUS_SLOW(); helper(e, bus_address, (v)); } \\',
              '    if (CHECKS) tp_note_ram_write(CHECKS, bus_address, width); } while (0)',
              '#define RD8(a) tp_bus_read8(e, (a), pc, CYC(), &bus_slow)',
              '#define RD16(a) tp_bus_read16(e, (a), pc, CYC(), &bus_slow)',
              '#define RD32(a) tp_bus_read32(e, (a), pc, CYC(), &bus_slow)',
              '#define WR8(a,v) tp_bus_write8(e, (a), (v), pc, CYC(), &bus_slow, CHECKS)',
              '#define WR16(a,v) tp_bus_write16(e, (a), (v), pc, CYC(), &bus_slow, CHECKS)',
              '#define WR32(a,v) tp_bus_write32(e, (a), (v), pc, CYC(), &bus_slow, CHECKS)',
              '#define PUSH(v) do { sp -= 4u; WR32(sp, (v)); } while (0)',
              '#define POP() (popped = RD32(sp), sp += 4u, popped)',
              '#define HOT_RD8(a) BUS_RD(a, 1u, mem_read8)',
              '#define HOT_RD16(a) BUS_RD(a, 2u, mem_read16)',
              '#define HOT_RD32(a) BUS_RD(a, 4u, mem_read32)',
              '#define HOT_WR8(a,v) BUS_WR(a, (uint8_t)(v), 1u, mem_write8)',
              '#define HOT_WR16(a,v) BUS_WR(a, (uint16_t)(v), 2u, mem_write16)',
              '#define HOT_WR32(a,v) BUS_WR(a, v, 4u, mem_write32)',
              '#define HOT_PUSH(v) do { sp -= 4u; HOT_WR32(sp, (v)); } while (0)',
              '#define HOT_POP() (popped = HOT_RD32(sp), sp += 4u, popped)']
    if pixel and ram_scans:
        # A timer can raise an interrupt in the middle of a read-only scan.
        # The scalar remainder must reach the exact tick before taking it.
        lines += ['#undef NEEDS_POLL',
                  '#define NEEDS_POLL() (e->stopped || e->halted || (e->pending_irq && '
                  '(psr_control & 16u) && e->pending_level > ((psr_control >> 8) & 15u) && CYC() >= e->last_tick))']
    if color_paths:
        lines += ['    int tick_extension;',
                  '#define COLOR_FITS(n, mask) (left >= (int)(n) || ('
                  '(tick_extension = tp_color_tick(e, until, event_cycle, left, n, '
                  '(uint32_t)(mask), (uint32_t)((uint64_t)(mask) >> 32), psr_control)) && '
                  '(event_cycle += tick_extension, left += tick_extension, true)))',
                  '#undef NEEDS_POLL',
                  '#define NEEDS_POLL() (e->stopped || e->halted || (e->pending_irq && '
                  '(psr_control & 16u) && e->pending_level > ((psr_control >> 8) & 15u) && CYC() >= e->last_tick))']
    if inline_lcd and any(local(pc) and any("WR8(" in item.code for item in by_pc[pc]) for pc in hot_bus):
        # lcd_data changes display state only. Keep the bus boundary visible to
        # pending interrupts, while a normal byte can proceed to its successor.
        lines += ['#undef HOT_WR8', '#define HOT_WR8(a,v) do { uint32_t dest = (a); \\',
                  '    if (dest == e->dev.lcd_data_addr) { e->pc = pc; e->cycles = CYC(); \\',
                  '        ++e->lcd_writes; lcd_data(e, (uint8_t)(v)); if (NEEDS_POLL()) bus_slow = true; \\',
                  '    } else { BUS_WR(dest, (uint8_t)(v), 1u, mem_write8); } } while (0)']
    if local_slots:
        lines.append('    if (e->ext_count) goto pending_delay;')
    else:
        lines.append('    if (e->ext_count) goto unknown;')
    lines += ['    goto ' + ('synchronize;' if owned_range is None else 'entry_dispatch;'),
              'synchronize:', '    SAVE();',
              f'    if (CYC() >= until || !{prepare}) return;',
              '    LOAD();',
              '    goto dispatch;',
              'transfer:', '    if (NEEDS_POLL()) goto synchronize;',
              'quiet_transfer:', '    if (left <= 0) goto synchronize;',
              '    pc &= 0x0fffffffu;',
              'dispatch:']
    if owned_range is not None:
        lines += [f'    if (pc - {constant(owned_range[0])} >= {owned_range[1] - owned_range[0]}u) goto finished;',
                  'entry_dispatch:']
    if compact_rom:
        lines.append('    if (left <= 0) goto synchronize;')
    switch_pc = '    switch (pc >> 1) {' if compact_rom else '    switch (pc) {'
    if compact_rom:
        lines.append('    if (pc & 1u) goto unknown;')
    share_slots = (share_calls and len(local_slots) >= 32
                   and all(pc in entries and len(by_pc[pc]) == 1 for pc in local_slots))
    if share_slots:
        lines.append('slot_lookup:')
    lines.append(switch_pc)

    def dispatch_cases(values_by_pc):
        for pc, values in values_by_pc.items():
            lines.append(f"    case {constant(pc >> 1 if compact_rom else pc)}:")
            if len(by_pc[pc]) == 1:
                lines.append(f"        goto {label(values[0])};")
            else:
                for item in values:
                    lines.append(f"        if ({code_test(item)}) goto {label(item)};")
                lines.append("        goto code_changed;")

    dispatch_cases(entries)
    lines += ['    default: goto ' + ('exact;' if exact_entries else 'unknown;'), '    }']
    if share_slots:
        # Pending delay slots may enter even with no cycles left. Test their
        # membership first, then use the same native switch as an ordinary PC.
        low, high = min(local_slots), max(local_slots)
        bitmap = [0] * ((high - low) // 64 + 1)
        for pc in local_slots:
            bit = (pc - low) >> 1
            bitmap[bit >> 5] |= 1 << (bit & 31)
        lines += ['pending_delay: {',
                  '    static const uint32_t valid[] = {' + ','.join(map(constant, bitmap)) + '};',
                  f'    uint32_t offset = pc - {constant(low)};',
                  f'    if ((pc & 1u) || offset > {high - low}u ||',
                  '        !(valid[offset >> 6] & (1u << ((offset >> 1) & 31)))) goto unknown;',
                  '    goto slot_lookup;', '}']
    elif local_slots:
        lines += ['pending_delay:']
        if compact_rom:
            lines.append('    if (pc & 1u) goto unknown;')
        lines.append(switch_pc)
        dispatch_cases({pc: slots[pc] for pc in local_slots})
        lines += ['    default: goto unknown;', '    }']

    if exact_entries:
        lines += ['exact:', '    if (left <= 0) goto synchronize;', '    switch (pc) {']
        step_sizes = set()
        for pc, (item, is_tail) in sorted(exact_entries.items()):
            cycles = len(item.words)
            lines.append(f"    case {constant(pc)}:")
            if not immutable(pc):
                lines.append(f"        if (!({code_test(item)})) goto code_changed;")
            if is_tail:
                if item.delayed and len(slots[item.next_pc]) == 1 and immutable(item.next_pc):
                    cycles += len(slots[item.next_pc][0].words)
                lines.append(f"        left -= {cycles};")
                if pc in comparisons:
                    lines.append(f"        branch_taken = {item.condition.replace('psr', 'flags')};")
                lines.append(f"        goto {tail_label(item)};")
            else:
                step_sizes.add(cycles)
                lines += instruction_lines(item, item.code, indent="        ")
                lines.append(f"        goto step_{cycles};")
        lines += ['    default: goto unknown;', '    }']
        for cycles in sorted(step_sizes):
            lines += [f'step_{cycles}:', f'    pc += {cycles * 2}u; left -= {cycles};',
                      '    goto exact;']

    for (code, cycles), items in compact_groups.items():
        for ins in items:
            lines.append(f"{label(ins)}: /* {ins.pc:08x} {' '.join(f'{w:04x}' for w in ins.words)} {ins.name} */")
        first = items[0]
        if BUS_ACCESS.search(code):
            body = effect(first, pc_advanced=True)
            lines += [f"    left -= {cycles}; pc += {2 * cycles}u;", "    " + split_psr(body),
                      "    goto compact_done;"]
        else:
            lines += ["    " + split_psr(code), f"    goto advance_{cycles};"]
    for cycles in sorted({cycles for code, cycles in compact_groups if not BUS_ACCESS.search(code)}):
        lines += [f"advance_{cycles}:", f"    left -= {cycles}; pc += {2 * cycles}u; goto compact_done;"]
    if compact_groups:
        lines += ["compact_done:"]
        if local_slots:
            lines += ["    if (e->ext_count) {",
                      "        int kind = e->ext_count; e->ext_count = 0;",
                      "        if (kind == 3) pc = POP();",
                      "        else if (kind == 2) { PUSH(pc); pc = e->ext_val[0]; }",
                      "        else if (kind == 1) pc = e->ext_val[0];",
                      "    }"]
        lines.append("    goto transfer;")

    sprite_starts = sprite_entries(pixel)
    for block in regular_blocks:
        first, item = block[0], block[-1]
        prefix_cycles = sum(len(instruction.words) for instruction in block[:-1])
        slot_options = slots[item.next_pc] if item.delayed else ()
        fixed_slot = len(slot_options) == 1 and immutable(slot_options[0].pc)
        cycles = prefix_cycles + len(item.words) + (len(slot_options[0].words) if fixed_slot else 0)
        entry = constant(first.pc)
        lines.append(f"{label(first)}:")
        if plus_color and first.pc == 0xc32bde:
            lines.extend(card_wait().splitlines())
        if pixel and first.pc == pixel[0]:
            lines.extend(pixel_reader(pixel, by_pc, ram_bits, block_code_test, go).splitlines())
        if first.pc in sprite_starts:
            lines.extend(sprite_entry(first.pc, sprite_starts[first.pc], pixel, by_pc, ram_bits, block_code_test, go).splitlines())
        if princess and first.pc in PRINCESS_SPANS:
            lines.extend(princess_blit(first.pc, by_pc, ram_bits, block_code_test, go).splitlines())
        bit = ram_bits.get(first.pc)
        scan = ram_scans.get(first.pc)
        arms = field_tests.get(first.pc)
        palette = palette_loops.get(first.pc)
        if bit is not None:
            word, mask = f"checks->valid[{bit // 32}]", constant(1 << (bit % 32))
        if scan and first.pc not in color_paths:
            lines += scan_lines(scan, word, mask)
        elif arms:
            lines += field_test_lines(arms, word, mask)
        elif palette:
            lines += palette_lines(palette, word, mask)
        if first.pc in color_paths:
            lines.extend(color_paths[first.pc].splitlines())
        if (first.pc in hot_bus and first.pc not in slots and first.words == (0x2474,)
                and (wait := input_wait(by_pc, first.pc, base, image_end))):
            addresses, period = wait
            samples = " | ".join(f"e->a0ram[{addr}]" for addr in addresses)
            # Only whole, read-only iterations fit here. The ordinary path
            # executes the remainder and observes an interrupt or a changed flag.
            lines += [f"    if (left >= {period} && (bus_ram = tp_ram_address(e, r7, 1u))",
                      f"            && !(*bus_ram & 0x20u) && !({samples})) {{",
                      f"        r4 = 0; r5 = {constant(addresses[-1])}; flags = 2u;",
                      f"        left %= {period};",
                      f"        if (!left) {{ pc = {entry}; goto synchronize; }}",
                      "    }"]
        if first.pc in ram_waits and first.pc not in slots:
            # Once a full iteration has set the result and flags, they stay
            # constant. Preserve the precise instruction at the next event.
            register, result, following = ram_waits[first.pc]
            lines += [f'    if (left >= 3 && (bus_ram = tp_ram_address(e, {register}, 4u))) {{',
                      '        unsigned consumed = tp_ram_wait(bus_ram, &value, &flags, (unsigned)left);',
                      f'        {result} = value;',
                      '        left -= (int32_t)consumed;',
                      f'        if (value) {{ {go(following)} }}',
                      f'        pc = {entry} + 2u * (consumed % 3u);',
                      '        goto synchronize;', '    }']
        if prefix_cycles:
            # An event can fall in the terminal instruction, which the
            # reference core completes atomically with its ext and slot.
            lines.append(f"    if (left <= {prefix_cycles}) {{ pc = {entry}; goto exact; }}")
        elif not compact_rom and first.pc in slots:
            lines.append(f"    if (left <= 0 && !e->ext_count) {{ pc = {entry}; goto synchronize; }}")
        elif not compact_rom:
            lines.append(f"    if (left <= 0) {{ pc = {entry}; goto synchronize; }}")
        if not immutable(first.pc) and len(by_pc[first.pc]) == 1:
            check = block_code_test(block) if prefix_cycles else code_test(first)
            failure = "exact" if prefix_cycles else "code_changed"
            if bit is None:
                lines.append(f"    if (!({check})) {{ pc = {entry}; goto {failure}; }}")
            else:
                lines += [f"    if (!({word} & {mask})) {{",
                          f"        if (!({check})) {{ pc = {entry}; goto {failure}; }}"]
                # A fused header's bit certifies every instruction it can run.
                if not scan and not arms and not palette and first.pc not in color_paths:
                    lines.append(f"        {word} |= {mask};")
                lines.append("    }")
        lines.append(f"    left -= {cycles};")
        for instruction, code in zip(block[:-1], prefix_code(block)):
            lines += instruction_lines(instruction, code)
        if item.pc in comparisons:
            lines.append(f"    branch_taken = {comparisons[item.pc]};")
        if len(block) > 1:
            lines.append(f"{tail_label(item)}:")
        if item.delayed:
            capture = ""
            if item.flow == "branch" and item.pc not in comparisons:
                capture = f"branch_taken = {item.condition.replace('psr', 'flags')};"
            elif item.flow != "return" and not isinstance(item.target, int):
                capture = f"branch_target = {item.target};"
            if item.flow in ("call", "return"):
                capture += " bus_slow = false;"
            lines += instruction_lines(item, capture)
            for slot in slot_options:
                if fixed_slot:
                    lines += instruction_lines(slot, effect(slot))
                    lines.append("    " + end_instruction(item, slot.next_pc, slot=slot))
                else:
                    lines.append(f"    if ({code_test(slot)}) {{")
                    lines.append(f"        left -= {len(slot.words)};")
                    lines += instruction_lines(slot, effect(slot), indent="        ")
                    lines.append("        " + end_instruction(item, slot.next_pc, slot=slot))
                    lines.append("    }")
            if not fixed_slot:
                lines.append(f"    pc = {constant(item.next_pc)}; goto code_changed;")
            continue
        lines += instruction_lines(item, effect(item))
        if item.pc in slots and item in slots[item.pc]:
            lines += ['    if (e->ext_count) {',
                      '        int kind = e->ext_count; e->ext_count = 0;',
                      f'        pc = {constant(item.next_pc)};',
                      '        if (kind == 3) pc = POP();',
                      '        else if (kind == 2) { PUSH(pc); pc = e->ext_val[0]; }',
                      '        else if (kind == 1) pc = e->ext_val[0];',
                      '        goto transfer;',
                      '    }']
        lines.append("    " + end_instruction(item, item.next_pc))

    lines += color_loop
    if shared_push:
        lines += ['push_return:', '    bus_slow = false; PUSH(pc); pc = branch_target; goto finished;']
    lines += ['unknown:', '    SAVE(); tp_fail(e, pc, TP_STOP_UNKNOWN_PC); return;']
    if has_code_checks or any(block[-1].delayed and not immutable(block[-1].next_pc) for block in local_blocks):
        lines += ['code_changed:', '    SAVE(); tp_fail(e, pc, TP_STOP_CODE_CHANGED); return;']
    if owned_range is not None:
        lines += ['finished:', '    SAVE(); return;']
    lines += ['#undef COLOR_FITS', '#undef SAVE', '#undef LOAD', '#undef RD8', '#undef RD16', '#undef RD32',
              '#undef WR8', '#undef WR16', '#undef WR32', '#undef PUSH', '#undef POP',
              '#undef BUS_RAM', '#undef BUS_SLOW', '#undef BUS_RD', '#undef BUS_WR',
              '#undef HOT_RD8', '#undef HOT_RD16', '#undef HOT_RD32', '#undef HOT_WR8', '#undef HOT_WR16',
              '#undef HOT_WR32', '#undef HOT_PUSH', '#undef HOT_POP',
              '#undef CYC', '#undef PSR', '#undef SET_PSR', '#undef NEEDS_POLL', '#undef POLL_TO', '#undef CHECKS', '}']
    if direct_state:
        lines += [f'#undef {register}' for register in REGISTERS if register not in local_state]
    return "\n".join(lines) + "\n"


def code_groups(by_pc, image, base, page_shift, grouping):
    """Keep known function entries separate within a bounded Xtensa jump span."""
    span = 1 << page_shift
    if grouping == "pages":
        return [(page * span, (page + 1) * span) for page in sorted({pc >> page_shift for pc in by_pc})]

    roots = {item.target for variants in by_pc.values() for item in variants
             if item.flow == "call" and isinstance(item.target, int)}
    vector_base = vector_offset(base)
    if 0 <= vector_base < len(image):
        roots.update(int.from_bytes(image[offset:offset + 4], "little")
                     for offset in range(vector_base, min(vector_base + 512, len(image) - 3), 4))

    ranges = []
    start = end = None
    for pc in by_pc:
        if start is None or pc in roots or pc >= start + span:
            if start is not None:
                ranges.append((start, end))
            start = pc
        end = pc + 2
    if start is not None:
        ranges.append((start, end))
    return ranges


def translation_layout(image, base, instructions, page_shift, dispatch_entries, grouping):
    by_pc = defaultdict(list)
    for instruction in sorted(instructions.values(), key=lambda i: (i.pc, i.words)):
        by_pc[instruction.pc].append(instruction)
    ranges = code_groups(by_pc, image, base, page_shift, grouping)
    pc_iterator = iter(by_pc)
    pc = next(pc_iterator, None)
    groups = {}
    for start, end in ranges:
        while pc is not None and pc < end:
            groups[pc] = start
            pc = next(pc_iterator, None)
    blocks, slots, interiors = block_plan(by_pc, base, base + len(image), groups, dispatch_entries)
    return (by_pc, blocks, slots, interiors), ranges


def ram_validation_bits(layout, pixel=None, extra=()):
    by_pc, blocks, _, _ = layout
    pages = defaultdict(list)
    for pc in (*pixel_pages(pixel), *sprite_entries(pixel), *extra):
        pages[pc >> RAM_CODE_PAGE_SHIFT].append(-pc)
    for block in blocks.values():
        pc = block[0].pc
        page = ram_code_page(block)
        if page is not None and len(by_pc[pc]) == 1:
            pages[page].append(pc)
    bits, offsets = {}, [0]
    video = RAM_WINDOWS[1][0] >> RAM_CODE_PAGE_SHIFT
    for page in (*range(32), *range(video, video + 20)):
        # Cap the dispatcher's stack use at 448 bytes of bits. Additional
        # blocks still validate their guest words on each entry.
        entries = sorted(pages[page])[:32 * (112 - offsets[-1])]
        for index, pc in enumerate(entries):
            bits[pc] = 32 * offsets[-1] + index
        offsets.append(offsets[-1] + (len(entries) + 31) // 32)
    return bits, offsets


def generate_project_files(image, base, instructions, page_shift=11, direct_state=True, *,
                           dispatch_entries=(), hot_bus=(), ram_waits=None, grouping="pages", cached_registers=None,
                           inline_lcd=False, scan_entries=None, field_entries=None, fuse_field_tests=False,
                           palette_entries=None, fuse_palette=False, rgb_triplets=True, fuse_ram_scans=True,
                           return_targets=None, compact_rom_pages=()):
    """Group native control flow within the target's local-branch range."""
    if page_shift not in (10, 11, 12, 13):
        raise ValueError("native function grouping requires 1, 2, 4 or 8 KiB original-code ranges")
    cached_registers = cached_registers or {}
    layout, ranges = translation_layout(image, base, instructions, page_shift, dispatch_entries, grouping)
    pixel = pixel_routine(image, base) if inline_lcd else None
    princess = bool(pixel and sha256(image).hexdigest() == PRINCESS_SPACY and page_shift == 11 and grouping == "pages")
    ram_bits, page_offsets = ram_validation_bits(layout, pixel, PRINCESS_SPANS if princess else ())
    # These paths describe one identified release. Other images, including
    # unrecognized 4 MiB dumps, keep the instruction-by-instruction fallback.
    plus_color = bool(plus_color_code(image, base)[1])
    if grouping == "pages" and page_shift == 11 and compact_rom_pages and drawing_library(image, base):
        ranges = combine_cold_pages(ranges, compact_rom_pages, page_shift)
    scans = find_ram_scans(layout[0], layout[2], ram_bits, hot_bus, RAM_CODE_PAGE_SHIFT) if fuse_ram_scans else {}
    tests = find_field_tests(layout[0], layout[2], ram_bits, set(hot_bus), RAM_CODE_PAGE_SHIFT) if fuse_field_tests else {}
    palettes = find_palette_loops(layout[0], layout[2], ram_bits, hot_bus, RAM_CODE_PAGE_SHIFT) if inline_lcd and fuse_palette else {}

    files = defaultdict(list)
    routing = defaultdict(list)
    for start, end in ranges:
        name = f"tp_code_{start:08x}"
        first_page = start >> page_shift
        pages = range(first_page, ((end - 1) >> page_shift) + 1)
        local_scans = {head: scan for head, scan in scans.items() if start <= head and scan.latch[-1].next_pc <= end}
        local_tests = {head: arms for head, arms in tests.items()
                       if head not in local_scans and start <= head and arms[-1][-1].next_pc <= end}
        local_palettes = {head: body for head, body in palettes.items() if start <= head and body[-1].next_pc <= end}
        if scan_entries is not None:
            scan_entries.update(local_scans)
        if field_entries is not None:
            field_entries.update(local_tests)
        if palette_entries is not None:
            palette_entries.update(local_palettes)
        files[f"pages/page_{first_page:06x}.c"].append(
            generate(image, base, instructions, name, (start, end), page_shift, direct_state,
                     layout=layout, hot_bus=hot_bus, ram_waits=ram_waits, ram_bits=ram_bits,
                     cached_register=cached_registers.get(first_page), inline_lcd=inline_lcd,
                     ram_scans=local_scans, field_tests=local_tests, palette_loops=local_palettes,
                     rgb_triplets=rgb_triplets, return_targets=return_targets,
                     plus_color=plus_color, pixel=pixel, princess=princess,
                     compact_rom=(start >= base and end <= base + len(image)
                                  and not (plus_color and start <= 0xc32bde < end)
                                  and all(p in compact_rom_pages for p in pages))))
        for page in pages:
            routing[page].append((name, end))

    sources = {path: "\n".join(parts) for path, parts in files.items()}
    lines = ['#include "native_ops.h"', '#include "native_profile.h"']
    arcade_poll = {
        PRINCESS_SPACY: 0x024c7f1c,
        "fd315af00f99b4acdf73a2b1670c9bdfdb5776c994ba7a03e853fd6688fc4d8c": 0x024c2ae4,
    }.get(sha256(image).hexdigest()) if base == 0x02000000 else None
    if arcade_poll not in layout[0]:
        arcade_poll = None
    if arcade_poll:
        if arcade_poll == 0x024c2ae4:
            lines.append('#define TP_ARCADE_15TH 1')
        lines.append('#include "princess_arcade_poll.h"')
    lines += [f'void tp_code_{start:08x}(Emu *e, uint64_t until, TpRamChecks *checks);' for start, _ in ranges]
    lines += ['void tp_native_run(Emu *e, uint64_t until)', '{']
    if ram_bits:
        lines += ['    static const uint8_t offsets[] = {' + ', '.join(map(str, page_offsets)) + '};',
                  f'    uint32_t valid[{page_offsets[-1]}] = {{0}};',
                  '    TpRamChecks state = {offsets, valid};',
                  '    TpRamChecks *checks = &state;']
    else:
        lines.append('    TpRamChecks *checks = 0;')
    prepare = 'tp_prepare_native(e, until, checks)' if ram_bits else 'tp_prepare(e, until)'
    lines += ['    while (!e->stopped && (e->cycles < until || e->ext_count)) {',
              f'        if (!e->ext_count && !{prepare}) return;',
              '#ifdef TP_PROFILE_NATIVE',
              '        TpNativeProfile *profile = tp_native_profile;',
              '        uint32_t sample = 0;',
              '        if (profile) {',
              f'            profile->region = e->pc < {constant(base)} ? TP_PROF_RAM : TP_PROF_ROM;',
              '            sample = tp_profile_clock();', '        }', '#endif',
              f'        switch (e->pc >> {page_shift}) {{']
    for page, destinations in routing.items():
        lines.append(f'        case {page}u:')
        if arcade_poll and page == arcade_poll >> page_shift:
            lines += [f'            if (e->pc == 0x{arcade_poll:08x}u && !e->ext_count && until - e->cycles >= 512u',
                      '                && arcade_replay(e, until, checks)) break;']
        for name, end in destinations[:-1]:
            lines.append(f'            if (e->pc < {constant(end)}) {{ {name}(e, until, checks); break; }}')
        lines.append(f'            {destinations[-1][0]}(e, until, checks); break;')
    lines += ['        default: tp_fail(e, e->pc, TP_STOP_UNKNOWN_PC); return;', '        }',
              '#ifdef TP_PROFILE_NATIVE', '        if (profile) {',
              '            tp_profile_record(profile, TP_PROF_GROUP, sample);',
              '            profile->region = TP_PROF_DISPATCH;', '        }', '#endif', '    }', '}']
    sources["game.c"] = "\n".join(lines) + "\n"
    return sources

