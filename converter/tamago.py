"""Build an image identity note for the generic interpreted Tama-Go module.

The interpreter reads the ROM at run time. No executable instruction or
operand is generated from the game. The note binds experimental packages
to the same image that passed the installer's boot check.
"""
from hashlib import sha256


def identity_note(image):
    if len(image) != 640 * 1024:
        raise ValueError("Tama-Go requires exactly 640 KiB")
    tag = b"TPGO-INT" + sha256(image).digest()
    values = ",".join(map(str, tag))
    return {"go_identity.c": 'const unsigned char tp_go_identity[40] = {' + values + '};\n'}
