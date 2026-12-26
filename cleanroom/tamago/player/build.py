"""Build a self-contained local HTML player. Requires Python 3 and Clang + wasm-ld."""
from pathlib import Path
import argparse
import base64
import os
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-o", "--output", type=Path, default=HERE / "out" / "Tama-Go.html")
    parser.add_argument("--clang", default=os.environ.get("CLANG", "clang"))
    args = parser.parse_args()
    # Explicit source allowlist. Never include the reference, game data, or tests.
    src = sorted((ROOT / "implementation").glob("*.c"))
    with tempfile.TemporaryDirectory() as scratch:
        wasm = Path(scratch) / "machine.wasm"
        subprocess.run([args.clang, "--target=wasm32", "-std=c11", "-O3",
                        "-ffreestanding", "-nostdlib", "-fno-builtin",
                        "-I", HERE / "include", "-I", ROOT / "interface",
                        "-fvisibility=hidden", "-Wl,--no-entry,--export-dynamic,--export-memory,--strip-all",
                        *src, HERE / "bridge.c", "-o", wasm], check=True)
        binary = wasm.read_bytes()
    page = (HERE / "index.html").read_text(encoding="utf8")
    page = page.replace("__ENGINE__", base64.b64encode(binary).decode("ascii"))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(page, encoding="utf-8")
    print(f"{args.output.name}: {len(binary)} byte engine, {args.output.stat().st_size} byte player")


if __name__ == "__main__":
    main()
