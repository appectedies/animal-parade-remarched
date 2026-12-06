"""Generic pBin container: header (0x00 "pBin", 1, 1, -1, 0x20 table offset, chunk count; 0x18 chunk 0's
size and offset), one 16-byte entry per chunk from 0x20 (tag, 0, next chunk's size and offset), chunks
32-byte aligned after the table. Used by .tak talk files (DAT + MPC) and others."""
import struct

from . import model as M


def _align(x, a=32):
    return (x + a - 1) // a * a


def parse(buf):
    return {"header": bytes(buf[:0x18]),
            "chunks": [[tag, bytes(buf[off:off + size])] for tag, off, size in M.chunks(buf)]}


def build(doc):
    chunks = doc["chunks"]
    n = len(chunks)
    pos = _align(0x20 + 16 * n)
    layout = []
    for tag, data in chunks:
        layout.append((tag.encode().ljust(4, b"\0")[:4], pos, len(data)))
        pos = _align(pos + len(data))
    out = bytearray(pos)
    out[:0x18] = doc["header"]
    struct.pack_into(">I", out, 0x14, n)
    struct.pack_into(">2I", out, 0x18, layout[0][2], layout[0][1])
    for k, (tag, off, size) in enumerate(layout):
        nxt = layout[k + 1] if k + 1 < n else (b"", 0, 0)
        struct.pack_into(">4s4x2I", out, 0x20 + 16 * k, tag, nxt[2], nxt[1])
        out[off:off + size] = chunks[k][1]
    return bytes(out)
