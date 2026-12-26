"""Package CRC-verified original-device Flash blocks without changing the ROM."""
import hashlib
import json
import struct
import zlib


def make_flash_seed(directory, identity):
    manifest = json.loads((directory / "manifest.json").read_text())
    if manifest.get("format") != 1 or manifest.get("rom_sha256") != identity:
        raise ValueError("Flash backup belongs to a different original firmware")
    blocks = manifest.get("blocks")
    if not isinstance(blocks, list) or not 1 <= len(blocks) <= 128:
        raise ValueError("Flash backup must contain 1..128 original blocks")
    result = bytearray(struct.pack("<4sII64s", b"TPFS", 1, len(blocks), identity.encode("ascii")))
    seen = set()
    for block in blocks:
        index = block.get("index")
        if type(index) is not int or not 0 <= index < 128 or index in seen:
            raise ValueError("invalid or repeated Flash block index")
        seen.add(index)
        path = directory / block["file"]
        data = path.read_bytes()
        if len(data) != 65536 or hashlib.sha256(data).hexdigest() != block.get("sha256"):
            raise ValueError(f"original Flash backup block checksum mismatch: {path}")
        encoded_index = struct.pack("<I", index)
        result.extend(encoded_index + struct.pack("<I", zlib.crc32(data, zlib.crc32(encoded_index))) + data)
    return bytes(result)
