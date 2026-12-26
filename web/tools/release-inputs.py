#!/usr/bin/env python3
"""Stage specific, verified inputs from a local Linux build. Never copy a cache tree."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shutil

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "web/tools"
OUTPUT = ROOT / "build/release-inputs"


def check(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def stage_file(folder, name, path, expected):
    check(digest(path) == expected, f"Unexpected input: {name}")
    target = OUTPUT / folder / name
    target.parent.mkdir(exist_ok=True, parents=True)
    shutil.copyfile(path, target)


def text(path):
    raw = path.read_bytes()
    try:
        return raw.decode("utf-8")
    except UnicodeError:
        return raw.decode("latin-1")


def document(name, *parts):
    body = "\n\n".join(text(p) if isinstance(p, Path) else p for p in parts)
    (OUTPUT / "licenses" / f"{name}.txt").write_text(body.rstrip() + "\n", encoding="utf-8")


def link_inputs(build, app, sdk):
    # LOAD lines include unused libraries. Only count archive members in the memory map.
    section = text(build / (app + ".map")).split("Linker script and memory map", 1)[1]
    section = section.split("Cross Reference Table", 1)[0]
    members = set(re.findall(r"([\w+.-]+\.a)\(([^)]+)\)", section))
    check(("libmain.a", "main.cpp.obj") in members if app == "tamapi3" else len(members) > 0, app)
    files = set()
    for row in json.loads((build / "compile_commands.json").read_bytes()):
        path = Path(row["file"])
        output = row["output"]
        if not path.is_relative_to(sdk) or not path.is_file():
            continue
        match = re.search(r"esp-idf/([^/]+)/CMakeFiles/", output)
        if match and ("lib" + match[1] + ".a", path.name + ".obj") in members:
            files.add(path)
    return sorted({lib for lib, _ in members}), files


def notices(sdk, compiler, files):
    c = sdk / "components"
    (OUTPUT / "licenses").mkdir(exist_ok=True, parents=True)
    radio = ["esp_wifi/lib", "esp_phy/lib", "esp_coex/lib", "bt/controller/lib_esp32c3_family"]
    credits = []
    for name in radio:
        check((c / name / "LICENSE").read_bytes() == (sdk / "LICENSE").read_bytes(), name)
        readme = text(next((c / name).glob("README.*")))
        credits.append(name + "\n" + "\n".join(line for line in readme.splitlines()
                                                 if "Copyright" in line or "Apache License" in line))
    document("ESP-IDF", "ESP-IDF v5.4.3 · Espressif Systems", *credits, sdk / "LICENSE")
    components = ROOT / "firmware/managed_components"
    document("elf_loader", "espressif/elf_loader 2.1.0 · Copyright 2023-2026 Espressif Systems (Shanghai) CO LTD",
             components / "espressif__elf_loader/license.txt")
    document("FreeRTOS", "FreeRTOS Kernel V10.5.1 (ESP-IDF SMP modified)\n"
             "Copyright (C) 2021 Amazon.com, Inc. or its affiliates. All Rights Reserved.\n"
             "ESP-IDF contributions by Espressif Systems (Shanghai) CO LTD",
             c / "freertos/FreeRTOS-Kernel/LICENSE.md")
    document("lwIP", c / "lwip/lwip/COPYING")
    document("cJSON", c / "json/cJSON/LICENSE")
    document("http-parser", c / "http_parser/LICENSE.txt")
    document("MbedTLS", c / "mbedtls/mbedtls/LICENSE")
    document("WPA", c / "wpa_supplicant/COPYING", c / "wpa_supplicant/README")
    document("FatFs", text(c / "fatfs/src/ff.c").split("*/", 1)[0] + "*/")
    nimble = c / "bt/host/nimble/nimble"
    document("NimBLE", nimble / "NOTICE", nimble / "LICENSE", nimble / "ext/tinycrypt/LICENSE")
    document("Newlib", compiler.parents[1] / "share/licenses/newlib/COPYING.NEWLIB",
             compiler.parents[1] / "share/licenses/newlib/COPYING.LIBGLOSS")
    # Extra per-file author credits and multi-clause notices in linked IDF sources.
    blocks = {}
    for path in sorted(files | {nimble / "porting/nimble/include/os/queue.h", c / "xtensa/include/xtensa/hal.h"}):
        header = text(path)[:9000]
        for block in re.findall(r"/\*.*?\*/", header, re.S):
            if re.search(r"Redistribution and use|Permission is hereby granted|"
                         r"SPDX-License-Identifier: (?:MIT|BSD)|Permission to use, copy", block, re.I):
                blocks.setdefault(block, []).append(path.relative_to(c).as_posix())
    check(len(blocks) > 5, "Incomplete per-file notices")
    document("SDK-credits", *["\n".join(names) + "\n" + block for block, names in blocks.items()])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=Path.home() / ".cache/tamapi3")
    parser.add_argument("--fonts", type=Path, default=ROOT / "fonts")
    parser.add_argument("--gnu", type=Path, default=os.environ.get("TP_GNU_WORK"))
    args = parser.parse_args()
    env = json.loads((args.cache / "environment.json").read_bytes())
    sdk, compiler = Path(env["idf_path"]), Path(env["compiler"])
    build = args.cache / "launcher-build"
    info = json.loads((build / "project_description.json").read_bytes())
    check(info["target"] == "esp32s3" and env["version"] == "5.4.3" and
          Path(info["idf_path"]) == sdk and "esp-14.2.0_20250730" in str(compiler), "Unexpected ESP-IDF environment")
    binaries = {}
    for relative in ("tamapi3.bin", "bootloader/bootloader.bin", "partition_table/partition-table.bin", "ota_data_initial.bin"):
        path = build / relative
        check(digest(path) == digest(ROOT / "artifacts/launcher" / path.name), f"Wrong build: {relative}")
        binaries[path.name] = digest(path)
    launcher, sources = link_inputs(build, "tamapi3", sdk / "components")
    loader, early = link_inputs(build / "bootloader", "bootloader", sdk / "components")
    notices(sdk, compiler, sources | early)
    record = dict(version=info["project_version"], espIdf=env["version"], target=info["target"],
                  launcher=launcher, bootloader=loader, images=binaries,
                  sdkconfig=digest(ROOT / "firmware/sdkconfig"),
                  dependencies=digest(ROOT / "firmware/dependencies.lock"))
    (OUTPUT / "firmware.json").write_text(json.dumps(record, indent=2) + "\n")
    print(len(launcher), "launcher libraries,", len(loader), "bootloader libraries")
    for name, folder, expected in [
            ("unifont-16.0.04.hex.gz", "full-panel", "f9c8c7802453f47be02677176aeac2342ee96d354fad7a26cedcce48e68e1d9f"),
            ("ShanWeiZhouHei-16.ttf", "shanwei16", "3a7e5d870c2669de0a1878d21f731d279429234b1ae1565a457bad7bf482886d")]:
        path = args.fonts / name
        if not path.exists():
            path = ROOT / "build/experiments" / folder / name
        stage_file("fonts", name, path, expected)
    archives = re.findall(r"^fetch ([\w.-]+) https://\S+ ([0-9a-f]{64}) ", text(TOOLS / "gnu/build.sh"), re.M)
    check(len(archives) == 6, "Review GNU source list")
    for name, expected in archives:
        stage_file("gnu", name, (args.gnu or args.cache / "web-wasm") / name, expected)
    print("Verified fonts and GNU archives in", OUTPUT)


if __name__ == "__main__":
    main()
