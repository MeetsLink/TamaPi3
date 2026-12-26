#!/usr/bin/env python3
"""Build the native launcher with the pinned persistent ESP-IDF environment."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import shutil


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=Path.home() / ".cache/tamapi3")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    config = json.loads((args.cache / "environment.json").read_text())
    compiler_directory = str(Path(config["compiler"]).parent)
    python_directory = str(Path(config["python"]).parent)
    environment = dict(os.environ, IDF_PATH=config["idf_path"], IDF_TOOLS_PATH=config["idf_tools_path"],
                       IDF_PYTHON_ENV_PATH=python_directory.rsplit("/", 1)[0],
                       IDF_GITHUB_ASSETS="dl.espressif.com/github_assets")
    environment["PATH"] = os.pathsep.join((compiler_directory, python_directory, environment["PATH"]))
    build = args.cache / "launcher-build"
    subprocess.run([config["python"], str(Path(config["idf_path"]) / "tools/idf.py"),
                    "-C", str(root / "firmware"), "-B", str(build), "-DIDF_TARGET=esp32s3", "build"],
                   check=True, env=environment)
    artifacts = root / "artifacts/launcher"
    artifacts.mkdir(parents=True, exist_ok=True)
    for relative in ("tamapi3.bin", "tamapi3.elf", "partition_table/partition-table.bin", "bootloader/bootloader.bin", "ota_data_initial.bin"):
        shutil.copyfile(build / relative, artifacts / Path(relative).name)
    flash_arguments = json.loads((build / "flasher_args.json").read_text())
    flash_arguments["flash_files"] = {offset: Path(filename).name for offset, filename in flash_arguments["flash_files"].items()}
    for value in flash_arguments.values():
        if isinstance(value, dict) and "file" in value:
            value["file"] = Path(value["file"]).name
    (artifacts / "flasher_args.json").write_text(json.dumps(flash_arguments, indent=2) + "\n")
    print(artifacts)


if __name__ == "__main__":
    main()
