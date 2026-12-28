"""Write edited meshes back into a .cmp model (see apmod/model.py for the format).

Only the edited mesh records change. Each new record keeps its original length modulo 32, so every
later record, the FMES section and the following sections/chunks all move by a multiple of 32 and
stay aligned; the offset tables at each level (FMES record table, FIPA section table, pBin chunk
table) are then updated.

A rebuilt record keeps the original header fields we don't understand, and lays out:
  0x48 state block (material record + the original's other records), batch, end block,
  [state block, batch, end block] for each further material group,
  zero-filled space the game uses at load time (at least as much as the original, scaled up
  with the vertex count), then positions, normals, colors, texcoords, each 32-byte aligned,
  and 0x80 spare bytes after the next 32-byte boundary.
Skinned (character) meshes aren't supported yet: their skin tables would also need rebuilding.
"""
import math
import struct
from pathlib import Path

from . import model as M

BLOCK_PAD = 0x80
MAX_BATCH = 65535 - 65535 % 3


def _align(x, a=32):
    return (x + a - 1) // a * a


def _block(records):
    return struct.pack(">2H", 0x8000, len(records)) + b"".join(records) + bytes(BLOCK_PAD)


def _fms_layout(buf):
    """Locate the FMS chunk, its FMES section and the mesh records."""
    for ci, (tag, off, size) in enumerate(M.chunks(buf)):
        secs = M.fipa_sections(buf, off)
        if secs and buf[off + 4:off + 8].rstrip(b"\0 ") == b"FMS":
            si = next(i for i, s in enumerate(secs) if s[0] == "FMES")
            F, FZ = secs[si][1], secs[si][2]
            if M.byte_order(buf, F) == "<":
                raise ValueError("this model is in the little-endian layout (a PC tool's: the harbour plaza "
                                 "FLD056-063, ground patches GRD004-022, FAC005); importing into it isn't "
                                 "supported yet, only exporting")
            n = struct.unpack_from(">I", buf, F + 0x10)[0]
            recs = list(struct.unpack_from(f">{n}I", buf, F + 0x28))
            return ci, off, si, F, FZ, recs
    raise ValueError("no FMS chunk")


def build_record(buf, R, rec_len, mesh, materials):
    """New bytes for the mesh record at R (original length rec_len). mesh: {"pos", "nrm", "col", "uv",
    "groups": [{"material", "tris": [[(p, n, c, t) x 3], ...]}]} in the mesh's local space."""
    groups_n = struct.unpack_from(">I", buf, R)[0] // 3
    offs = struct.unpack_from(">6I", buf, R + 0x20)
    nbone, npos, nnrm, ncol, nuv, nuvset = struct.unpack_from(">6H", buf, R + 0x38)
    if nbone or offs[4] or offs[5]:
        raise ValueError("skinned meshes can't be imported yet")
    first = min(x for x in offs if x)
    stream = M._draw_stream(buf, R, groups_n, first)
    blocks = [it for it in stream if it[0] == "block"]
    batches = [it for it in stream if it[0] == "batch"]
    other = [r for r in blocks[0][2] if r[0] != 1]          # first block's non-material records
    mat_rec = next((r for r in blocks[0][2] if r[0] == 1), bytes.fromhex("0100000000000000"))
    end_records = blocks[1][2] if len(blocks) > 1 else [bytes.fromhex("0200008000000000")]
    flag_extra = batches[0][2] & ~(0x200 | 0x40 | 0x20) if batches else 0x400
    stream_end = stream[-1][1] + 4 + 8 * len(stream[-1][2]) + BLOCK_PAD
    old_verts = sum(b[3] for b in batches)
    reserve = first - stream_end

    has = {k: bool(mesh[k]) for k in ("nrm", "col", "uv")}
    out = bytearray(buf[R:R + 0x48])
    prims = 0
    body = bytearray()
    for gi, g in enumerate(mesh["groups"]):
        mat = g["material"]
        layers = materials[mat]["layers"] if mat < len(materials) else 1
        state = _block([mat_rec[:4] + struct.pack(">H", mat) + mat_rec[6:]] + other)
        if gi:
            body += _block(end_records) + state
        else:
            out += state
        flags = flag_extra | (0x200 if has["col"] else 0) | (0x40 if has["uv"] else 0)
        verts = [v for tri in g["tris"] for v in tri]
        for s in range(0, len(verts), MAX_BATCH):
            chunk = verts[s:s + MAX_BATCH]
            if s:
                body += _block(end_records) + state
            body += struct.pack(">2H", flags, len(chunk))
            for p, n, c, t in chunk:
                row = [p] + ([n] if has["nrm"] else []) + ([c] if has["col"] else []) + \
                      ([t] * layers if has["uv"] else [])
                body += struct.pack(f">{len(row)}H", *row)
            prims += len(chunk) // 3
    body += _block(end_records)
    if len(out) != 0xDC:
        raise ValueError("unexpected state block size")
    out += body
    new_verts = sum(3 * len(g["tris"]) for g in mesh["groups"])
    out += bytes(max(reserve, math.ceil(reserve * new_verts / max(old_verts, 1))))

    new_offs = []
    for key, fmt in (("pos", ">3f"), ("nrm", ">3f"), ("col", "4B"), ("uv", ">2f")):
        if not mesh[key]:
            new_offs.append(0)
            continue
        out += bytes(_align(R + len(out)) - (R + len(out)))   # arrays are aligned in the file
        new_offs.append(len(out))
        if key == "uv":
            out += bytes(4)                                     # texcoords start 4 bytes in
        for v in mesh[key]:
            out += struct.pack(fmt, *v)
    out += bytes(_align(R + len(out)) - (R + len(out)) + 0x80)    # records end aligned + 0x80 spare
    out += bytes((rec_len - len(out)) % 32)

    xs = list(zip(*mesh["pos"]))
    struct.pack_into(">2I", out, 0, 3 * len([1 for _ in _group_batches(mesh)]), prims)
    struct.pack_into(">6f", out, 8, *(min(a) for a in xs), *(max(a) for a in xs))
    struct.pack_into(">6I", out, 0x20, *new_offs, 0, 0)
    struct.pack_into(">6H", out, 0x38, 0, len(mesh["pos"]), len(mesh["nrm"]), len(mesh["col"]), len(mesh["uv"]),
                     nuvset if mesh["uv"] else 0)
    return bytes(out)


def _group_batches(mesh):
    for g in mesh["groups"]:
        n = 3 * len(g["tris"])
        for s in range(0, n, MAX_BATCH):
            yield g


def replace_meshes(buf, new_meshes, materials):
    """Return a copy of a .cmp with mesh records replaced ({mesh index: mesh dict})."""
    ci, C, si, F, FZ, recs = _fms_layout(buf)
    bounds = recs + [FZ]
    fmes = bytearray(buf[F:F + recs[0]])
    new_recs = []
    for k in range(len(recs)):
        R, L = F + bounds[k], bounds[k + 1] - bounds[k]
        new_recs.append(len(fmes))
        fmes += build_record(buf, R, L, new_meshes[k], materials) if k in new_meshes else buf[R:R + L]
    delta = len(fmes) - FZ
    struct.pack_into(f">{len(recs)}I", fmes, 0x28, *new_recs)
    if delta % 32:
        raise AssertionError("record sizes must change by multiples of 32")
    out = bytearray(buf[:F]) + fmes + buf[F + FZ:]

    # FIPA section table (little-endian): FMES size, later section offsets
    m = struct.unpack_from("<I", buf, C + 0x10)[0]
    for k in range(m):
        e = C + 0x20 + 16 * k
        size, so = struct.unpack_from("<2I", buf, e)
        if k == si:
            struct.pack_into("<I", out, e, size + delta)
        elif k > si:
            struct.pack_into("<I", out, e + 4, so + delta)
    return _shift_chunks(buf, out, ci, delta)


def _shift_chunks(buf, out, ci, delta):
    """pBin chunk table after chunk ci grew by delta: the header holds chunk 0's size/offset,
    table entry k the size/offset of chunk k+1."""
    for k, (tag, off, size) in enumerate(M.chunks(buf)):
        new_size = size + delta if k == ci else size
        new_off = off + delta if k > ci else off
        where = 0x18 if k == 0 else 0x28 + 16 * (k - 1)
        struct.pack_into(">2I", out, where, new_size, new_off)
    return bytes(out)


def replace_textures(buf, new_tpls):
    """Return a copy of a .cmp with FTEX images replaced ({image index: TPL bytes}). The images are
    TPL files laid end to end (32-byte aligned) after the FIPA section table."""
    for ci, (tag, C, size) in enumerate(M.chunks(buf)):
        if buf[C + 4:C + 8] == b"FTEX":
            break
    else:
        raise ValueError("model has no textures")
    secs = M.fipa_sections(buf, C)
    m = len(secs)
    base = C + 0x20 + 16 * m
    head = bytearray(buf[C:secs[0][1]])
    body = bytearray()
    for k, (_, so, sz) in enumerate(secs):
        data = new_tpls.get(k, buf[so:so + sz])
        if len(data) % 32:
            raise ValueError("TPL sizes must be multiples of 32 bytes")
        struct.pack_into("<2I", head, 0x20 + 16 * k, len(data), len(head) - (base - C) + len(body))
        body += data
    chunk = head + body
    delta = len(chunk) - size
    if delta % 32:
        raise AssertionError("texture chunk must change by a multiple of 32 bytes")
    out = bytearray(buf[:C]) + chunk + buf[C + size:]
    return _shift_chunks(buf, out, ci, delta)


def import_textures(buf, images, log=print):
    """Replace textures by name or number ({"T_lamp" or "11": RGBA array}). Each keeps its format
    (CMPR, I4, I8 or RGBA8) and header settings; the size may change (powers of two, up to 1024)."""
    from . import tpl
    m = M.load(buf)
    names = m.get("texture_names", [])
    for tag, C, size in M.chunks(buf):
        if buf[C + 4:C + 8] == b"FTEX":
            secs = M.fipa_sections(buf, C)
            break
    else:
        raise ValueError("model has no textures")
    new = {}
    for key, img in images.items():
        k = int(key) if str(key).isdigit() else (names.index(key) if key in names else None)
        if k is None or k >= len(secs):
            raise ValueError(f"no texture {key!r}; this model has: {', '.join(n or str(i) for i, n in enumerate(names))}")
        old = buf[secs[k][1]:secs[k][1] + secs[k][2]]
        fmt = tpl.parse_tpl(buf, secs[k][1])[0][1]
        a = img[..., 3]
        if fmt == 0xE and ((a > 8) & (a < 247)).mean() > 0.01:
            log(f"  note: {key} has soft transparency, but its format (CMPR) only has on/off; "
                "pixels below 50% opacity become fully transparent")
        new[k] = tpl.build_tpl(old, img)
        log(f"  texture {k} ({names[k] if k < len(names) and names[k] else '?'}): "
            f"{img.shape[1]}x{img.shape[0]} {tpl.FORMATS[fmt][0]}")
    return replace_textures(buf, new)


def load_png(path):
    import numpy as np
    from PIL import Image
    return np.asarray(Image.open(path).convert("RGBA"))


GAME_TEXTURE = "game:"   # "game:cg/3d/itm/ACC/ACC026.cmp#2" = texture 2 of that file of the player's own game


def load_texture(files, folder, source):
    """The picture a "textures" entry names: a PNG in the mod's folder, or a texture of another model of
    the game ("game:<file>#<texture name or number>"), so a mod can reuse the game's own art without
    holding a copy of it."""
    if not str(source).startswith(GAME_TEXTURE):
        return load_png(Path(folder) / source)
    rel, _, key = source[len(GAME_TEXTURE):].partition("#")
    path = (Path(files) / rel).resolve()
    if not path.is_relative_to(Path(files).resolve()) or not path.is_file():
        raise ValueError(f"{source}: no {rel} in the game's files")
    m = M.load(path.read_bytes())
    names = m.get("texture_names") or []
    k = int(key or 0) if (key or "0").isdigit() else (names.index(key) if key in names else None)
    if k is None or k >= len(m["textures"]) or m["textures"][k] is None:
        raise ValueError(f"{source}: {rel} has no texture {key!r}")
    return m["textures"][k]


def missing_files(folder, spec):
    """The files a copied model's entry ("model", "textures") names that aren't in the mod's folder."""
    named = [spec.get("model")] + [v for v in spec.get("textures", {}).values() if not str(v).startswith(GAME_TEXTURE)]
    return [Path(folder) / f for f in named if f and not (Path(folder) / f).exists()]
