"""Build a catalog and raw SPI data from user-supplied Gotchi Figure dumps."""
import re
import struct
from hashlib import sha256

FIGURES_FILE = "figures.dat"
MAX_FIGURES = 24
MAX_FIGURE_BYTES = 512 * 1024
HEADER = struct.Struct("<4sI")
ENTRY = struct.Struct("<II24s32s")


def collect_figures(rom, directory=None):
    if directory is None:
        candidates = (rom.parent / "figures rom", rom.parent / "tama_go" / "figures rom")
        directory = next((path for path in candidates if path.is_dir()), None)
        if directory is None:
            return None
    if not directory.is_dir():
        raise ValueError(f"Figure directory not found: {directory}")
    images = {}
    for path in sorted(directory.iterdir()):
        if not path.is_file() or path.suffix.lower() not in (".bin", ".rom"):
            continue
        if not 0x40 <= path.stat().st_size <= MAX_FIGURE_BYTES:
            raise ValueError(f"Invalid Gotchi Figure size: {path.name}")
        data = path.read_bytes()
        number = data[0x14]
        if data[1:3] != b"\xaa\x55" or data[0x11:0x13] != b"\xaa\x55" or not number:
            raise ValueError(f"Invalid Gotchi Figure signature: {path.name}")
        if number in images:
            raise ValueError(f"Duplicate Gotchi Figure ID {number}: {path.name}")
        name = re.sub(r"^\(\d+\)_Tama-Go_", "", path.stem)
        name = re.sub(r"[^a-zA-Z0-9 -]", " ", name).strip()
        if not name:
            name = f"Figure {number}"
        images[number] = (name[:23].encode("ascii"), data)
    if not 0 < len(images) <= MAX_FIGURES:
        raise ValueError(f"Expected 1 to {MAX_FIGURES} Gotchi Figure dumps in {directory}")
    ordered = sorted(images.items())
    catalog = HEADER.pack(b"TPF1", len(ordered)) + b"".join(
        ENTRY.pack(number, len(data), name, sha256(data).digest()) for number, (name, data) in ordered)
    return catalog + b"".join(data for _, (_, data) in ordered), sha256(catalog).hexdigest()
