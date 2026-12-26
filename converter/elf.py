"""Read the exact ELF image sent to the ESP32-S3 loader."""
import struct


HOST_SYMBOLS = frozenset({"mem_read8", "mem_read16", "mem_read32", "mem_write8", "mem_write16", "mem_write32", "tp_prepare", "tp_fail", "tc_ovl_evict", "tc_big_erase", "memcpy", "memset", "memcmp"})


def inspect_elf(data):
    if len(data) < 52:
        raise ValueError("ELF header is truncated")
    header = struct.unpack_from("<16sHHIIIIIHHHHHH", data)
    identity, kind, machine = header[:3]
    if identity[:7] != b"\x7fELF\x01\x01\x01" or kind != 3 or machine != 94:
        raise ValueError("module requires little-endian ELF32 Xtensa ET_DYN")
    entry, table, stride, count, name_table = header[4], header[6], header[11], header[12], header[13]
    if stride != 40 or not 0 < count <= 4096 or name_table >= count or table + stride * count > len(data):
        raise ValueError("invalid ELF section table")
    sections = [struct.unpack_from("<10I", data, table + index * stride) for index in range(count)]

    def contents(section):
        offset, size = section[4:6]
        if offset + size > len(data):
            raise ValueError("ELF section extends beyond file")
        return data[offset:offset + size]

    def string(table_bytes, offset):
        if offset >= len(table_bytes):
            raise ValueError("ELF string offset exceeds table")
        end = table_bytes.find(b"\0", offset)
        if end < 0:
            raise ValueError("unterminated ELF string")
        return table_bytes[offset:end].decode("ascii")

    names = contents(sections[name_table])
    memory = []
    imports = set()
    relocations = set()
    for section in sections:
        name = string(names, section[0])
        if section[2] & 2:
            memory.append({"name": name, "bytes": section[5], "address": section[3], "executable": bool(section[2] & 4)})
        if section[1] in (2, 11):
            if section[6] >= count or section[9] != 16 or section[5] % 16:
                raise ValueError("invalid ELF symbol table")
            symbols = contents(section)
            strings = contents(sections[section[6]])
            for offset in range(0, len(symbols), 16):
                symbol = struct.unpack_from("<IIIBBH", symbols, offset)
                if symbol[5] == 0 and symbol[0]:
                    imports.add(string(strings, symbol[0]))
        if section[1] in (4, 9):
            expected = 12 if section[1] == 4 else 8
            if section[9] != expected or section[5] % expected:
                raise ValueError("invalid ELF relocation table")
            raw = contents(section)
            for offset in range(0, len(raw), expected):
                relocations.add(struct.unpack_from("<II", raw, offset)[1] & 255)
    unsupported = imports - HOST_SYMBOLS
    if unsupported:
        raise ValueError("module imports unavailable host symbols: " + ", ".join(sorted(unsupported)))
    executable = [section for section in memory if section["executable"]]
    if not any(section["address"] <= entry < section["address"] + section["bytes"] for section in executable):
        raise ValueError("ELF entry is outside executable sections")
    return {"entry": entry, "sections": memory, "allocated_section_bytes": sum(s["bytes"] for s in memory),
            "imports": sorted(imports), "relocation_types": sorted(relocations), "file_bytes": len(data)}
