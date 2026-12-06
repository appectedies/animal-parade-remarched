"""Effects (.breff, NW4R REFF versions 10 and 11): which textures each emitter's particles use, and
how they're wrapped. Header: u32 at 0x18 + 0x18 = the emitter table (u32 size, u16 count, u16, then per
emitter: u16 name length, name, u32 offset from the table, u32 size). In an emitter, the particle's
three texture names (u16 length with the NUL, then the name) follow a u16 wrap word by 20 bytes:
texture k's wrap S in bits 4k-4k+1 and T in bits 4k+2-4k+3 (0 clamp, 1 repeat, 2 mirror). Checked
against every effect texture the port has recorded (NWII_TEXWRAP)."""
import struct

WRAP = {0: "clamp", 1: "repeat", 2: "mirror"}


def emitters(buf):
    """[(name, offset, size)]"""
    if buf[:4] != b"REFF":
        raise ValueError("not an effect file")
    t = 0x18 + struct.unpack_from(">I", buf, 0x18)[0]
    n = struct.unpack_from(">H", buf, t + 4)[0]
    p, out = t + 8, []
    for _ in range(n):
        ln = struct.unpack_from(">H", buf, p)[0]
        name = buf[p + 2:p + 2 + ln].split(b"\0")[0].decode("ascii", "replace")
        off, size = struct.unpack_from(">II", buf, p + 2 + ln)
        out.append((name, t + off, size))
        p += 2 + ln + 8
    return out


def wraps(buf, texture_names):
    """{texture name: {(wrap S, wrap T)}} over every emitter. texture_names: the names in the effect's
    texture bank (.breft), used to find each emitter's texture block."""
    out = {}
    for _, o, size in emitters(buf):
        for q in range(o + 20, o + size - 2):
            ln = struct.unpack_from(">H", buf, q)[0]
            if not (2 <= ln <= 64) or buf[q + 1 + ln] != 0:
                continue
            if buf[q + 2:q + 1 + ln].decode("ascii", "replace") not in texture_names:
                continue
            word = struct.unpack_from(">H", buf, q - 20)[0]
            r = q
            for k in range(3):
                l2 = struct.unpack_from(">H", buf, r)[0]
                name = buf[r + 2:r + 1 + l2].decode("ascii", "replace")
                r += 2 + l2
                if name:
                    out.setdefault(name, set()).add((WRAP.get(word >> 4 * k & 3, "?"),
                                                     WRAP.get(word >> 4 * k + 2 & 3, "?")))
            break
    return out
