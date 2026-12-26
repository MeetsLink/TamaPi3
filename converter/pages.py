"""Integrity indexes for the exact original ROM and precompiled ELF bytes."""
import hashlib
import struct

PAGE_BYTES = 65536
HEADER = struct.Struct("<4sIII32s")


def make_index(data):
    if not 0 < len(data) <= 16 * 1024 * 1024:
        raise ValueError("indexed file must contain 1..16777216 bytes")
    return HEADER.pack(b"TPGH", 1, PAGE_BYTES, len(data), hashlib.sha256(data).digest()) + b"".join(
        hashlib.sha256(data[offset:offset + PAGE_BYTES]).digest()
        for offset in range(0, len(data), PAGE_BYTES))
