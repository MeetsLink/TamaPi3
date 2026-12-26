#!/usr/bin/env python3
"""Install the pinned ESP-IDF build dependencies in a persistent Linux cache."""
import argparse
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
import urllib.request
import venv
import zipfile

SDK_VERSION = "5.4.3"
ARCHIVE = f"https://dl.espressif.com/github_assets/espressif/esp-idf/releases/download/v{SDK_VERSION}/esp-idf-v{SDK_VERSION}.zip"


def open_url(request, timeout=60):
    for attempt in range(3):
        try:
            return urllib.request.urlopen(request, timeout=timeout)
        except OSError:
            if attempt == 2:
                raise
            time.sleep(1)


class RemoteArchive(io.RawIOBase):
    """Cache HTTP byte ranges so the SDK's Git history can be skipped."""
    def __init__(self, url):
        self.url = url
        self.position = 0
        self.block_start = 0
        self.block = b""
        with open_url(urllib.request.Request(url, method="HEAD")) as response:
            self.length = int(response.headers["Content-Length"])

    def seekable(self):
        return True

    def tell(self):
        return self.position

    def seek(self, offset, whence=io.SEEK_SET):
        self.position = offset if whence == io.SEEK_SET else self.position + offset if whence == io.SEEK_CUR else self.length + offset
        if self.position < 0:
            raise ValueError("Negative archive offset")
        return self.position

    def read(self, size=-1):
        end = self.length if size < 0 else min(self.length, self.position + size)
        if self.position >= end:
            return b""
        if not self.block_start <= self.position < end <= self.block_start + len(self.block):
            first = self.position
            last = min(self.length, max(end, first + 4 * 1024 * 1024))
            request = urllib.request.Request(self.url, headers={"Range": f"bytes={first}-{last - 1}"})
            with open_url(request, timeout=90) as response:
                if response.status != 206:
                    raise OSError("SDK server did not support HTTP range reading")
                self.block = response.read()
                self.block_start = first
            if len(self.block) != last - first:
                raise OSError("Truncated SDK range")
        start = self.position - self.block_start
        result = self.block[start:start + end - self.position]
        self.position = end
        return result


def execute(command, environment=None):
    subprocess.run([str(value) for value in command], check=True, env=environment)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=Path.home() / ".cache/tamapi3")
    args = parser.parse_args()
    cache = args.cache.absolute()
    cache.mkdir(parents=True, exist_ok=True)
    sdk = cache / f"esp-idf-v{SDK_VERSION}"
    marker = sdk / ".tamapi3-sdk-ready"
    if not marker.is_file():
        print(f"Extracting ESP-IDF v{SDK_VERSION}", flush=True)
        with zipfile.ZipFile(RemoteArchive(ARCHIVE)) as archive:
            for member in archive.infolist():
                parts = Path(member.filename).parts[1:]
                if not parts or ".git" in parts or ".." in parts or parts[0] in ("docs", "examples"):
                    continue
                destination = sdk.joinpath(*parts)
                if member.is_dir():
                    destination.mkdir(parents=True, exist_ok=True)
                else:
                    destination.parent.mkdir(parents=True, exist_ok=True)
                    with archive.open(member) as source, destination.open("wb") as target:
                        shutil.copyfileobj(source, target)
        marker.write_text(SDK_VERSION + "\n")
    python_env = cache / "python"
    if not (python_env / "bin/python").exists():
        venv.create(python_env, with_pip=True)
    tools = cache / "idf-tools"
    tools.mkdir(exist_ok=True)
    constraints = tools / "espidf.constraints.v5.4.txt"
    if not constraints.exists():
        with open_url("https://dl.espressif.com/dl/esp-idf/espidf.constraints.v5.4.txt") as response:
            constraints.write_bytes(response.read())
    execute([python_env / "bin/pip", "install", "--retries", "3", "--timeout", "30",
             "-r", sdk / "tools/requirements/requirements.core.txt", "-c", constraints])
    environment = dict(os.environ, IDF_PATH=str(sdk), IDF_TOOLS_PATH=str(tools),
                       IDF_PYTHON_ENV_PATH=str(python_env), IDF_GITHUB_ASSETS="dl.espressif.com/github_assets")
    execute([python_env / "bin/python", sdk / "tools/idf_tools.py", "install", "xtensa-esp-elf"], environment)
    compiler = next(tools.glob("tools/xtensa-esp-elf/*/xtensa-esp-elf/bin/xtensa-esp32s3-elf-gcc"))
    config = {"idf_path": str(sdk), "idf_tools_path": str(tools), "python": str(python_env / "bin/python"),
              "compiler": str(compiler), "version": SDK_VERSION}
    (cache / "environment.json").write_text(json.dumps(config, indent=2) + "\n")
    print(f"Build environment ready in {cache}", flush=True)


if __name__ == "__main__":
    main()
