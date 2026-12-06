"""Face expressions: the UVM chunks of a character model (.cmp).

The eyes, brows and mouth are drawn from cells of a face sheet (a 4x4 grid; for people one 256x256
texture holds every part's cells). An expression moves each part's texture coordinates to another cell.
Each UVM chunk is one expression: a FIPA "FMS" with FMOT and FNTD, the FMOT laid out as a motion
(apmod/motion.py) whose "bones" are face parts named in FNTD (kind 5) by texture - T_BrowL, T_BrowR,
T_EyeL, T_EyeR, T_Mouth (animals and pets: T_Eye) - each matched to the material of the same name
(M_EyeL...). A part entry is u8 0x16 (a texture motion), u8 channel count, u16 part number, f32 0, then
channels 9 (move across, U) and 10 (move down, V; negative = down), each a constant curve in steps of
a quarter of the sheet: one cell. A part an expression leaves out keeps its current cell.

People have 32 expressions (checked on all 369 models: villagers, shopkeepers, the player, event
characters), animals and pets 2 (eyes open, blink); no curve in any of them changes over time.
"""
import struct

from . import model as M
from . import motion

PARTS = ("BrowL", "BrowR", "EyeL", "EyeR", "Mouth")


def _role(n):
    from .motions import FACES
    if n in FACES:
        return FACES[n]
    return {16: "default (every part back to its first cell)",
            17: "talking: mouth wide open", 18: "talking: mouth half open", 19: "talking: mouth shape 3",
            20: "blink: eyes open", 21: "blink: half closed", 22: "blink: closed"}.get(n, f"extra face {n - 22}")


def role(n, count=32):
    """What expression n is for (people; animals: 0 eyes open, 1 blink)."""
    if count == 2:
        return ("eyes open", "blink")[n] if n < 2 else ""
    return _role(n)


def load(buf):
    """[{part: (du, dv)}] in file order; du, dv in sheet units (0.25 = one cell; dv < 0 = down)."""
    out = []
    for tag, off, size in M.chunks(buf):
        if tag != "UVM":
            continue
        secs = {t: o for t, o, _ in M.fipa_sections(buf, off) or []}
        if "FMOT" not in secs:
            continue
        T = secs["FMOT"] + 0x28
        names = M.parse_names(buf, secs["FNTD"]).get(5, {}) if "FNTD" in secs else {}
        nb, nc = struct.unpack_from(">2H", buf, T)
        table = struct.unpack_from(f">{nb + nc}I", buf, T + 4)
        curves = [motion.parse_curve(buf, T + table[nb + k]) for k in range(nc)]
        expr = {}
        for k in range(nb):
            o = T + table[k]
            n = buf[o + 1]
            ch = {}
            for j in range(n):
                w = struct.unpack_from(">I", buf, o + 8 + 4 * j)[0]
                ch[w >> 24] = curves[w & 0xFFFFFF]["last"]
            name = names.get(k, f"part{k}")
            expr[name[2:] if name.startswith("T_") else name] = (ch.get(9, 0.0), ch.get(10, 0.0))
        out.append(expr)
    return out


def apply(model, expr):
    """Move the face parts of a loaded model (apmod.model.load) to an expression's cells, in place.
    Returns the parts that were found. (apmod's v is measured down from the top, so down = +v.)"""
    found = set()
    mats = model["materials"]
    for mesh in model["meshes"]:
        ui = mesh["slots"].get("uv")
        if ui is None:
            continue
        for g in mesh["groups"]:
            name = mats[g["material"]].get("name", "") if g["material"] < len(mats) else ""
            part = name[2:] if name.startswith("M_") else None
            if part not in expr:
                continue
            du, dv = expr[part]
            found.add(part)
            remap = {}
            tris = []
            for t in g["tris"]:
                new = []
                for v in t:
                    i = v[ui]
                    if i is not None:
                        if i not in remap:
                            u, vv = mesh["uv"][i]
                            mesh["uv"].append((u + du, vv - dv))
                            remap[i] = len(mesh["uv"]) - 1
                        v = v[:ui] + (remap[i],) + v[ui + 1:]
                    new.append(v)
                tris.append(tuple(new) if isinstance(t, tuple) else new)
            g["tris"] = tris
        mesh["tris"] = [t for g in mesh["groups"] for t in g["tris"]]
    return found


def _part_boxes(model):
    """{part: (texture, u0, v0, u1, v1)}: where each part's first cell is (v down from the top, 0-1)."""
    out = {}
    mats = model["materials"]
    for mesh in model["meshes"]:
        ui = mesh["slots"].get("uv")
        if ui is None:
            continue
        for g in mesh["groups"]:
            mat = mats[g["material"]] if g["material"] < len(mats) else {}
            name = mat.get("name", "")
            if not name.startswith("M_"):
                continue
            uvs = [mesh["uv"][v[ui]] for t in g["tris"] for v in t if v[ui] is not None]
            tex = next((x for x in mat.get("textures", []) if x is not None), None)
            if not uvs or tex is None:
                continue
            u0, u1 = min(u for u, _ in uvs), max(u for u, _ in uvs)
            v0, v1 = min(v for _, v in uvs), max(v for _, v in uvs)
            su, sv = -(u0 // 1), -(v0 // 1)   # (stored outside 0-1 and wrapped: bring into it)
            out[name[2:]] = (tex, u0 + su, v0 + sv, u1 + su, v1 + sv)
    return out


def tile(model, exprs, n, scale=2, label=True):
    """One expression drawn as a picture (PIL image): each part's cell, brows over eyes and the mouth
    below, the right-hand parts mirrored as they are on the face; with label, its number and role
    underneath. Parts an expression leaves out show their first cell."""
    import numpy as np
    from PIL import Image, ImageDraw
    boxes = _part_boxes(model)
    parts = [p for p in ("BrowR", "BrowL", "EyeR", "EyeL", "Eye", "Mouth") if p in boxes]
    if not parts:
        raise ValueError("no face parts (M_EyeL, M_Mouth...) in this model")

    def crop(part, du, dv):
        tex, u0, v0, u1, v1 = boxes[part]
        img = model["textures"][tex]
        h, w = img.shape[:2]
        x0, y0 = int(round((u0 + du) * w)) % w, int(round((v0 - dv) * h)) % h
        cw, ch = max(1, int(round((u1 - u0) * w))), max(1, int(round((v1 - v0) * h)))
        cell = img[np.ix_([(y0 + y) % h for y in range(ch)], [(x0 + x) % w for x in range(cw)])]
        bg = np.full(cell.shape[:2] + (3,), 235, np.uint8)
        a = cell[..., 3:4] / 255.0
        return Image.fromarray((cell[..., :3] * a + bg * (1 - a)).astype(np.uint8))

    cur = {p: (0.0, 0.0) for p in parts}
    cur.update({p: v for p, v in exprs[n].items() if p in cur})
    rows = []
    for kind in ("Brow", "Eye"):
        r = [crop(p, *cur[p]) for p in parts if p.startswith(kind)]
        if len(r) == 2:
            r[0] = r[0].transpose(Image.FLIP_LEFT_RIGHT)
        if r:
            rows.append(r)
    if "Mouth" in cur:
        rows.append([crop("Mouth", *cur["Mouth"])])
    W = max(sum(im.width for im in r) for r in rows)
    H = sum(max(im.height for im in r) for r in rows)
    pic = Image.new("RGB", (W, H + (12 if label else 0)), (255, 255, 255))
    y = 0
    for r in rows:
        x = (W - sum(im.width for im in r)) // 2
        for im in r:
            pic.paste(im, (x, y))
            x += im.width
        y += max(im.height for im in r)
    if label:
        ImageDraw.Draw(pic).text((2, H), f"{n} {role(n, len(exprs))}"[:W // 6], fill=(0, 0, 0))
    return pic.resize((pic.width * scale, pic.height * scale), Image.NEAREST)


def preview(model, exprs, path, scale=2):
    """A PNG with one tile per expression (tile()), numbered with its role underneath."""
    from PIL import Image
    tiles = [tile(model, exprs, n, scale) for n in range(len(exprs))]
    cols = min(8, len(tiles))
    tw, th = max(t.width for t in tiles), max(t.height for t in tiles)
    sheet = Image.new("RGB", (cols * (tw + 4), -(-len(tiles) // cols) * (th + 4)), (200, 200, 200))
    for i, t in enumerate(tiles):
        sheet.paste(t, ((i % cols) * (tw + 4), (i // cols) * (th + 4)))
    sheet.save(path)


# the character table (param/chara/ChDL_Ppl.cd1): u32 x 2 header, then 164-byte records in schedule-file
# order (apmod.schedule.talk_to_file): a 16-byte name, 17 model groups (s32: 0 PCC, 1 HRK, 2 NPC,
# 3 EVC, -1 none), then the models' numbers in that group (the first is the everyday look)
MODEL_GROUPS = {0: "PCC", 1: "HRK", 2: "NPC", 3: "EVC"}


def character_model(files, talk_number):
    """The model file a character is drawn with (talk-file numbering: NPC_17Hrbl = 17), or None."""
    from pathlib import Path
    from .schedule import talk_to_file
    files = Path(files)
    r = talk_to_file(talk_number)
    try:
        b = (files / "param/chara/ChDL_Ppl.cd1").read_bytes()
        group, number = struct.unpack_from(">i", b, 8 + 164 * r + 16)[0], struct.unpack_from(">i", b, 8 + 164 * r + 84)[0]
    except (OSError, struct.error, TypeError):
        return None
    g = MODEL_GROUPS.get(group)
    p = files / "cg/3d/chr/model" / g / f"{g}{number:03d}.cmp" if g and number >= 0 else None
    return p if p is not None and p.exists() else None
