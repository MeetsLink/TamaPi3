"""Validate an interpreter using stored digests or an explicit observation source."""

import argparse
import hashlib
import os
import pathlib
import signal
import subprocess
import sys
import tempfile


HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[2] if HERE.parents[1].name == "cleanroom" else HERE.parent
WORK = ROOT / "build/experiments/clean-verify"
PROFILES = {"boot": 10000, "keys": 65000, "figures": 80000, "long": 600000}
LONG_SEEDS = (128339, 191990, 20261224)
RECORD = 6770


def stimulus(profile, length, seed):
    """One (keys, chip) byte pair per millisecond. No recording or ROM required."""
    events = bytearray(length * 2)
    if profile == "boot":
        return events
    # Begin with single presses to get past the initial configuration pages.
    t = 1600
    for mask in (2, 2, 1, 2, 1, 2, 2, 1, 2, 1, 2, 2, 2, 1, 2, 2, 1, 2, 2, 2):
        end = min(length, t + 120)
        if end <= t:
            break
        events[t * 2 : end * 2 : 2] = bytes([mask]) * (end - t)
        t += 960

    # Alternate varied holds and releases. Include chords and long idle windows.
    state = seed & 0xFFFFFFFF
    t = 26000
    while t < length:
        state = (1664525 * state + 1013904223) & 0xFFFFFFFF
        mask = (1, 2, 4, 2, 3, 5, 6, 7, 1, 2, 4, 0)[state % 12]
        end = min(length, t + 30 + (state >> 16) % 400)
        events[t * 2 : end * 2 : 2] = bytes([mask]) * (end - t)
        t = end + (3000 if mask == 0 else 75 + (state >> 8) % 425)

    if profile in ("figures", "long"):
        for i, start in enumerate(range(3037, length, 6074)):
            end = min(length, start + 3037)
            events[start * 2 + 1 : end * 2 : 2] = bytes([3 + i % 12]) * (end - start)
    return events


def compile_test(library, name, output):
    cmd = [
        os.environ.get("CC", "cc"), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-I", HERE.parent / "interface", HERE / f"{name}.c", library, "-lm", "-o", output,
    ]
    if library.suffix == ".so":
        cmd.extend(["-Wl,-rpath," + str(library.parent)])
    subprocess.run(cmd, check=True)


def signatures(cmd, duration):
    """Hash each second of complete, normalized observations from one process."""
    result = []
    with subprocess.Popen(cmd, stdout=subprocess.PIPE) as child:
        try:
            for start in range(0, duration, 1000):
                n = min(duration - start, 1000)
                block = bytearray(child.stdout.read(n * RECORD))
                if len(block) != n * RECORD:
                    raise ValueError(f"truncated stream near ms={start + len(block) // RECORD + 1}")
                for offset in range(14, len(block), RECORD):
                    block[offset] &= 0xCF
                result.append(hashlib.sha256(block).hexdigest())
            if child.stdout.read(1):
                raise ValueError("excess observations")
            if child.wait():
                raise ValueError(f"producer exited with status {child.returncode}")
        finally:
            child.stdout.close()
            if child.poll() is None:
                child.terminate()
    return result


def run(args, tmp):
    if args.input:
        data = args.input.read_bytes()
        label = args.input.name
    else:
        length = args.ms if args.ms is not None else PROFILES[args.profile]
        if length < 1:
            raise ValueError("--ms must be positive")
        data = stimulus(args.profile, length, args.seed)
        label = f"{args.profile} seed={args.seed}"
    if not data or len(data) % 2:
        raise ValueError("expected a nonempty stream of (keys, chip) pairs")
    if any(k > 7 for k in data[::2]) or set(data[1::2]) - {0, *range(3, 15)}:
        raise ValueError("keys must be 0..7 and chip IDs must be 0 or 3..14")
    print(f"{label} duration={len(data) // 2}ms", flush=True)
    if args.emit_input:
        args.emit_input.write_bytes(data)
        return 0
    input_path = tmp / "keys.bin"
    input_path.write_bytes(data)
    if args.reference:
        ref_cmd = [args.reference.resolve(strict=True), input_path, "-", args.rom, args.figures]
    if args.record_digest:
        hashes = signatures(ref_cmd, len(data) // 2)
        args.record_digest.write_text("\n".join(hashes) + "\n", encoding="ascii")
        return 0
    if not args.library:
        raise ValueError("supply a candidate .a or .so")
    candidate = tmp / "replay"
    compile_test(args.library.resolve(strict=True), "replay", candidate)
    cmd = [candidate, input_path, args.rom, args.figures]
    if args.standalone:
        name = args.profile
        if name == "long" and args.seed != LONG_SEEDS[0]:
            name += f"-{args.seed}"
        path = HERE / "checksums" / f"{name}.sha256"
        expected = path.read_text(encoding="ascii").splitlines()
        got = signatures(cmd + ["--capture"], len(data) // 2)
        if len(got) != len(expected):
            raise ValueError("incorrect checksum count")
        for i, (a, b) in enumerate(zip(expected, got)):
            if a != b:
                print(f"FAIL ms={i * 1000 + 1}..{(i+1) * 1000} ref={a} got={b}", file=sys.stderr)
                return 1
        print(f"MATCH {len(got)} independent 1-second digests")
        return 0
    if args.trace:
        with args.trace.open("rb") as reference:
            return subprocess.run(cmd, stdin=reference).returncode
    with subprocess.Popen(ref_cmd, stdout=subprocess.PIPE) as reference:
        try:
            result = subprocess.run(cmd, stdin=reference.stdout)
        finally:
            reference.stdout.close()
            if sys.exc_info()[0] is not None and reference.poll() is None:
                reference.terminate()
        status = reference.wait()
        if status and status != -signal.SIGPIPE:
            print(f"reference exited with status {status}", file=sys.stderr)
        return result.returncode or (2 if status else 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", nargs="?", type=pathlib.Path)
    ref = parser.add_mutually_exclusive_group()
    ref.add_argument("--reference", type=pathlib.Path, help="external observation producer")
    ref.add_argument("--trace", type=pathlib.Path, help="existing uncompressed reference stream")
    ref.add_argument("--standalone", action="store_true", help="verify using stored checksums (default)")
    parser.add_argument("--record-digest", type=pathlib.Path,
                        help="write one SHA-256 per second from the external reference")
    parser.add_argument("--rom", type=pathlib.Path, default=ROOT / "roms/tamago.bin")
    parser.add_argument("--figures", type=pathlib.Path, default=ROOT / "roms/tama_go/figures rom")
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--input", type=pathlib.Path, help="custom (keys, chip) byte pairs")
    source.add_argument("--profile", choices=PROFILES, default="boot")
    parser.add_argument("--ms", type=int, help="duration of a generated profile")
    parser.add_argument("--seed", type=int, help="default 377, or 128339 for long")
    parser.add_argument("--emit-input", type=pathlib.Path, help="only write a new input file")
    args = parser.parse_args()
    seeds = LONG_SEEDS if args.profile == "long" else (377,)
    if args.seed is None:
        args.seed = seeds[0]
    if args.input and args.ms is not None:
        parser.error("--ms applies to generated profiles only")
    if args.record_digest and (args.library or not args.reference or args.emit_input):
        parser.error("--record-digest requires --reference PATH without a candidate")
    if not (args.emit_input or args.reference or args.trace):
        args.standalone = True
    if args.standalone and (args.seed not in seeds or args.input or args.ms is not None or
                            args.emit_input):
        parser.error(f"{args.profile} checksums require the default duration and a seed from {seeds}")
    try:
        WORK.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=WORK) as tmp:
            return run(args, pathlib.Path(tmp))
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        print(error, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
