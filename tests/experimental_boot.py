"""Compare the browser boot record and Xtensa output against local tamaconv builds."""
from pathlib import Path
from tempfile import TemporaryDirectory
import json
import subprocess
import sys
import zipfile

root = Path("build/experiments/experimental-roms")
for key in sys.argv[1:] or ("9069ce359789702f", "a3895b09efb862f2"):
    build = root/"work"/key
    objects = build/"objects/host"
    with zipfile.ZipFile(root/(key+".zip")) as archive:
        prefix = "games/"+key+"/"
        manifest = json.loads(archive.read(prefix+"manifest.json"))
        probe = manifest["experimental"]
        assert manifest["rom_sha256"].startswith(key)
        assert archive.read(prefix+"game.app.elf") == (build/"game.app.elf").read_bytes()
        assert archive.read(prefix+"rom.dat") == (root/prefix/"rom.dat").read_bytes()
    summary = json.loads((build/"verification-ms.json").read_text())
    assert summary["milliseconds"] == 10000 and summary["mode"] == "verify-ms"
    with TemporaryDirectory() as tmp:
        program = Path(tmp)/"verify-boot"
        subprocess.run(["gcc", "-std=c17", "-O2", "-Wno-attributes", "-Iinclude", "-Ithird_party/paramix/core",
                        "tests/experimental_boot.c", "runtime/session.c",
                        *(str(f) for f in objects.glob("*.o") if not f.name.startswith(("reference", "discovery"))),
                        "-lcrypto", "-o", str(program)], check=True)
        subprocess.run([str(program), str(root/prefix/"rom.dat"), manifest["rom_sha256"], tmp, manifest["profile"],
                        *(str(probe[field]) for field in ("frame_sha256", "cycles", "pc", "lcd_writes",
                                                         "gram_hash", "pcm_hash"))], check=True)
