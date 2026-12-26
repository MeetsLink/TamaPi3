"""Machine selection, ROM address maps and identified firmware routines."""
from hashlib import sha256
from struct import iter_unpack, unpack_from

from .menu import idl_choice_tables, idl_menu_rows, idl_selector_callbacks


PRINCESS_SPACY = "eadbfb3db63894dc5c84e7979ffb3405146a37f62836c139f865a22e8fbcc574"
TAMAGO_IDENTITY = "197d9aa7c5f0bea21b2f6f8d1ce53de5fee09cfba708731b5380c68dee255444"
TAMAGO_BYTES = 640 * 1024
TAMAGO_IMAGE = ("tama-go", "TamaTown Tama-Go", "Tama-Go · 2010")
PLUS_COLOR_BYTES = 4 * 1024 * 1024
PLUS_COLOR_BASE = 0x00C00000
IDL_BASE = 0x02000000
PLUS_COLOR_IMAGES = {
    "e3054306795f50ce653412a559a7fe5185c9ea366b23792286ae9b51736d5742":
        ("plus-color", "Plus Color v040 ZH r6", "v040 · 2008-11-14 · 中文 r6"),
}

T4U_IMAGES = {
    "d24de38bac50a9818123a298816c54499d669c60e5c8205f2031a26bf89be192":
        ("4u", "Tamagotchi 4U v001", "v001 · 2014-08-14"),
    "8d4ecee25e0759fcb958e81d8ed98f2457a65698c0c0a97a330b0743170b13b9":
        ("4u-plus", "Tamagotchi 4U+ v004", "v004 · 2015-05-16"),
}


KNOWN_IMAGES = {**T4U_IMAGES, **PLUS_COLOR_IMAGES, TAMAGO_IDENTITY: TAMAGO_IMAGE}


def machine_profile(identity, size=None, image=None):
    known = KNOWN_IMAGES.get(identity)
    if known:
        return known[0]
    if image is not None and size == 8388608:
        tag = b"TAMAGO\0D\0L\0_\0T\x004\0U"
        if image.startswith(tag, 0x340000):
            return "4u-plus"
        if image.startswith(tag, 0x380000):
            return "4u"
    return "plus-color" if size == PLUS_COLOR_BYTES else "idl"


def vector_offset(base):
    return 0 if base == PLUS_COLOR_BASE else 0x02400000 - base


def s1c33_reset(image):
    base = PLUS_COLOR_BASE if len(image) == PLUS_COLOR_BYTES else IDL_BASE
    entry, = unpack_from("<I", image, vector_offset(base))
    if entry & 1 or not base <= entry < base + len(image):
        raise ValueError("image does not contain a mapped little-endian S1C33 reset vector")
    return entry


def idl_link_callbacks(image, base):
    """Identify the iD L IR, TinyTP and OBEX event handlers in the original ROM."""
    prefix = bytes.fromhex("0000891112239b322446ad573665bf74")
    first = image.find(prefix)
    if first < 0x48 or image[first + 0x238:first + 0x438] != image[first:first + 0x200]:
        return ()
    values = unpack_from("<14I", image, first + 0x200)
    if values[11] != 1:
        return ()
    end = first + 0x133c
    exchange = image.find(b"OBEX\0\0\0\0VNT\0JPG\0", 0, first)
    if (image[first + 0x438:first + 0x448] != b"Device\0\0DeviceNa"
            or image[end:end + 5] != b"VCARD" or exchange < 0x1dc
            or image[exchange - 0x1dc:exchange - 0x1d4] != b"TAMAGO\0\0"
            or image[exchange - 0xc8:exchange - 0xc0] != b"OBEX\0\0\0\0"
            or image[exchange - 0xb8:exchange - 0xb0] != "put1".encode("utf-16-be")):
        return ()
    uart = unpack_from("<11I", image, first - 0x48)
    low, high = min(uart), max(unpack_from("<8I", image, end - 32))
    # The state tables mix counts, data pointers and callbacks. The executable
    # span and table layout relocate together across all five audited releases.
    events = {pc for (pc,) in iter_unpack("<I", image[first + 0x438:end]) if low <= pc <= high and not pc & 1}
    targets = (*values[:11], *values[12:], *uart, *sorted(events),
               *unpack_from("<12I", image, exchange - 0x30), *unpack_from("<8I", image, exchange - 0x1d4),
               *unpack_from("<2I", image, exchange - 0xc0))
    if any(pc & 1 or not base <= pc < base + len(image) for pc in targets):
        return ()
    return targets


def princess_timer_overlays(image, base):
    """The bit-output routine and its T16 ISR are copied separately into A0RAM."""
    # Resource-only patches can keep the complete trampoline and timer ISR.
    if base != IDL_BASE or sha256(image[0x4d13b6:0x4d1630]).hexdigest() != (
            "234362151e32dff78e52359b89fe05afe1b891678c4dba9259d5eb46dff96370"):
        return ()
    # The handler trampoline at 0x024d1608 saves r0..r2 and jumps to 0x0cfc.
    return ((0x0cc0, image[0x024d13b6-base:0x024d13ea-base]),
            (0x0cfc, image[0x024d1614-base:0x024d1630-base]))


def plus_color_code(image, base):
    """v040 ZH r6 scene dispatch tables and routines relocated to A0RAM."""
    # Never reuse these absolute offsets for a different code layout.
    if base != PLUS_COLOR_BASE or sha256(image[0x2f000:0x47422]).hexdigest() != (
            "c985c35ace87da207d646b7655adc0282ebb736151a0fe137d8813b7ccfcfd32"):
        return (), ()
    tables = ((0x424f8, 5), (0x42724, 10), (0x43158, 46), (0x43224, 37),
              (0x43774, 20), (0x43cd8, 48), (0x46154, 48), (0x46430, 15),
              (0x46504, 10), (0x46548, 24), (0x46650, 6))
    targets = tuple(pc for offset, count in tables for pc in unpack_from(f"<{count}I", image, offset))
    # IR carrier loop, T16 interrupt handler and drawing library. The two
    # low-RAM copies are installed only when entering the connection menu.
    return targets, ((0x0008, image[0x31fe6:0x32016]),
                     (0x0044, image[0x32232:0x3224c]),
                     (0x30f4, image[0x466c4:0x47422]))


def confirmed_menu_callbacks(rows, trace_records=()):
    return sorted({target for row in rows for target in row if target})


# Older analysis scripts request the Princess-only view.
def princess_menu_rows(image, base):
    return idl_menu_rows(image, base) if sha256(image).hexdigest() == PRINCESS_SPACY else []


def princess_choice_callbacks(image, base):
    if sha256(image).hexdigest() != PRINCESS_SPACY:
        return ()
    return tuple(pc for targets in idl_choice_tables(image, base).values() for pc in targets)


def princess_selector_callbacks(image, base):
    return idl_selector_callbacks(image, base) if sha256(image).hexdigest() == PRINCESS_SPACY else {}
