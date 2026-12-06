"""Make the radish field models from your own copy of the game (the files it writes contain game
assets, so they aren't shipped with the mod):

    python3 mods/example-radish/make_radish.py GAME_FILES

GAME_FILES is the extracted disc's "files" folder. Writes, next to this script, radish.png (the turnip
texture with the bulb repainted red, fading to a white tip) and radish_1.glb .. radish_5.glb (the five
turnip growth stages, CRP037-041, with the bulb narrowed into a round radish) for the field, and
radish_item.png, radish_item_good.png / radish_item.glb (the harvested turnip, FRM024, repainted red and given a thin root
tip) for the item, which is also its icon.
"""
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1]))
from apmod import crop_archive, gltf, model as M  # noqa: E402

TURNIP = [37, 38, 39, 40, 41]
BULB_ROWS = (2, 28)         # texture rows of the bulb (64x64 texture, right of column 23)
BULB_COLUMN = 23
NARROW = 0.68               # bulb width relative to the turnip's


def repaint(img):
    out = img.astype(np.float64).copy()
    h = img.shape[0] / 64
    for y in range(int(BULB_ROWS[0] * h), int(BULB_ROWS[1] * h)):
        row = y / h
        # red body, fading to a white tip at the bottom of the bulb (rows 8-11) and in the paler band below
        white = np.clip((row - 8) / 4, 0, 1) if row < 12 else (0.15 if row < 16 else 0.55)
        x0 = int(BULB_COLUMN * h)
        lum = out[y, x0:, :3].mean(1, keepdims=True) / 255
        red = np.array([185, 18, 42]) * (0.5 + 0.55 * lum)
        tip = np.array([245, 225, 230]) * (0.7 + 0.3 * lum)
        out[y, x0:, :3] = red * (1 - white) + tip * white
    return np.clip(out, 0, 255).astype(np.uint8)


def repaint_item(img):
    """FRM024's texture: rows 0-20 (of 64) are the green cut top, the rest the body down to the bottom."""
    out = img.astype(np.float64).copy()
    h = img.shape[0] / 64
    for y in range(int(20 * h), img.shape[0]):
        row = y / h
        white = np.clip((row - 50) / 10, 0, 1)
        lum = out[y, :, :3].mean(1, keepdims=True) / 255
        red = np.array([185, 18, 42]) * (0.45 + 0.6 * lum)
        tip = np.array([245, 228, 232]) * (0.75 + 0.25 * lum)
        out[y, :, :3] = red * (1 - white) + tip * white
    return np.clip(out, 0, 255).astype(np.uint8)


def radish_shape(pos, uv):
    """Turnip -> radish: a little narrower, and the flat bottom pulled down into a thin root tip."""
    y = pos[:, 1]
    pos[:, [0, 2]] *= 0.85
    bottom = y < 0.1
    taper = np.clip((0.1 - y) / 0.08, 0, 1)[bottom]
    pos[bottom, 0] *= 1 - 0.55 * taper
    pos[bottom, 2] *= 1 - 0.55 * taper
    pos[y < 0.025, 1] = -0.16                    # the bottom point becomes the tip of the root
    return pos


def bulb_shape(pos, uv):
    """Field models: narrow the bulb (vertices textured from the bulb band, below the leaves)."""
    row = (uv[:, 1] % 1.0) * 64
    bulb = (uv[:, 0] > BULB_COLUMN / 64) & (row >= BULB_ROWS[0]) & (row < BULB_ROWS[1]) & (pos[:, 1] < 0.3)
    pos[bulb, 0] *= NARROW
    pos[bulb, 2] *= NARROW
    return pos


def reshape(glb_path, shape):
    """Move the vertices of an exported .glb with shape(positions, texcoords) -> positions."""
    data = bytearray(Path(glb_path).read_bytes())
    jl = struct.unpack_from("<I", data, 12)[0]
    import json
    doc = json.loads(data[20:20 + jl])
    binoff = 20 + jl + 8
    for mesh in doc["meshes"]:
        for prim in mesh["primitives"]:
            pa, ua = (doc["accessors"][prim["attributes"][k]] for k in ("POSITION", "TEXCOORD_0"))
            po = binoff + doc["bufferViews"][pa["bufferView"]]["byteOffset"]
            uo = binoff + doc["bufferViews"][ua["bufferView"]]["byteOffset"]
            pos = np.frombuffer(data, "<f4", pa["count"] * 3, po).reshape(-1, 3).copy()
            uv = np.frombuffer(data, "<f4", ua["count"] * 2, uo).reshape(-1, 2)
            pos = shape(pos, uv)
            data[po:po + pos.nbytes] = pos.astype("<f4").tobytes()
            pa["min"], pa["max"] = pos.min(0).tolist(), pos.max(0).tolist()
    js = json.dumps(doc, separators=(",", ":")).encode()
    js += b" " * (-len(js) % 4)
    rest = data[20 + jl:]
    out = struct.pack("<3I", 0x46546C67, 2, 12 + 8 + len(js) + len(rest)) + struct.pack("<2I", len(js), 0x4E4F534A) + js + rest
    Path(glb_path).write_bytes(out)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    spring = crop_archive.parse((Path(sys.argv[1]) / "cg/3d/crp/spring.cmp").read_bytes())
    docs = {"spring": spring}
    for stage, number in enumerate(TURNIP, 1):
        _, k = crop_archive.find(docs, number)
        model = M.load(spring["models"][k]["data"])
        out = HERE / f"radish_{stage}.glb"
        gltf.export_glb(model, out, f"radish_{stage}")
        reshape(out, bulb_shape)
        print("wrote", out.name)
        if stage == 1:
            Image.fromarray(repaint(model["textures"][0]), "RGBA").save(HERE / "radish.png")
            print("wrote radish.png")
    item = M.load((Path(sys.argv[1]) / "cg/3d/itm/FRM/FRM024.cmp").read_bytes())
    gltf.export_glb(item, HERE / "radish_item.glb", "radish_item")
    reshape(HERE / "radish_item.glb", radish_shape)
    Image.fromarray(repaint_item(item["textures"][0]), "RGBA").save(HERE / "radish_item.png")
    # the second texture is a brighter copy used for Good quality and up (model-table level byte 1)
    Image.fromarray(repaint_item(item["textures"][1]), "RGBA").save(HERE / "radish_item_good.png")
    print("wrote radish_item.glb, radish_item.png, radish_item_good.png")


if __name__ == "__main__":
    main()
