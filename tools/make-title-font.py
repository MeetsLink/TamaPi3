"""Extract native 16px model titles from ShanWeiZhouHei 16 v1.0.0 (freetype-py)."""

import argparse
import hashlib
from itertools import chain
from pathlib import Path
import struct

import freetype as ft

SOURCE_SHA256 = "3a7e5d870c2669de0a1878d21f731d279429234b1ae1565a457bad7bf482886d"
OUTPUT = Path(__file__).resolve().parents[1] / "firmware/main/title_font.bin"


def glyph(face, cp, advance):
    face.load_char(cp, ft.FT_LOAD_DEFAULT)
    slot = face.glyph
    bitmap = slot.bitmap
    if (slot.format, bitmap.pixel_mode, bitmap.width, bitmap.rows, bitmap.pitch,
            slot.bitmap_left, slot.bitmap_top, slot.advance.x) != (
            ft.FT_GLYPH_FORMAT_BITMAP, ft.FT_PIXEL_MODE_MONO, 7 if advance == 8 else 16,
            16, advance // 8, 0, 14, advance * 64):
        raise ValueError(f"Unexpected bitmap metrics at U+{cp:04X}")
    return bytes(bitmap.buffer)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ttf", type=Path)
    args = parser.parse_args()
    if hashlib.sha256(args.ttf.read_bytes()).hexdigest() != SOURCE_SHA256:
        parser.error("Expected ShanWeiZhouHei-16.ttf from the author's v1.0.0 release")
    face = ft.Face(str(args.ttf))
    face.select_size(0)
    # Fixed ASCII table, then sorted records of a UTF-16 code unit and 32 bitmap bytes.
    data = bytearray()
    for cp in range(32, 127):
        data.extend(glyph(face, cp, 8))
    for cp in chain(range(0x3000, 0x3100), range(0x4E00, 0xA000)):
        if face.get_char_index(cp):
            data.extend(struct.pack("<H", cp))
            data.extend(glyph(face, cp, 16))
    OUTPUT.write_bytes(data)
    print(f"{OUTPUT.name}: 95 ASCII, {(len(data) - 95 * 16) // 34} wide, {len(data)} bytes")


if __name__ == "__main__":
    main()
