"""cg/3d/**/*.cmp — 3D models: meshes, materials and textures.

A .cmp file is a "pBin" archive of chunks:
  header: "pBin", u32 1, u32 1, -1, u32 0x20 (chunk table), u32 chunk count,
          u32 first chunk size, u32 first chunk offset
  chunk table, 16 bytes per chunk: tag ("FMS", "TEX", "MOT", "UVM"...), u32 0,
          then the *next* chunk's size and offset
Most chunks are "FIPA" containers (little-endian header, big-endian contents):
  "FIPA", type ("FMS", "FTEX", "FMOT"...), u16 1, u16 1, ..., u32 section count at 0x10,
  then 16 bytes per section (u32 size, u32 offset from the end of that table).

FMS sections: FMES (meshes), FNDL (node hierarchy), FMAT (materials), FNTD (node data).
FTEX sections: one GX TPL image each, in material texture-index order.

FMES: "FMES", ..., u32 mesh count at 0x10, u32 mesh offsets at 0x28 (from the FMES start).
Mesh record (offsets in it are from the record start):
  0x00 u32 3 x number of batches, u32 number of primitives (triangles + quads)
  0x08 bounding box (6 floats)
  0x20 u32 offsets: positions, normals, colors, texcoords, skin A, skin B (0 = none; see _skin)
  0x38 u16 weight-set count (skinned meshes), positions, normals, colors, texcoords, texcoord sets
  0x44 u16 flags: 0x8000 = unknown (set on e.g. BLD000's flower pots and roof snow)
  0x48 draw stream: state blocks (u16 0x8000, u16 k, k 8-byte records, 0x80 bytes of padding;
       record type 1 sets the material, u16 at +4) and batches (u16 flags, u16 vertex count, then
       per vertex u16 indices: position, normal if the mesh has normals, color if flag 0x200,
       one texcoord per material texture layer if flag 0x40; flag 0x20 = quads, else triangles).
       The first block fills 0x48-0xDC; each batch is followed by a block; a character face has
       separate groups for skin, eyes, brows and mouth.
  then zero space the game uses at load time, the arrays (each 32-byte aligned) and 0x80 spare bytes.
Positions/normals: 3 x f32; colors: RGBA8; texcoords: (u, v) f32 pairs starting 4 bytes after their
offset, v measured from the top of the image, repeat wrapping. Triangles wind clockwise as seen from
the front, the opposite of OBJ/glTF; export reverses them. apmod/model_write.py writes records back.

FNDL: u32 node count at 0x10, then 40-byte nodes from 0x28: u32 packed word, 3 x f32 translation,
3 x f32 rotation, 3 x f32 scale. Packed word: bit 31 = root node, else bits 21-30 = parent node;
bit 13 = has a mesh, bits 3-12 = mesh number. Meshes are stored in their node's local space (e.g. one
grass tuft at the origin, placed around a house by its node); export applies the node transforms.
Rotation units/order aren't confirmed yet (assumed radians, X then Y then Z).

FMAT: u32 material count at 0x10; at 0x28: u16 count, u16 count, u16 ids, then u32 offsets
(from 0x28). Material: u16 texture layers, u16 command count, then 8-byte commands;
u16 ids before the offsets map texture slots to FTEX images. Command 0x02 = bind texture (byte 1 =
layer, u16 at +4 = texture slot); 0x01 byte 2 = 2 additive blending; 0x04 byte 2 = 0 two-sided.

FNTD: original tool names: u32 count at 0x10, 12-byte entries from 0x28 (u8 kind, u24 index, u32,
u32 string offset), then the strings. Kinds: 0 node, 1 texture file, 2 texture, 3 material, 4 mesh.

Skinned (character) meshes, the node hierarchy and animations aren't decoded yet; skinned
meshes export in whatever pose their vertices are stored in.

Byte order: byte 8 of each FMS section header is 1 for big-endian (almost every model) and 0 for
little-endian, made by a PC tool (40 files: the harbour plaza FLD056-063, ground patches GRD004-022,
the FAC005 billboard, and one collision-box placeholder copied into 19 unused INS slots). The layout
is the same with the numbers little-endian, except where the PC tool packed bitfields from the other
end: batch flags are bit-mirrored (the block marker 0x8000 reads 0x0001); a node's word holds root
(bit 0), parent (bits 1-10), has-mesh (bit 11) and mesh number (bits 19-28); a name entry is u8 kind,
u8, u16 index. Material commands keep their byte positions. Textures and animations stay big-endian.
"""

import re
import struct


def chunks(buf):
    if buf[:4] != b"pBin":
        raise ValueError("not a pBin model")
    n = struct.unpack_from(">I", buf, 0x14)[0]
    size, off = struct.unpack_from(">2I", buf, 0x18)
    out = []
    for k in range(n):
        tag = buf[0x20 + 16 * k:0x24 + 16 * k].rstrip(b"\0 ").decode("latin1")
        out.append((tag, off, size))
        size, off = struct.unpack_from(">2I", buf, 0x28 + 16 * k)
    return out


def fipa_sections(buf, off):
    """Return [(tag, offset, size)] for the FIPA container at off, or None."""
    if buf[off:off + 4] != b"FIPA":
        return None
    m = struct.unpack_from("<I", buf, off + 0x10)[0]
    base = off + 0x20 + 16 * m
    out = []
    for k in range(m):
        size, so = struct.unpack_from("<2I", buf, off + 0x20 + 16 * k)
        out.append((buf[base + so:base + so + 4].decode("latin1"), base + so, size))
    return out


def byte_order(buf, section):
    """">" for a big-endian FMS section (byte 8 of its header is 1), "<" for a little-endian one."""
    return ">" if buf[section + 8] else "<"


def _mirror16(v):
    """A 16-bit word's bits in reverse order (the little-endian files' batch flags)."""
    return int(f"{v:016b}"[::-1], 2)


def parse_nodes(buf, F):
    E = byte_order(buf, F)
    n = struct.unpack_from(E + "I", buf, F + 0x10)[0]
    nodes = []
    for k in range(n):
        o = F + 0x28 + 40 * k
        w = struct.unpack_from(E + "I", buf, o)[0]
        t, r, sc = (struct.unpack_from(E + "3f", buf, o + 4 + 12 * i) for i in range(3))
        if E == ">":
            root, parent, has_mesh, mesh = w >> 31, (w >> 21) & 0x3FF, (w >> 13) & 1, (w >> 3) & 0x3FF
        else:
            root, parent, has_mesh, mesh = w & 1, (w >> 1) & 0x3FF, (w >> 11) & 1, (w >> 19) & 0x3FF
        nodes.append({"parent": None if root else parent, "mesh": mesh if has_mesh else None,
                      "translate": t, "rotate": r, "scale": sc})
    return nodes


def node_matrix(node):
    import math
    rx, ry, rz = node["rotate"]
    cx, sx, cy, sy, cz, sz = math.cos(rx), math.sin(rx), math.cos(ry), math.sin(ry), math.cos(rz), math.sin(rz)
    rot = [[cy * cz, sx * sy * cz - cx * sz, cx * sy * cz + sx * sz],
           [cy * sz, sx * sy * sz + cx * cz, cx * sy * sz - sx * cz],
           [-sy, sx * cy, cx * cy]]
    m = [[rot[i][j] * node["scale"][j] for j in range(3)] + [node["translate"][i]] for i in range(3)]
    return m + [[0.0, 0.0, 0.0, 1.0]]


def _mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def world_matrices(nodes):
    """World transform of each node (parents applied)."""
    out = [None] * len(nodes)

    def get(i, depth=0):
        if out[i] is None:
            local = node_matrix(nodes[i])
            p = nodes[i]["parent"]
            out[i] = _mul(get(p, depth + 1), local) if p is not None and p != i and depth < 64 else local
        return out[i]
    for i in range(len(nodes)):
        get(i)
    return out


def parse_materials(buf, F):
    E = byte_order(buf, F)
    n = struct.unpack_from(E + "I", buf, F + 0x10)[0]
    T = F + 0x28
    count = struct.unpack_from(E + "H", buf, T)[0]
    # texture slot -> FTEX image (e.g. a character's eye, brow and mouth slots share one face sheet)
    slot_image = struct.unpack_from(f"{E}{count}H", buf, T + 4)
    ids_end = T + 4 + 2 * count
    table = (ids_end + 3) & ~3
    mats = []
    for k in range(min(n, count)):
        o = T + struct.unpack_from(E + "I", buf, table + 4 * k)[0]
        layers, ncmd = struct.unpack_from(E + "2H", buf, o)
        textures = [None] * layers
        cmds = []
        for c in range(ncmd):
            cmd = buf[o + 4 + 8 * c:o + 12 + 8 * c]
            cmds.append(cmd.hex())
            if cmd[0] == 0x02 and cmd[1] < layers:
                slot = struct.unpack_from(E + "H", cmd, 4)[0]
                textures[cmd[1]] = slot_image[slot] if slot < len(slot_image) else slot
        mats.append({"layers": layers, "textures": textures, "commands": cmds})
    return mats


def _texcoord(buf, o, E=">"):
    """(u, v) float pairs, v measured down from the top of the image and wrapped (repeat). The array
    starts 4 bytes after its offset, so the last pair runs 4 bytes past nuv * 8."""
    return struct.unpack_from(E + "2f", buf, o + 4)


def _draw_stream(buf, R, groups, end, E=">"):
    """Walk a mesh's draw stream, which starts at record offset 0x48: state blocks
    (u16 0x8000, u16 k, k 8-byte records, 0x80 bytes of padding) and batches (u16 flags, u16 vertex
    count, then u16 indices per vertex). Record type 1 sets the material (u16 at +4). The stream holds
    `groups` batches and ends with a block. Batch flags 0x20 = quads, otherwise triangles. Returns
    [("block", offset, [records]) | ("batch", offset, flags, count, stride)], offsets from R."""
    out, pos, nb = [], 0x48, 0
    marker = b"\x80\x00" if E == ">" else b"\x01\x00"
    while pos < end:
        flags, cnt = struct.unpack_from(E + "2H", buf, R + pos)
        if E == "<":
            flags = _mirror16(flags)     # (as a big-endian file has it)
        if flags == 0x8000:
            out.append(("block", pos, [bytes(buf[R + pos + 4 + 8 * i:R + pos + 12 + 8 * i]) for i in range(cnt)]))
            pos += 4 + 8 * cnt + 0x80
            if nb == groups:
                return out
            continue
        if nb == groups or cnt == 0:
            break
        for stride in range(2, 10):      # indices per vertex; the next item is always a block
            e = pos + 4 + 2 * stride * cnt
            if e + 2 <= end and buf[R + e:R + e + 2] == marker:
                if E == ">":
                    break
                # ("01 00" is also index 1: check that a whole block follows, its padding zero)
                k = struct.unpack_from("<H", buf, R + e + 2)[0]
                pad = R + e + 4 + 8 * k
                if 1 <= k <= 32 and e + 4 + 8 * k + 0x80 <= end and not any(buf[pad:pad + 0x80]):
                    break
        else:
            raise ValueError("can't find the end of a draw batch")
        out.append(("batch", pos, flags, cnt, stride))
        nb += 1
        pos += 4 + 2 * stride * cnt
    raise ValueError("draw stream doesn't match the mesh header")


def _skin(buf, R, offs, nsets, npos, E=">"):
    """A skinned mesh's weights, per position: [[(node, weight), ...], ...]. Skin A (offset 0x30) holds
    `nsets` weight sets: u8 count, 3 zero bytes, then count x (u16 node, u16 0, f32 weight); skin B
    (offset 0x34) one u32 per position, the offset of its set in skin A counted in 4-byte words.
    Nodes are FNDL nodes (the skeleton); positions are stored in the rest pose, in model space."""
    sets, w, a = {}, 0, R + offs[4]
    for _ in range(nsets):
        c = buf[a + 4 * w]
        sets[w] = [(n, wt) for n, _z, wt in (struct.unpack_from(E + "HHf", buf, a + 4 * w + 4 + 8 * i)
                                            for i in range(c))]
        w += 1 + 2 * c
    refs = struct.unpack_from(f"{E}{npos}I", buf, R + offs[5])
    if not all(r in sets for r in refs):
        raise ValueError("skin weights don't match their sets")
    return [sets[r] for r in refs]


def parse_meshes(buf, F, materials):
    E = byte_order(buf, F)
    n = struct.unpack_from(E + "I", buf, F + 0x10)[0]
    if n > 4096:
        raise ValueError("unsupported FMES variant")
    meshes = []
    for r in struct.unpack_from(f"{E}{n}I", buf, F + 0x28):
        R = F + r
        groups_n, prims = struct.unpack_from(E + "2I", buf, R)
        bbox = struct.unpack_from(E + "6f", buf, R + 8)
        offs = struct.unpack_from(E + "6I", buf, R + 0x20)
        nbone, npos, nnrm, ncol, nuv, nuvset = struct.unpack_from(E + "6H", buf, R + 0x38)
        flags44 = struct.unpack_from(E + "H", buf, R + 0x44)[0]
        overlay = bool((flags44 if E == ">" else _mirror16(flags44)) & 0x8000)
        pos = [struct.unpack_from(E + "3f", buf, R + offs[0] + 12 * i) for i in range(npos)]
        nrm = [struct.unpack_from(E + "3f", buf, R + offs[1] + 12 * i) for i in range(nnrm)] if offs[1] else []
        col = [tuple(buf[R + offs[2] + 4 * i:R + offs[2] + 4 * i + 4]) for i in range(ncol)] if offs[2] else []
        uv = [_texcoord(buf, R + offs[3] + 8 * i, E) for i in range(nuv)] if offs[3] else []
        # vertices are stored as (pos, nrm, col, uv) index tuples; None where a batch leaves one out
        slots = {name: i for i, (name, present) in enumerate((("pos", npos), ("nrm", nnrm), ("col", ncol),
                                                               ("uv", nuv))) if present}
        stream = _draw_stream(buf, R, groups_n // 3, min(x for x in offs if x), E)
        groups, mat = [], 0
        for item in stream:
            if item[0] == "block":
                for rec in item[2]:
                    if rec[0] == 1:
                        mat = struct.unpack_from(E + "H", rec, 4)[0]
                continue
            _, o, flags, cnt, stride = item
            idx = struct.unpack_from(f"{E}{stride * cnt}H", buf, R + o + 4)
            # columns: position, normal (if the mesh has normals), color (flag 0x200), texcoords (0x40)
            has_nrm, has_col, has_uv = nnrm > 0, bool(flags & 0x200), bool(flags & 0x40)
            verts = []
            for i in range(0, stride * cnt, stride):
                v = idx[i:i + stride]
                k = 1
                n = v[k] if has_nrm else None
                k += has_nrm
                c = v[k] if has_col else None
                k += has_col
                verts.append((v[0], n, c, v[k] if has_uv else None))
            tris = []
            if flags & 0x20:                 # quads
                for i in range(0, cnt - cnt % 4, 4):
                    q = verts[i:i + 4]
                    tris += [[q[0], q[1], q[2]], [q[0], q[2], q[3]]]
            else:
                tris = [verts[i:i + 3] for i in range(0, cnt - cnt % 3, 3)]
            if groups and groups[-1]["material"] == mat:
                groups[-1]["tris"] += tris
            else:
                groups.append({"material": mat, "tris": tris})
        skin = _skin(buf, R, offs, nbone, npos, E) if nbone and offs[4] and offs[5] else None
        meshes.append({"little_endian": E == "<", "skin": skin, "bbox": bbox, "material": groups[0]["material"] if groups else 0, "overlay": overlay,
                       "bones": nbone, "pos": pos, "nrm": nrm, "col": col, "uv": uv,
                       "tris": [t for g in groups for t in g["tris"]], "groups": groups, "slots": slots})
    return meshes


def parse_textures(buf, off):
    from . import tpl   # (numpy: only for decoding textures, so building other mods doesn't need it)
    out = []
    for tag, so, size in fipa_sections(buf, off) or []:
        try:
            imgs = tpl.parse_tpl(buf, so)
        except ValueError:
            out.append(None)
            continue
        _, fmt, w, h, data, pal, pal_fmt, _ = imgs[0]
        out.append(tpl.decode(fmt, data, w, h, pal, pal_fmt))
    return out


NAME_KINDS = {0: "nodes", 1: "texture_files", 2: "textures", 3: "materials", 4: "meshes"}


def parse_names(buf, off, either_order=False):
    """FNTD: the original tool names. u32 count at 0x10, then from 0x28 count 12-byte entries
    (u8 kind, u24 index, u32, u32 string offset into the pool that follows the entries).
    Returns {kind name: {index: name}}. either_order: read a little-endian table too (u8 kind, u8,
    u16 index); texture-pack naming leaves it off, so those names stay as they were."""
    E = byte_order(buf, off) if either_order else ">"
    count = struct.unpack_from(E + "I", buf, off + 0x10)[0]
    pool = off + 0x28 + 12 * count
    out = {}
    for i in range(count):
        e = off + 0x28 + 12 * i
        word, _, so = struct.unpack_from(E + "3I", buf, e)
        if E == "<":
            word = buf[e] << 24 | struct.unpack_from("<H", buf, e + 2)[0]
        end = buf.index(b"\0", pool + so)
        out.setdefault(NAME_KINDS.get(word >> 24, word >> 24), {})[word & 0xFFFFFF] = \
            buf[pool + so:end].decode("ascii", "replace")
    return out


def load(buf):
    """Parse a .cmp model -> {"meshes": [...], "materials": [...], "textures": [RGBA arrays]}."""
    model = {"meshes": [], "materials": [], "textures": [], "nodes": []}
    for tag, off, size in chunks(buf):
        secs = fipa_sections(buf, off)
        if secs is None:
            continue
        kind = buf[off + 4:off + 8].rstrip(b"\0 ")
        if kind == b"FMS" and not model["meshes"]:
            by = {t: o for t, o, _ in secs}
            if "FMAT" in by:
                model["materials"] = parse_materials(buf, by["FMAT"])
            if "FMES" in by:
                model["meshes"] = parse_meshes(buf, by["FMES"], model["materials"])
            for mesh in model["meshes"]:
                # safety net: leave out any triangle that indexes past its arrays
                lens = {k: len(mesh[k]) for k in mesh["slots"]}
                mesh["dropped"] = 0
                for g in mesh["groups"]:
                    good = [t for t in g["tris"]
                            if all(v[i] is None or v[i] < lens[k] for v in t for k, i in mesh["slots"].items())]
                    mesh["dropped"] += len(g["tris"]) - len(good)
                    g["tris"] = good
                mesh["tris"] = [t for g in mesh["groups"] for t in g["tris"]]
            if "FNTD" in by:
                names = parse_names(buf, by["FNTD"], either_order=True)
                files = names.get("texture_files", {})
                model["texture_names"] = [files.get(i) for i in range(max(files, default=-1) + 1)]
                model["node_names"] = names.get("nodes", {})
                for key in ("materials", "meshes"):
                    for i, nm in names.get(key, {}).items():
                        if i < len(model[key]):
                            model[key][i]["name"] = nm
            if "FNDL" in by:
                model["nodes"] = parse_nodes(buf, by["FNDL"])
                worlds = world_matrices(model["nodes"])
                for node, world in zip(model["nodes"], worlds):
                    if node["mesh"] is not None and node["mesh"] < len(model["meshes"]):
                        model["meshes"][node["mesh"]]["matrix"] = world
        elif kind == b"FTEX" and not model["textures"]:
            model["textures"] = parse_textures(buf, off)
    return model


def export_obj(model, out_dir, name):
    """Write <name>.obj, <name>.mtl and one PNG per texture to out_dir."""
    from PIL import Image
    out_dir.mkdir(parents=True, exist_ok=True)
    for i, img in enumerate(model["textures"]):
        if img is not None:
            Image.fromarray(img, "RGBA").save(out_dir / f"{name}_tex{i}.png")
    with open(out_dir / f"{name}.mtl", "w", encoding="utf-8") as f:
        for m, mat in enumerate(model["materials"]):
            f.write(f"newmtl mat{m}\nKd 1 1 1\n")
            tex = next((t for t in mat["textures"] if t is not None), None)
            if tex is not None and tex < len(model["textures"]) and model["textures"][tex] is not None:
                f.write(f"map_Kd {name}_tex{tex}.png\nmap_d {name}_tex{tex}.png\n")
            f.write("\n")
    _write_obj(out_dir / f"{name}.obj", name, model["meshes"])


def _write_obj(path, name, meshes):
    with open(path, "w", encoding="utf-8") as f:
        f.write(f"mtllib {name}.mtl\n")
        vp = vt = vn = 0
        for k, m in enumerate(meshes):
            f.write(f"o {k:02d}_{m.get('name', 'mesh')}\n")
            mx = m.get("matrix")
            pos = m["pos"] if mx is None else [tuple(sum(mx[i][j] * p[j] for j in range(3)) + mx[i][3] for i in range(3))
                                              for p in m["pos"]]
            nrm = m["nrm"] if mx is None else [tuple(sum(mx[i][j] * n[j] for j in range(3)) for i in range(3))
                                              for n in m["nrm"]]
            f.writelines(f"v {x:.6f} {y:.6f} {z:.6f}\n" for x, y, z in pos)
            f.writelines(f"vt {u:.6f} {1 - v:.6f}\n" for u, v in m["uv"])
            f.writelines(f"vn {x:.6f} {y:.6f} {z:.6f}\n" for x, y, z in nrm)
            s = m["slots"]
            for g in m["groups"]:
                f.write(f"usemtl mat{g['material']}\n")
                for tri in g["tris"]:
                    parts = []
                    for v in reversed(tri):
                        p = vp + v[s["pos"]] + 1
                        t = f"{vt + v[s['uv']] + 1}" if v[s.get("uv", 0)] is not None and "uv" in s else ""
                        n = f"/{vn + v[s['nrm']] + 1}" if "nrm" in s and v[s["nrm"]] is not None else ""
                        parts.append(f"{p}/{t}{n}")
                    f.write("f " + " ".join(parts) + "\n")
            vp += len(m["pos"]); vt += len(m["uv"]); vn += len(m["nrm"])


def rename(buf, renames):
    """Return a copy of a .cmp with names in its FNTD tables replaced ({old: new}). Names are
    NUL-terminated strings addressed by offset, so a new name must be exactly as long as the old one.
    Material tags such as _FD (light hours) and _SS (seasons) are read from these names."""
    out = bytearray(buf)
    found = set()
    for tag, off, size in chunks(buf):
        for t, so, sz in fipa_sections(buf, off) or []:
            if t != "FNTD":
                continue
            for old, new in renames.items():
                o, n = old.encode(), new.encode()
                if len(o) != len(n):
                    raise ValueError(f"new name {new!r} must be {len(o)} characters, like {old!r}")
                count = struct.unpack_from(">I", buf, so + 0x10)[0]
                pool = so + 0x28 + 12 * count
                for i in range(count):
                    p = pool + struct.unpack_from(">I", buf, so + 0x28 + 12 * i + 8)[0]
                    if out[p:p + len(o) + 1] == o + b"\0":
                        out[p:p + len(n)] = n
                        found.add(old)
    missing = set(renames) - found
    if missing:
        raise ValueError(f"no name {', '.join(sorted(missing))} in this model")
    return bytes(out)


def scale_nodes(buf, scales):
    """Return a copy of a .cmp with skeleton nodes scaled ({node name: factor}, multiplying the node's own
    scale). Scaling "Bone_Root" scales a whole character - the game keeps the feet on the floor and
    held items and shadows scale along - with no code change, so it works in Dolphin as well."""
    out = bytearray(buf)
    found = set()
    for tag, off, size in chunks(buf):
        secs = fipa_sections(buf, off)
        if secs is None or buf[off + 4:off + 8].rstrip(b"\0 ") != b"FMS":
            continue
        by = {t: o for t, o, _ in secs}
        if "FNDL" not in by or "FNTD" not in by:
            continue
        F = by["FNDL"]
        E = byte_order(buf, F)
        count = struct.unpack_from(E + "I", buf, F + 0x10)[0]
        names = parse_names(buf, by["FNTD"], either_order=True).get("nodes", {})
        for i, name in names.items():
            if name in scales and i < count:
                o = F + 0x28 + 40 * i + 28
                old = struct.unpack_from(E + "3f", out, o)
                struct.pack_into(E + "3f", out, o, *(v * scales[name] for v in old))
                found.add(name)
    missing = set(scales) - found
    if missing:
        raise ValueError(f"no node {', '.join(sorted(missing))} in this model")
    return bytes(out)
