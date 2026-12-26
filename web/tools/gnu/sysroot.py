"""Assemble the minimum source and header set for browser GCC."""
import argparse
import subprocess
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED
from pathlib import Path

repo = Path(__file__).resolve().parents[3]
parser = argparse.ArgumentParser()
parser.add_argument("gcc", type=Path)
parser.add_argument("output", type=Path)
args = parser.parse_args()
gcc = args.gcc
target = gcc.parent.parent
gccdir = target / "lib/gcc/xtensa-esp-elf/14.2.0"
inc = [gccdir / "include", gccdir / "include-fixed", target / "xtensa-esp-elf/include"]
sources = [repo / "runtime" / (name + ".c") for name in
           ("tamago_module", "module_entry", "native_bus", "native_wait", "device")]
includes = ["-Iinclude", "-Ithird_party/paramix/core"]
files = {}
for source in sources:
    flags = (["-DTP_TAMAGO_ELF"] if source.name.startswith("tamago") else
             ["-DTP_IMPORT_STORAGE_CALLBACKS=1", "-DTC_TAMAPI_PERIPH=1"])
    deps = subprocess.check_output([gcc, *includes, *flags, "-M", source],cwd=repo,text=True)
    for dep in deps.replace(chr(92) + chr(10)," ").split()[1:]:
        file = (repo / dep).resolve()
        if file.is_relative_to(repo):
            if file.name == "tc_cpu.c":
                raise ValueError("Interpreter may only be used for code discovery")
            files[file.relative_to(repo).as_posix()] = file
        else:
            for i, directory in enumerate(inc):
                if file.is_relative_to(directory):
                    files[f"system/{i}/" + file.relative_to(directory).as_posix()] = file
                    break
            else:
                raise ValueError(f"unexpected header {file}")
for file in sorted((repo/"include").glob("*.h")):
    files["include/"+file.name] = file
files["libgcc.a"] = Path(subprocess.check_output([gcc, "-print-libgcc-file-name"],text=True).strip())
with ZipFile(args.output,"w",compression=ZIP_DEFLATED) as archive:
    for name, path in sorted(files.items()):
        archive.writestr(ZipInfo(name, (2000,1,1,0,0,0)), path.read_bytes(),
                         compress_type=ZIP_DEFLATED)
print(len(files), "compiler inputs", args.output)

