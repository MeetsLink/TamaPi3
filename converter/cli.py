"""Build game packages for user-supplied original firmware."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import site
import threading
from tempfile import TemporaryDirectory
from concurrent.futures import ThreadPoolExecutor
from .generate import bounded_dispatch_table, pointer_table, record_callback_tables
from .isa import DecodeError
from .elf import inspect_elf
from .translation import translate_project
from .pages import make_index
from .menu import (
    idl_choice_tables, idl_selector_callbacks, initialized_callback_tables, t4u_submenu_tables,
)
from .profiles import (
    IDL_BASE, KNOWN_IMAGES, PLUS_COLOR_BASE, PLUS_COLOR_BYTES, TAMAGO_BYTES, TAMAGO_IDENTITY,
    confirmed_menu_callbacks, machine_profile, s1c33_reset,
)
from .replay import read_replay
from .flash import make_flash_seed
from .figures import FIGURES_FILE, collect_figures

SOURCE_ROOT = Path(__file__).resolve().parent.parent
ROOT = next((root for root in (SOURCE_ROOT, Path(sys.prefix) / "share/tamapi3", Path(site.USER_BASE) / "share/tamapi3")
             if (root / "include/native_runtime.h").is_file()), SOURCE_ROOT)
CORE = ROOT / "third_party/paramix/core"
INCLUDES = ["-I" + str(ROOT / "include"), "-I" + str(CORE)]
BASE = IDL_BASE
ESP32S3_PSRAM_BYTES = 8 * 1024 * 1024


def run(command, **options):
    options.setdefault("capture_output", True)
    result = subprocess.run([str(x) for x in command], check=True, text=True, **options)
    return result.stdout


def link_objects(compiler, objects, destination, flags=(), libraries=()):
    if os.name != "nt":
        run([compiler, *flags, *objects, *libraries, "-o", destination])
        return
    # Larger ROMs exceed CreateProcess's command line limit. Forward slashes
    # in the response file work with both the MinGW Clang and Xtensa GCC drivers.
    with TemporaryDirectory(dir=destination.parent) as directory:
        response = Path(directory) / "objects.rsp"
        response.write_text("".join(f'"{obj.as_posix()}"\n' for obj in objects), encoding="utf-8")
        run([compiler, *flags, "@" + str(response), *libraries, "-o", destination])


def compiler_for(target):
    if target == "host":
        compiler = os.environ.get("CC", "gcc")
        found = shutil.which(compiler)
        if not found:
            raise ValueError(f"C compiler unavailable: {compiler}")
        return Path(found)
    explicit = os.environ.get("TAMAPI_XTENSA_CC")
    if explicit:
        compiler = Path(explicit)
        if not compiler.is_file():
            raise ValueError(f"compiler unavailable: {compiler}")
        return compiler
    for name in ("xtensa-esp32s3-elf-gcc", "xtensa-esp-elf-gcc"):
        found = shutil.which(name)
        if found:
            return Path(found)
    # Use this project's SDK before looking in older Arduino installations.
    cached_environment = Path.home() / ".cache/tamapi3/environment.json"
    if cached_environment.is_file():
        configuration = json.loads(cached_environment.read_text())
        cached_compiler = Path(configuration.get("compiler", ""))
        if cached_compiler.is_file() and (os.name != "nt" or cached_compiler.suffix.lower() == ".exe"):
            return cached_compiler
    suffix = ".exe" if os.name == "nt" else ""
    candidates = list(Path("/tmp").glob("tamapi-wsl-*/data/packages/esp32/tools/esp-x32/*/bin/xtensa-esp32s3-elf-gcc" + suffix))
    previous_tools = ROOT.parent / "TamaPi2/TamaPi-WSL-Ubuntu/TamaPi/.tools"
    candidates.extend(previous_tools.glob("wsl-arduino-data/packages/esp32/tools/esp-x32/*/bin/xtensa-esp32s3-elf-gcc" + suffix))
    if not candidates:
        raise ValueError("set TAMAPI_XTENSA_CC to the ESP32-S3 Xtensa compiler")
    return sorted(candidates)[-1]


def compile_runner(destination, native_source=None, progress=None):
    native = native_source or [ROOT / "tools/discovery_entry.c"]
    sources = [ROOT / "runtime/device.c", ROOT / "runtime/native_bus.c", ROOT / "runtime/native_wait.c",
               ROOT / "runtime/pcm.c", ROOT / "runtime/reference.c", ROOT / "runtime/flash_seed.c",
               ROOT / "tools/reference_runner.c", *native]
    compiler = compiler_for("host")
    objects = compile_objects(compiler, ["-std=c17", "-O2", "-g", "-Wno-attributes", "-DTP_RECORD_CODE_RAM=1"],
                              sources, destination.parent / "objects/host", progress=progress)
    link_objects(compiler, objects, destination)


def compile_objects(compiler, flags, sources, destination, per_source_flags=None, progress=None):
    destination.mkdir(parents=True, exist_ok=True)
    shared = hashlib.sha256()
    shared.update(str(compiler).encode())
    attributes = compiler.stat()
    shared.update(f"{attributes.st_size}:{attributes.st_mtime_ns}".encode())
    shared.update(json.dumps(flags).encode())
    for directory in (ROOT / "include", ROOT / "runtime", CORE):
        for header in sorted(directory.glob("*.h")):
            shared.update(header.read_bytes())
    # The reusable device and reference units include these C sources directly.
    for path in sorted(CORE.glob("*.c")):
        shared.update(path.read_bytes())
    if any(source.name == "tamago_module.c" for source in sources):
        for folder in ("implementation", "interface"):
            for path in sorted((ROOT / "cleanroom/tamago" / folder).glob("*.[ch]")):
                shared.update(path.read_bytes())
    base_hash = shared.digest()

    completed = 0
    progress_lock = threading.Lock()

    def compile_source(source):
        nonlocal completed
        extra = (per_source_flags or {}).get(source, [])
        options_hash = json.dumps(extra).encode() if extra else b""
        key = hashlib.sha256(base_hash + options_hash + source.read_bytes()).hexdigest()[:20]
        output = destination / f"{source.stem}-{key}.o"
        if not output.is_file():
            temporary = output.with_suffix(f".{os.getpid()}.tmp")
            run([compiler, *flags, *extra, *INCLUDES, "-c", source, "-o", temporary])
            temporary.replace(output)
        if progress:
            with progress_lock:
                completed += 1
                progress(completed, len(sources))
        return output

    with ThreadPoolExecutor(max_workers=min(3, os.cpu_count() or 1)) as workers:
        return list(workers.map(compile_source, sources))


def strip_module(compiler, module):
    """Keep symbols on the computer and deploy only the loader's input sections."""
    suffix = ".exe" if compiler.name.lower().endswith(".exe") else ""
    stem = compiler.name[:-4] if suffix else compiler.name
    strip = compiler.with_name(stem.removesuffix("gcc") + "strip" + suffix)
    if not strip.is_file():
        raise ValueError(f"matching ELF strip tool unavailable: {strip}")
    debug = module.with_name("game.debug.elf")
    shutil.copyfile(module, debug)
    run([strip, "--strip-unneeded", "--strip-debug",
         "--remove-section=.comment", "--remove-section=.dynamic",
         "--remove-section=.xt.lit", "--remove-section=.xt.prop",
         "--remove-section=.xtensa.info", "-o", module, debug])


def load_image(path):
    size = path.stat().st_size
    if size not in (TAMAGO_BYTES, PLUS_COLOR_BYTES, 8 * 1024 * 1024):
        raise ValueError(f"expected 4 MiB (Plus Color), 8 MiB (iD L/4U) or 640 KiB (Tama-Go), received {size} bytes")
    data = path.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    if len(data) == TAMAGO_BYTES:
        if digest != TAMAGO_IDENTITY:
            raise ValueError("unrecognized 640 KiB Tama-Go ROM checksum")
        return data, digest, int.from_bytes(data[0x3ffc:0x3ffe], "little")
    return data, digest, s1c33_reset(data)


def read_trace(path):
    with path.open() as stream:
        return [json.loads(line) for line in stream if line.strip()]


def reference_options(identity, input_path, flash_path, profile):
    if profile != "idl":
        return [identity, input_path or "-", flash_path or "-", profile]
    if flash_path:
        return [identity, input_path or "-", flash_path]
    return [identity, input_path] if input_path else [identity]


def trace_image(image_path, milliseconds, directory, buttons, identity, input_path=None, flash_path=None, profile=None):
    executable = directory / ("reference-runner.exe" if os.name == "nt" else "reference-runner")
    compile_runner(executable)
    trace_path = directory / "reference-trace.jsonl"
    profile = profile or machine_profile(identity, Path(image_path).stat().st_size)
    options = reference_options(identity, input_path, flash_path, profile)
    output = run([executable, image_path, milliseconds, trace_path, "trace", buttons, *options], capture_output=True)
    summary = json.loads(output)
    (directory / "reference-summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    return trace_path, summary


def package_game(args, image, digest, entry, profile, module, memory_bytes, figures=None):
    package = args.out.absolute() / digest[:16]
    package.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(module, package / "game.app.elf")
    (package / "rom.dat").write_bytes(image)
    payloads = {}
    for name in ("game.app.elf", "rom.dat"):
        raw = (package / name).read_bytes()
        index = make_index(raw)
        index_name = name + ".pages"
        (package / index_name).write_bytes(index)
        for filename, content in ((name, raw), (index_name, index)):
            payloads[filename] = {"sha256": hashlib.sha256(content).hexdigest(), "size": len(content)}
    if figures:
        contents, catalog_hash = figures
        (package / FIGURES_FILE).write_bytes(contents)
        payloads[FIGURES_FILE] = {"sha256": hashlib.sha256(contents).hexdigest(), "size": len(contents),
                                  "catalog_sha256": catalog_hash}
    known = KNOWN_IMAGES.get(digest)
    manifest = {"format": 2, "name": args.name or (known[1] if known else args.firmware.stem),
                "rom_sha256": digest, "target": "esp32s3", "module_abi": 1, "profile": profile,
                "reset_pc": entry, "module_memory_bytes": memory_bytes,
                "release_validated": False, "files": payloads}
    (package / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return package


def build_tamago(args, data, digest, entry, directory, notify):
    if args.flash_state or args.extra_trace or getattr(args, "entry", []) or args.trace_only:
        raise ValueError("S1C33 Flash seeds, instruction entries and traces are specific to iD L and 4U")
    from .tamago import identity_note
    figures = getattr(args, "figure_bundle", None)
    if figures is None and args.target == "esp32s3":
        figures = collect_figures(args.firmware.resolve(), getattr(args, "figures_dir", None))
    flags = ["-std=gnu17"]
    sources = [ROOT / "runtime/tamago_module.c"]
    for name, code in identity_note(data).items():
        path = directory / name
        if not path.exists() or path.read_text() != code:
            path.write_text(code)
        sources.append(path)
    report = {"rom_sha256": digest, "profile": "tama-go", "reset_pc": entry,
              "execution": "6502-interpreter", "translated_offsets": 0, "release_validated": False, "build": str(directory), "package": None}
    if args.target == "host" or args.verify or args.verify_ms_only or args.replay:
        notify("host_compile")
        compiler = compiler_for("host")
        runner = directory / ("tamago-runner.exe" if os.name == "nt" else "tamago-runner")
        objects = compile_objects(compiler, [*flags, "-O2"], [*sources, ROOT / "tools/tamago_runner.c"],
                                  directory / "objects/host", progress=lambda done, total: notify("host_compile", done / total))
        link_objects(compiler, objects, runner)
        replay = directory / "reference-inputs.txt"
        events = read_replay(args.replay, digest, args.milliseconds) if args.replay else []
        replay.write_text("".join(f"{ms} {mask}\n" for ms, mask in events))
        notify("verify")
        result = json.loads(run([runner, args.firmware.resolve(), args.milliseconds, args.buttons, replay]))
        (directory / "verification.json").write_text(json.dumps(result, indent=2) + "\n")
        report["verification"] = result
    if args.target == "esp32s3":
        compiler = compiler_for(args.target)
        module = directory / "game.app.elf"
        # Preserve the palette symbol in the validated module's string table.
        flags += ["-DTP_TAMAGO_ELF", "-Dtp_go_gray=gray", "-O3", "-mlongcalls", "-mtext-section-literals",
                  "-mauto-litpools", "-fPIC", "-fvisibility=hidden", "-fno-jump-tables",
                  "-ffunction-sections", "-fdata-sections", "-flto"]
        notify("native_compile")
        objects = compile_objects(compiler, flags, sources, directory / "objects/esp32s3",
                                  progress=lambda done, total: notify("native_compile", done / total))
        notify("link")
        link_objects(compiler, objects, module, [*flags, "-nostdlib", "-nostartfiles", "-shared",
                     "-Wl,-e,app_main", "-Wl,--gc-sections", "-Wl,-Map=" + str(directory / "game.map")], ["-lgcc"])
        strip_module(compiler, module)
        module_report = inspect_elf(module.read_bytes())
        # The ESP source loader validates every relocation destination.
        # In particular a zero-filled R_XTENSA_NONE entry points outside
        # the loaded sections even though the linker treats it as padding.
        if set(module_report["relocation_types"]) - {2, 3, 4, 5}:
            raise ValueError("Unsupported Tama-Go relocation for the launcher")
        (directory / "module.json").write_text(json.dumps(module_report, indent=2) + "\n")
        notify("package")
        report["package"] = str(package_game(args, data, digest, entry, "tama-go", module,
                                             module_report["allocated_section_bytes"], figures))
    notify("complete", 1)
    print(json.dumps(report, indent=2))
    return 0


def build(args, progress=None):
    def notify(stage, fraction=0):
        if progress:
            progress(stage, fraction)
    if not 1 <= args.milliseconds <= 86400000 or not 0 <= args.buttons <= 7:
        raise ValueError("discovery requires 1..86400000 milliseconds and a button mask 0..7")
    image_path = args.firmware.resolve()
    data, digest, entry = load_image(image_path)
    profile = machine_profile(digest, len(data), data)
    base = PLUS_COLOR_BASE if profile == "plus-color" else BASE
    build_dir = args.build_dir.absolute() / digest[:16]
    build_dir.mkdir(parents=True, exist_ok=True)
    if profile == "tama-go":
        return build_tamago(args, data, digest, entry, build_dir, notify)
    if getattr(args, "figures_dir", None):
        raise ValueError("Gotchi Figure ROMs require a Tama-Go game package")
    from .color_models import drawing_layout
    tuned = bool(drawing_layout(data))
    register_state = args.register_state or ("hot-ram" if tuned or profile in ("4u", "4u-plus", "plus-color") else "direct")
    replay_path = None
    replay_events = None
    if args.replay:
        replay_events = read_replay(args.replay, digest, args.milliseconds)
        replay_path = build_dir / "reference-inputs.txt"
        replay_path.write_text("".join(f"{ms} {buttons}\n" for ms, buttons in replay_events))
    flash_path = None
    if args.flash_state:
        flash_path = build_dir / "original-flash-seed.dat"
        flash_path.write_bytes(make_flash_seed(args.flash_state, digest))
    notify("trace")
    trace_path, summary = trace_image(image_path, args.milliseconds, build_dir, args.buttons, digest, replay_path, flash_path, profile)
    records = read_trace(trace_path)
    for extra_path in args.extra_trace:
        extra = read_trace(extra_path)
        if not extra or extra[0].get("type") != "metadata" or extra[0].get("rom_sha256") != digest:
            raise ValueError(f"extra trace has no matching original-firmware identity: {extra_path}")
        records.extend(extra)
    notify("translate")
    (generated, instructions, issues, dispatch_entries, ram_tables, literal_transfers,
     hot_bus, hot_pages, cached_registers, return_targets, ram_waits, grouping, menu_rows,
     compact_rom_pages, scan_entries, field_entries, palette_entries) = translate_project(
        args, data, base, records, profile, tuned, register_state)
    native_sources = []
    for relative, text in generated.items():
        source = build_dir / relative
        source.parent.mkdir(parents=True, exist_ok=True)
        if not source.exists() or source.read_text() != text:
            source.write_text(text)
        native_sources.append(source)
    verification = None
    if args.verify or args.verify_ms_only:
        runner = build_dir / ("verify-runner.exe" if os.name == "nt" else "verify-runner")
        notify("host_compile")
        compile_runner(runner, native_sources, lambda done, total: notify("host_compile", done / total))
        notify("verify")
        input_options = reference_options(digest, replay_path, flash_path, profile)
        if args.verify:
            output = run([runner, image_path, args.milliseconds, build_dir / "verified-trace.jsonl", "verify", args.buttons, *input_options], capture_output=True)
            verification = json.loads(output)
            (build_dir / "verification.json").write_text(json.dumps(verification, indent=2) + "\n")
        normal_output = run([runner, image_path, args.milliseconds, build_dir / "verified-ms-trace.jsonl", "verify-ms", args.buttons, *input_options], capture_output=True)
        normal_verification = json.loads(normal_output)
        if verification is None:
            verification = normal_verification
        (build_dir / "verification-ms.json").write_text(json.dumps(normal_verification, indent=2) + "\n")
    report = {"rom_sha256": digest, "reset_pc": entry, "profile": profile,
              "instruction_groups": len(instructions), "source_instruction_lines": sum(len(i.words) for i in instructions.values()),
              "static_issues": issues, "reference": summary, "verification": verification,
              "native_function_original_bytes": 1 << args.code_page_shift,
              "code_grouping": grouping,
              "compact_rom_pages": sorted(compact_rom_pages),
              "translation_policy": "observable-state-and-event-equivalence",
              "execution_granularity": "native basic blocks with exact instruction-boundary resumption",
              "register_state": register_state,
              "cached_registers": cached_registers,
              "profiled_ram_return_targets": return_targets,
              "state_polling": "after side-effecting bus paths and interrupt-mask changes, with conservative computed dispatch",
              "inlined_hot_bus_sites": len(hot_bus),
              "hot_native_pages": sorted(hot_pages),
              "batched_ram_wait_loops": sorted(ram_waits),
              "batched_ram_scans": sorted(scan_entries),
              "batched_ram_field_tests": sorted(field_entries),
              "batched_palette_loops": sorted(palette_entries),
              "scope": "observed original paths, direct control flow, and recognized bounds-checked dispatch tables",
              "input_replay": str(args.replay.resolve()) if args.replay else None,
              "input_replay_events": len(replay_events) if replay_events else 0,
              "extra_original_traces": [str(path.resolve()) for path in args.extra_trace],
              "additional_static_entries": getattr(args, "entry", []),
              "original_flash_backup": str(args.flash_state.resolve()) if args.flash_state else None,
              "release_validated": False}
    observed_edges = {}
    for record in records:
        if "pc" in record:
            observed_edges.setdefault((record["pc"], tuple(record["words"])), set()).update(record.get("successors", []))
    report["observed_control_flow_edges"] = sum(len(edges) for edges in observed_edges.values())
    report["overflowed_successor_sites"] = [r["pc"] for r in records if r.get("successor_overflow")]
    code_banks = {item.pc >> 20 for item in instructions.values() if base <= item.pc < base + len(data)}
    observed_entries = {record["pc"] for record in records if "pc" in record}
    tables = {}
    for item in instructions.values():
        table = pointer_table(data, base, item, code_banks)
        if table and observed_entries.intersection(table[1]):
            tables[table[0]] = table[1]
    report["recovered_pointer_tables"] = [{"address": address, "targets": targets} for address, targets in sorted(tables.items())]
    predecessors = {}
    for item in instructions.values():
        predecessors.setdefault(item.next_pc, []).append(item)
    bounded_tables = {}
    for item in instructions.values():
        bounded = bounded_dispatch_table(data, base, item, predecessors)
        if bounded:
            bounded_tables[bounded["jump_pc"]] = bounded
    report["bounded_dispatch_tables"] = [bounded_tables[pc] for pc in sorted(bounded_tables)]
    report["bounded_ram_dispatch_tables"] = ram_tables
    report["literal_register_transfers"] = sorted(literal_transfers, key=lambda site: site["load_pc"])
    record_tables = record_callback_tables(data, base, instructions.values(), predecessors)
    report["record_callback_tables"] = record_tables
    translated_entries = dispatch_entries & {pc for pc, _ in instructions}
    initialized_tables = initialized_callback_tables(data, base, instructions)
    report["initialized_callback_tables"] = initialized_tables
    report["uncovered_initialized_callbacks"] = sorted(
        {pc for table in initialized_tables for pc in table["targets"]} - translated_entries)
    if menu_rows:
        report["confirmed_menu_callbacks"] = confirmed_menu_callbacks(menu_rows, records) if not args.trace_only else []
        menu_targets = {target for row in menu_rows for target in row if target}
        report["uncovered_menu_callbacks"] = sorted(menu_targets - translated_entries)
    arcade_calls = []
    choices = idl_choice_tables(data, base, arcade_calls=arcade_calls)
    report["arcade_dispatch_sites"] = arcade_calls
    for kind, tables in (("choice", choices), ("selector", idl_selector_callbacks(data, base)),
                         ("submenu", t4u_submenu_tables(data, base))):
        report[f"{kind}_callback_tables"] = [{"address": addr, "targets": targets} for addr, targets in tables.items()]
        report[f"uncovered_{kind}_callbacks"] = sorted({pc for targets in tables.values() for pc in targets}
                                                       - translated_entries)
    bounded_jumps = bounded_tables.keys() | {table["jump_pc"] for table in ram_tables}
    known_dispatches = bounded_jumps | {site["jump_pc"] for site in record_tables + arcade_calls + literal_transfers}
    report["unresolved_dynamic_sites"] = [
        {"pc": item.pc, "words": list(item.words), "kind": item.flow,
         "observed_targets": sorted(observed_edges.get((item.pc, item.words), []))}
        for item in instructions.values()
        if item.flow in ("call", "jump", "computed") and not isinstance(item.target, int)
        and item.pc not in known_dispatches and not observed_edges.get((item.pc, item.words))]
    # Observing a dynamic transfer does not prove all possible destinations.
    report["dynamic_sites_without_static_bounds"] = [
        {"pc": item.pc, "words": list(item.words), "kind": item.flow,
         "observed_targets": sorted(observed_edges.get((item.pc, item.words), []))}
        for item in instructions.values()
        if item.flow in ("call", "jump", "computed") and not isinstance(item.target, int)
        and item.pc not in bounded_jumps]
    (build_dir / "coverage.json").write_text(json.dumps(report, indent=2) + "\n")
    if args.target == "esp32s3":
        profile_native = getattr(args, "profile_native", False)
        if profile_native and not args.inline_hle:
            raise ValueError("native profiling requires the device model in the module")
        compiler = compiler_for(args.target)
        module = build_dir / "game.app.elf"
        # With page-sized functions, one literal pool per function is within
        # L32R range. Scattered pools also cost an 8-byte .got.loc entry each
        # on this loader, crowding the 64 KiB ROM cache out of PSRAM.
        pools = "-mno-auto-litpools" if tuned and grouping == "pages" and args.code_page_shift == 11 else "-mauto-litpools"
        flags = ["-std=c17", "-Os", "-mlongcalls", "-mtext-section-literals", pools, "-fPIC", "-fvisibility=hidden",
                 "-ffunction-sections", "-fdata-sections"]
        module_sources = [*native_sources, ROOT / "runtime/module_entry.c", ROOT / "runtime/native_bus.c",
                          ROOT / "runtime/native_wait.c"]
        if args.inline_hle:
            flags += ["-flto=3", "-DTP_IMPORT_STORAGE_CALLBACKS=1"]
            if profile in ("idl", "plus-color"):
                flags.append("-DNO_PN=1")
            module_sources.append(ROOT / "runtime/device.c")
        if profile_native:
            flags.append("-DTP_PROFILE_NATIVE=1")
        inline_ram = args.inline_ram_helpers or tuned or profile == "plus-color"
        inline_sources = {source: ["-DTP_FORCE_INLINE_OPS=1"] for source in native_sources
                          if inline_ram and source.stem.startswith("page_")
                          and int(source.stem[5:], 16) < base >> args.code_page_shift}
        if (tuned or profile in ("4u", "plus-color")) and args.inline_hle:
            inline_sources[ROOT / "runtime/device.c"] = ["-DTC_TAMAPI_PERIPH=1"]
            if tuned or profile == "plus-color":
                inline_sources[ROOT / "runtime/device.c"].append("-O3")
            if tuned:
                # The 4U PN512 queue is shifted by one byte. The module ABI
                # has memcpy but no memmove for an overlapping transfer.
                inline_sources[ROOT / "runtime/device.c"].append("-fno-tree-loop-distribute-patterns")
        for source in native_sources:
            if source.stem.startswith("page_") and int(source.stem[5:], 16) in hot_pages:
                inline_sources.setdefault(source, []).append("-DTP_HOT_NATIVE=1")
        notify("native_compile")
        objects = compile_objects(compiler, flags, module_sources, build_dir / "objects/esp32s3", inline_sources,
                                  lambda done, total: notify("native_compile", done / total))
        notify("link")
        link_flags = [*flags, "-nostdlib", "-nostartfiles", "-shared", "-Wl,-e,app_main",
                      "-Wl,--gc-sections", "-Wl,-Map=" + str(build_dir / "game.map")]
        litpool_limit = None
        try:
            link_objects(compiler, objects, module, link_flags, ["-lgcc"])
        except (subprocess.CalledProcessError, RuntimeError) as error:
            diagnostic = error.stderr if isinstance(error, subprocess.CalledProcessError) else str(error)
            if not args.inline_hle or "'j' has out of range value" not in (diagnostic or ""):
                raise
            # Xtensa GAS can relax a conditional branch into a jump just outside
            # its signed 18-bit range in a large LTO function. A denser pool
            # layout gives the assembler more opportunities to place literals.
            litpool_limit = 100
            link_objects(compiler, objects, module, [*link_flags, f"-Wa,--auto-litpool-limit={litpool_limit}"], ["-lgcc"])
        strip_module(compiler, module)
        module_report = inspect_elf(module.read_bytes())
        if litpool_limit:
            module_report["xtensa_auto_litpool_limit"] = litpool_limit
        module_report["instruction_groups"] = len(instructions)
        text_bytes = next(section["bytes"] for section in module_report["sections"] if section["name"] == ".text")
        module_report["text_bytes_per_instruction"] = text_bytes / len(instructions)
        module_report["optimization"] = "-Os with profiled pages at -O2" if hot_pages else "-Os"
        module_report["hot_native_pages"] = sorted(hot_pages)
        module_report["batched_ram_wait_loops"] = sorted(ram_waits)
        module_report["batched_ram_scans"] = sorted(scan_entries)
        module_report["batched_ram_field_tests"] = sorted(field_entries)
        module_report["batched_palette_loops"] = sorted(palette_entries)
        module_report["inlined_hot_bus_sites"] = len(hot_bus)
        module_report["compiler"] = str(compiler)
        module_report["compiler_version"] = run([compiler, "--version"]).splitlines()[0]
        module_report["debug_sidecar"] = "game.debug.elf"
        module_report["hle_in_module"] = args.inline_hle
        module_report["lto"] = bool(args.inline_hle)
        module_report["inline_ram_helpers"] = bool(inline_ram)
        module_report["register_state"] = register_state
        module_report["cached_registers"] = cached_registers
        module_report["native_function_original_bytes"] = 1 << args.code_page_shift
        module_report["code_grouping"] = grouping
        module_report["compact_rom_pages"] = sorted(compact_rom_pages)
        module_report["profile_native"] = profile_native
        module_report["target_psram_bytes"] = ESP32S3_PSRAM_BYTES
        module_report["exceeds_total_psram"] = module_report["allocated_section_bytes"] > ESP32S3_PSRAM_BYTES
        (build_dir / "module.json").write_text(json.dumps(module_report, indent=2) + "\n")
        if module_report["exceeds_total_psram"]:
            raise ValueError(
                f"native module needs {module_report['allocated_section_bytes']} bytes, exceeding the "
                f"target board's {ESP32S3_PSRAM_BYTES}-byte PSRAM before session allocations; "
                f"diagnostic ELF retained in {build_dir}; no SD package was written")
        notify("package")
        report["package"] = str(package_game(args, data, digest, entry, profile, module,
                                            module_report["allocated_section_bytes"]))
    notify("complete", 1)
    print(json.dumps({key: report[key] for key in ("rom_sha256", "instruction_groups", "source_instruction_lines", "release_validated")} | {"build": str(build_dir), "package": report.get("package")}, indent=2))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)
    command = subparsers.add_parser("build", help="build a Plus Color, iD L, 4U, 4U+ or Tama-Go game package")
    command.add_argument("firmware", type=Path)
    command.add_argument("--target", choices=("host", "esp32s3"), default="esp32s3")
    command.add_argument("--out", type=Path, default=Path.cwd() / "sd/games")
    command.add_argument("--build-dir", type=Path, default=Path.cwd() / "build")
    command.add_argument("--milliseconds", type=int, default=10000, help="original boot discovery duration (default: 10000 ms)")
    command.add_argument("--buttons", type=int, default=0)
    command.add_argument("--replay", type=Path, help="replay timestamped A/B/C inputs against the original firmware and generated C")
    command.add_argument("--extra-trace", type=Path, action="append", default=[], help="include an identified original scene trace when discovering code")
    command.add_argument("--flash-state", type=Path, help="start computer discovery and comparison with a verified original-device Flash backup")
    command.add_argument("--name")
    command.add_argument("--figures-dir", type=Path, help="directory of Tama-Go Gotchi Figure ROM dumps")
    command.add_argument("--entry", type=lambda value: int(value, 0), action="append", default=[],
                         help="include an additional mapped original ROM entry (repeatable, decimal or 0x hexadecimal)")
    command.add_argument("--trace-only", action="store_true")
    command.add_argument("--batch-ram-field-tests", action=argparse.BooleanOptionalAction, default=None,
                         help="reuse repeated reads of one field in hot RAM drawing code (default: on for 4U)")
    command.add_argument("--batch-indexed-lcd", action="store_true",
                         help="experimentally batch indexed LCD writes in a recognized RAM drawing loop")
    command.add_argument("--code-page-shift", type=int, choices=(10, 11, 12, 13), default=11,
                         help="limit each native group to 2^N bytes of original addresses (default: 11)")
    command.add_argument("--code-grouping", choices=("functions", "pages"), default="pages",
                         help="start native groups at known function entries or fixed pages (default: pages)")
    command.add_argument("--register-state", choices=("direct", "locals", "hot-ram"), default=None,
                         help="default to hot-RAM caching for 4U and Plus Color and direct state for iD L")
    command.add_argument("--inline-hle", action=argparse.BooleanOptionalAction, default=True,
                         help="compile the same C device model into the native module with -Os and LTO (default: enabled)")
    command.add_argument("--inline-ram-helpers", action="store_true", help="ask the C compiler to inline scalar helpers in compiled RAM code, retaining -Os")
    command.add_argument("--profile-native", action="store_true", help="build an ESP32-S3 diagnostic module with sampled cycle counters")
    verify_options = command.add_mutually_exclusive_group()
    verify_options.add_argument("--verify", action="store_true", help="compare every original instruction and every millisecond")
    verify_options.add_argument("--verify-ms-only", action="store_true", help="compare complete state and source PCM every millisecond")
    args = parser.parse_args(argv)
    try:
        return build(args)
    except subprocess.CalledProcessError as error:
        output = (error.stdout or "") + (error.stderr or "")
        error_log = args.build_dir.absolute() / "last-command-error.log"
        error_log.parent.mkdir(parents=True, exist_ok=True)
        error_log.write_text(output)
        if output:
            print("\n".join(output.splitlines()[:16]), file=sys.stderr)
        print(f"Full command output: {error_log}", file=sys.stderr)
        print(f"command failed with exit status {error.returncode}", file=sys.stderr)
        return 1
    except (DecodeError, OSError, ValueError) as error:
        print(str(error), file=sys.stderr)
        return 1
