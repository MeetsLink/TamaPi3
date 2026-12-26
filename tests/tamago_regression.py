"""Run without a reference emulator. Usage: python3 tests/tamago_regression.py ROM [FIGURES]."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from converter.profiles import TAMAGO_IDENTITY


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("rom", type=Path)
    parser.add_argument("figures", type=Path, nargs="?")
    args = parser.parse_args()
    rom = args.rom.resolve()
    image = rom.read_bytes()
    if hashlib.sha256(image).hexdigest() != TAMAGO_IDENTITY:
        parser.error("golden traces require the verified 640 KiB image")
    with TemporaryDirectory(prefix="tamapi-go-") as folder:
        tmp = Path(folder)
        flags = [os.environ.get("CC", "gcc"), "-std=gnu17", "-O3", "-fno-jump-tables", "-Wno-attributes",
                 "-Iinclude", "-Ithird_party/paramix/core"]

        def module(relative):
            obj = tmp / f"interpreter-{relative}.o"
            subprocess.run([*flags, f"-DTG_RELATIVE_DISPATCH={relative}", "-c",
                            "runtime/tamago_module.c", "-o", obj], cwd=ROOT, check=True)
            return [obj]

        objects = module(1)

        def test(name, inputs, sources=(), shared=objects):
            exe = tmp / (name + (".exe" if os.name == "nt" else ""))
            subprocess.run([*flags, *shared, *sources, "tests/" + name + ".c", "-o", exe],
                           check=True, cwd=ROOT)
            subprocess.run([exe, rom, *inputs], cwd=tmp, check=True)

        test("tamago_interpreter", [])
        test("tamago_interpreter", [], shared=module(0))
        left, right = tmp / "left", tmp / "right"
        left.mkdir()
        right.mkdir()
        test("tamago_session", [TAMAGO_IDENTITY, left, right],
             [*(f"runtime/{n}.c" for n in ("session", "native_bus", "native_wait", "device", "pcm", "flash_seed")),
              "tools/discovery_entry.c"])
        if args.figures:
            files = sorted(f.resolve() for f in args.figures.iterdir() if f.suffix.lower() in (".bin", ".rom"))
            if not files:
                parser.error("no figure dumps found")
            test("tamago_figures", files, shared=[*(ROOT / "cleanroom/tamago/implementation").glob("*.c")])


if __name__ == "__main__":
    main()
