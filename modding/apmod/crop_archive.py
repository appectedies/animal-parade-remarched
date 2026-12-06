"""Crop model archives: cg/3d/crp/{all,spring,summer,automn,winter}.cmp.

Each archive is a pBin whose first chunk ("DAT") lists the model IDs (u32 count, then one u32 per
model: u16 group, u16 number; group 0 crops, 1 trees, 2 rocks and ore veins) and whose other chunks
("CMP") are the models themselves, complete .cmp files, in the same order. crp.dat's model table
refers to crop models by (group, number); the game loads all five archives and searches them
(loader main.dol 0x80084D30, which sizes its tables from the count, so archives may grow).

pBin layout: 0x00 "pBin", 1, 1, -1, 0x20 (table offset), chunk count; 0x18 chunk 0's size and offset;
then one 16-byte entry per chunk from 0x20: tag, 0, and the next chunk's size and offset (zero for the
last). Chunks follow the table, each starting 32-byte aligned.
"""
import re
import struct

from . import model as M

ARCHIVES = ["all", "spring", "summer", "automn", "winter"]


def _align(x, a=32):
    return (x + a - 1) // a * a


def parse(buf):
    ch = M.chunks(buf)
    if not ch or ch[0][0] != "DAT" or any(t != "CMP" for t, _, _ in ch[1:]):
        raise ValueError("not a crop model archive")
    _, off, size = ch[0]
    n = struct.unpack_from(">I", buf, off)[0]
    ids = struct.unpack_from(f">{n}I", buf, off + 4)
    if n != len(ch) - 1:
        raise ValueError("crop archive: ID count doesn't match the model count")
    return {"header": bytes(buf[:0x18]),
            "models": [{"group": i >> 16, "number": i & 0xFFFF, "data": bytes(buf[o:o + s])}
                       for i, (_, o, s) in zip(ids, ch[1:])]}


def build(doc):
    models = doc["models"]
    n = len(models) + 1
    dat = struct.pack(f">I{len(models)}I", len(models), *((m["group"] << 16) | m["number"] for m in models))
    chunks = [(b"DAT", dat)] + [(b"CMP", m["data"]) for m in models]
    pos = _align(0x20 + 16 * n)
    layout = []
    for tag, data in chunks:
        layout.append((tag, pos, len(data)))
        pos = _align(pos + len(data))
    out = bytearray(pos)
    out[:0x18] = doc["header"]
    struct.pack_into(">I", out, 0x14, n)
    struct.pack_into(">2I", out, 0x18, layout[0][2], layout[0][1])
    for k, (tag, off, size) in enumerate(layout):
        nxt = layout[k + 1] if k + 1 < n else (b"", 0, 0)
        struct.pack_into(">4s4x2I", out, 0x20 + 16 * k, tag, nxt[2], nxt[1])
        out[off:off + size] = chunks[k][1]
    return bytes(out[:layout[-1][1] + layout[-1][2]])


def find(docs, number, group=0):
    """(archive name, index) of a model in {archive name: parsed archive}, or None."""
    for name, doc in docs.items():
        for k, m in enumerate(doc["models"]):
            if m["group"] == group and m["number"] == number:
                return name, k
    return None


def renumber(data, old, new):
    """Rename the model's own names that carry its number (T_CRP041_KABU -> T_CRP300_KABU), so a copy
    doesn't share texture/material names with its original. Names keep their length."""
    if old > 999 or new > 999:
        return data
    pat = re.compile(rf"CRP{old:03d}(?=_|Shape|$)")
    renames = {}
    for tag, off, size in M.chunks(data):
        secs = M.fipa_sections(data, off) or []
        for stag, so, ss in secs:
            if stag == "FNTD":
                for kind, entries in M.parse_names(data, so).items():
                    for name in entries.values():
                        if pat.search(name):
                            renames[name] = pat.sub(f"CRP{new:03d}", name)
    return M.rename(data, renames) if renames else data
