"""Validate reproducible button inputs for execution of an original image."""
import json


def read_replay(path, identity, milliseconds):
    data = json.loads(path.read_text())
    if not isinstance(data, dict) or data.get("format") != 1:
        raise ValueError("input replay requires format 1")
    if data.get("rom_sha256") != identity:
        raise ValueError("input replay belongs to a different original firmware")
    events = data.get("events")
    if not isinstance(events, list) or not events:
        raise ValueError("input replay must contain button events")
    result = []
    for event in events:
        if not isinstance(event, dict):
            raise ValueError("invalid replay event")
        ms, buttons = event.get("millisecond"), event.get("buttons")
        if type(ms) is not int or not 0 <= ms < milliseconds:
            raise ValueError("replay time must be an integer inside the discovery interval")
        if type(buttons) is not int or not 0 <= buttons <= 7:
            raise ValueError("replay buttons must be the A/B/C bit mask 0..7")
        if result and ms <= result[-1][0]:
            raise ValueError("replay event times must increase strictly")
        result.append((ms, buttons))
    return result
