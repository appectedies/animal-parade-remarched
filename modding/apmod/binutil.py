"""Shared helpers for Animal Parade's big-endian, fixed-width-UTF-16 data files."""

import base64


def read_text(buf, offset, size):
    """Read a zero-terminated UTF-16BE string from a fixed-size slot."""
    raw = buf[offset:offset + size]
    for i in range(0, size, 2):
        if raw[i] == 0 and raw[i + 1] == 0:
            raw = raw[:i]
            break
    return raw.decode("utf-16-be")


def write_text(text, size, what="text"):
    """Encode a string into a zero-padded UTF-16BE slot. The game needs room
    for the terminating zero, so the limit is (size / 2 - 1) characters."""
    data = text.encode("utf-16-be")
    if len(data) > size - 2:
        raise ValueError(
            f"{what} is too long: {len(text)} characters, the limit is {size // 2 - 1}: {text!r}")
    return data + b"\0" * (size - len(data))


def check_slot(buf, offset, size, text):
    """True when re-encoding `text` reproduces the slot exactly. Some slots hold
    leftover bytes after the terminator, which a plain re-encode would drop."""
    try:
        return write_text(text, size) == bytes(buf[offset:offset + size])
    except ValueError:
        return False


def b64(data):
    return base64.b64encode(bytes(data)).decode("ascii")


def unb64(text):
    return base64.b64decode(text)
