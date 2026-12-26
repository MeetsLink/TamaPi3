"""Recognize hot RAM drawing loops whose observable exits can be preserved."""
from dataclasses import dataclass
import re

from .isa import Instruction


LOAD = re.compile(r"address = (r\d+|sp) \+ UINT32_C\(0x([0-9a-f]+)\); (r\d+) = RD(8|16|32)\(address\);")
SIGNED_LOAD = re.compile(r"address = (r\d+|sp) \+ UINT32_C\(0x([0-9a-f]+)\); (r\d+) = tp_sign\(RD(8|16)\(address\), \4\);")
SCALAR = re.compile(r"(?:r\d+ = |\(void\)tp_sub\()")


@dataclass
class RamScan:
    prefix: tuple[Instruction, ...]
    latch: tuple[Instruction, ...]
    spans: dict[str, int]


def sprite_rectangle(scan):
    """Match the 16-byte Plus Color/iD L and 20-byte 4U sprite hit tests."""
    prefix = scan.prefix
    # recognize() has already proved all forward branches share the latch,
    # and the single backwards branch returns here. Ignore displacements only.
    def words(items):
        return tuple(w & 0xff00 if ins.flow == "branch" else w for ins in items for w in ins.words)

    if words(scan.latch) == (0x6414, 0xa941, 0x6801, 0x0b00, 0x2e14) and words(prefix) == (
            0x8c44, 0x2e40, 0xc00d, 0x6ec5, 0x2250, 0x3002, 0x6802, 0x1900, 0x2e14,
            0xc006, 0x2c04, 0x2e35, 0x2645, 0xa958, 0x6808, 0x0d00, 0x2e14,
            0xc009, 0x2404, 0x2a84, 0x0f00, 0x2e14,
            0xc004, 0x2c04, 0x5005, 0x2645, 0xa957, 0x6807, 0x0d00, 0x2e14,
            0xc008, 0x2404, 0x2a74, 0x0f00, 0x2e14):
        return 0x36c, True, 16

    idl = words(scan.latch) == (0x6414, 0xa941, 0x6801, 0x0b00, 0x2e14)
    pos = 2 if idl else 3
    literal = re.fullmatch(r"r5 = UINT32_C\(0x([0-9a-f]+)\);", prefix[pos].code) if len(prefix) > pos else None
    if not literal or len(prefix[pos].words) != 2 or int(literal[1], 16) + 16 > 0x8000:
        return None
    if not idl and words(scan.latch) != (0x6414, 0xa941, 0x6801, 0x0b00, 0x6d44):
        return None
    for stack in (True, False):
        expected = (
            *((0x8c44,) if idl else (0xa241, 0xa424)), 0x2e40, *prefix[pos].words, 0x2250,
            0x3002 if stack else 0x3004, 0x6802 if stack else 0x6804, 0x1900, 0x2e14,
            0xc00c if idl else 0xc00e, 0x2c03 if stack else 0x2c05, 0x2e34 if stack else 0x2e54,
            0xc100, 0x7004, 0x6804, 0x1900 if stack else 0x1b00, 0x2e14,
            0xc006, 0x2c04, 0x5015 if stack else 0x2e26, 0x2645 if stack else 0x2646,
            0xa958 if stack else 0xa968, 0x6808, 0x0d00, 0x2e14,
            0xc009, 0x2404, 0x2a84, 0x0f00, 0x2e14,
            0xc004, 0x2c04, 0x5005 if stack else 0x2e36, 0x2645 if stack else 0x2646,
            0xa957 if stack else 0xa967, 0x6807, 0x0d00, 0x2e14,
            0xc008, 0x2404, 0x2a74, 0x0f00, 0x2e14,
        )
        if words(prefix) == expected:
            if idl:
                return int(literal[1], 16), stack, 16
            return int(literal[1], 16), stack
    return None


def input_wait(by_pc, head, rom_start, rom_end):
    """Follow the taken edges of the 4U ROM's four idle input tests."""
    pc = head
    period = 0

    def take():
        nonlocal pc, period
        items = by_pc.get(pc, ())
        if len(items) != 1 or not rom_start <= pc < items[0].next_pc <= rom_end:
            return None
        item = items[0]
        pc = item.next_pc
        period += len(item.words)
        return item

    def match(words):
        item = take()
        return item is not None and tuple(item.words) == words

    def on_zero():
        nonlocal pc
        branch = take()
        if (not branch or branch.flow != "branch" or branch.delayed or branch.condition != "(psr & 2u)"
                or not isinstance(branch.target, int)):
            return False
        pc = branch.target
        return True

    if not (match((0x2474,)) and match((0xc000, 0x7204)) and match((0x6804,)) and on_zero()):
        return None
    addresses = []
    for _ in range(3):
        # Each arm loads an absolute A0RAM address into r5, reads its byte,
        # zero-extends r4, compares with zero, then branches without a slot.
        literal = take()
        addr = literal and re.fullmatch(r"r5 = UINT32_C\(0x([0-9a-f]+)\);", literal.code)
        if not addr or int(addr[1], 16) >= 0x8000:
            return None
        addresses.append(int(addr[1], 16))
        if not (match((0x2454,)) and match((0xa544,)) and match((0x6804,)) and on_zero()):
            return None
    return (addresses, period) if pc == head else None


def scalar(item):
    return (item.flow == "next" and item.name in {"ld.w", "ld.extend", "sll", "add", "sub", "and", "cmp"}
            and SCALAR.match(item.code) and item.code.count(";") == 1 and not item.changes_interrupt_mask)


def recognize(items, back, hot_bus):
    head = back.target
    seq = []
    pc = head
    reject = None
    prefix_end = rejects = 0
    while pc < (reject if reject is not None else back.pc):
        item = items.get(pc)
        if not item:
            break
        # 4U indexes drawing records with a halfword product in ALR. Both
        # instructions only touch CPU registers, including on a probe fallback.
        if (scalar(item) or LOAD.fullmatch(item.code) or item.name == "mlt.h"
                or (item.name == "ld.special" and re.fullmatch(r"r\d+ = alr;", item.code))):
            seq.append(item)
        elif item.flow == "branch" and item.delayed and isinstance(item.target, int):
            slot = items.get(item.next_pc)
            if (not slot or not scalar(slot) or not pc < item.target <= back.pc
                    or reject is not None and item.target != reject):
                break
            reject = item.target
            seq.extend((item, slot))
            prefix_end = len(seq)
            rejects += 1
        else:
            break
        pc = seq[-1].next_pc
    if rejects < 2:
        return None
    prefix = seq[:prefix_end]
    # A failed ordinary-RAM probe resumes at the load. Starting at that same
    # load would reenter this optimization without consuming an instruction.
    if prefix[-1].next_pc > reject or LOAD.fullmatch(prefix[0].code):
        return None
    latch = []
    pc = reject
    while pc < back.pc:
        item = items.get(pc)
        if not item or not scalar(item):
            return None
        latch.append(item)
        pc = item.next_pc
    slot = items.get(back.next_pc)
    if pc != back.pc or not slot or not scalar(slot):
        return None
    latch.extend((back, slot))

    # A successful check of a base register covers all its subsequent reads in
    # this iteration. A write to that register would invalidate this proof.
    spans = {}
    hot_reads = 0
    for item in prefix:
        load = LOAD.fullmatch(item.code)
        if load:
            base, offset, dest, bits = load.groups()
            extent = int(offset, 16) + int(bits) // 8
            if extent > 64:
                return None
            spans[base] = max(spans.get(base, 0), extent)
            hot_reads += item.pc in hot_bus
        else:
            dest = item.code.partition(" = ")[0]
        if dest in spans:
            return None
    return RamScan(tuple(prefix), tuple(latch), spans) if hot_reads >= 2 else None


def find_ram_scans(by_pc, slots, ram_bits, hot_bus, page_shift):
    items = {pc: values[0] for pc, values in by_pc.items() if len(values) == 1 and 0 <= pc < 0x8000}
    scans = {}
    for back in items.values():
        head = back.target
        if (back.flow != "branch" or not back.delayed or head not in ram_bits or head in slots
                or not 0 < back.pc - head <= 256 or head in scans):
            continue
        scan = recognize(items, back, hot_bus)
        if scan and head >> page_shift == (scan.latch[-1].next_pc - 1) >> page_shift:
            scans[head] = scan
    return scans


def find_field_tests(by_pc, slots, ram_bits, hot_bus, page_shift):
    """Find forward branches which repeatedly test the same ordinary RAM field."""
    tests = {}
    covered = set()
    unique = {pc: v[0] for pc, v in by_pc.items() if len(v) == 1 and 0 <= pc < 0x8000}
    for head in sorted(hot_bus & ram_bits.keys()):
        if head in covered or head in slots or head not in unique:
            continue
        pc = head
        arms = []
        field = None
        while pc in unique and pc in hot_bus and pc - head <= 128:
            first = unique[pc]
            load = LOAD.fullmatch(first.code) or SIGNED_LOAD.fullmatch(first.code)
            if not load:
                break
            base, offset, dest, bits = load.groups()
            if base == dest or field is not None and field != (base, offset, bits):
                break
            field = (base, offset, bits)
            arm = [first]
            following = unique.get(first.next_pc)
            while (following and len(arm) < 7 and scalar(following)
                   and not following.code.startswith(base + " = ")):
                arm.append(following)
                following = unique.get(following.next_pc)
            if (not following or following.flow != "branch" or not isinstance(following.target, int)
                    or following.target <= following.next_pc):
                break
            arm.append(following)
            if following.delayed:
                slot = unique.get(following.next_pc)
                if not slot or not scalar(slot) or slot.code.startswith(base + " = "):
                    break
                arm.append(slot)
            if (arm[-1].next_pc - 1) >> page_shift != head >> page_shift or following.target < arm[-1].next_pc:
                break
            arms.append(tuple(arm))
            pc = following.target
        if len(arms) >= 3:
            tests[head] = arms
            covered.update(arm[0].pc for arm in arms)
    return tests


# Indexed pixel, then three byte-wide palette planes written to one port.
# The fixed register allocation and final unsigned delayed branch are part of
# the contract of the specialized emitter. Match the words at any address.
PALETTE_WORDS = (
    0x22d4, 0x2445, 0x2e54, 0x22c4, 0x2444, 0x3474,
    0x2e54, 0x22b4, 0x2444, 0x3474, 0x2295, 0x2454, 0x3474,
    0x2e64, 0x6014, 0xad46, 0x2a86, 0x15ef, 0x2e64,
)


def find_palette_loops(by_pc, slots, ram_bits, hot_bus, page_shift):
    loops = {}
    for head in ram_bits:
        last = head + 2 * len(PALETTE_WORDS) - 1
        if head in slots or head >> page_shift != last >> page_shift or head + 10 not in hot_bus:
            continue
        body = []
        for i, word in enumerate(PALETTE_WORDS):
            variants = by_pc.get(head + i * 2, ())
            if len(variants) != 1 or variants[0].words != (word,):
                break
            body.append(variants[0])
        if len(body) == len(PALETTE_WORDS):
            loops[head] = body
    return loops
