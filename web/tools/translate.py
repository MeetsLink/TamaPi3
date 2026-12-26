"""Browser entry point. All code discovery operates on the input ROM."""
import json
from hashlib import sha256
from types import SimpleNamespace

from converter.color_models import drawing_layout
from converter.profiles import IDL_BASE, PLUS_COLOR_BASE, TAMAGO_BYTES, machine_profile, s1c33_reset
from converter.translation import translate_project


def translate(image, trace):
    identity = sha256(image).hexdigest()
    if len(image) == TAMAGO_BYTES:
        # Both known and experimental images have passed identify() in the worker.
        from converter.tamago import identity_note
        return identity_note(image), dict(profile="tama-go", count=0)
    records = [json.loads(row) for row in trace.splitlines() if row.strip()]
    if records[0].get("rom_sha256") != identity:
        raise ValueError("trace identity mismatch")
    s1c33_reset(image)
    profile = machine_profile(identity, len(image), image)
    base = PLUS_COLOR_BASE if profile == "plus-color" else IDL_BASE
    tuned = bool(drawing_layout(image))
    args = SimpleNamespace(code_page_shift=11, inline_hle=True, trace_only=False,
                           code_grouping="pages")
    state = "hot-ram" if tuned or profile != "idl" else "direct"
    plan = translate_project(args, image, base, records, profile, tuned, state)
    files, instructions, issues, _, _, _, _, hot_pages, *_ = plan
    if issues:
        raise ValueError("unresolved code in static translation: " + str(issues[:1]))
    return files, dict(profile=profile, hot=sorted(hot_pages), count=len(instructions),
                       tuned=tuned, ram_limit=base >> args.code_page_shift)


def prepare():
    with open("rom.dat", "rb") as rom, open("trace.jsonl", "rb") as trace:
        files, plan = translate(rom.read(), trace.read())
    for name, source in files.items():
        with open(name.split("/")[-1], "w") as output:
            output.write(source)
    return json.dumps(dict(**plan, sources=[p.split("/")[-1] for p in files]))

