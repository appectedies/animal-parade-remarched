"""Masks for the player's children's skin in the native port (its Character tab, "Children's skin"): where
the skin is on every texture that shows one of the player's children, found from the player's own copy of
the game. `apmod.py looks-masks` makes them with the player's own (apmod/looks.py), or alone with
`--children` (into a folder that already has the player's masks: only the children's part is made again).

What shows a child (all as loose textures; the models are shared):
- cg/3d/chr/tex/<STAGE>/<STAGE>_head_tcNN and _facial_tcNN: head (face, hair, hands, legs; 256x512) and
  expression sheet (256x256) of the seven stages: BABY, the toddlers LITB and LITG, and the older BOYA, BOYB,
  GIRLA and GIRLB. NN is the parent the child takes after: 0 and 1 the player (never used: a child takes
  after its other parent), then the spouses in the order of param/chara/ChDL_Chd.cd6 (SPOUSES). The
  versions differ only in hair and eye colour, so one mask does for all 22, and what differs between them is
  exactly the hair and the iris;
- <STAGE>_SM_body / _WI_body: the outfits. Bare skin shows on five of each girl's;
- cg/2d/face_icon/child/icon_CHR_064-203: the map markers, 20 spouses x 7 stages.

index.json gets
    "children": {"version": 1,
                 "textures": {"<readable name>": {"mask": "<file>.png", "skin": [r, g, b], "tc": NN or -1}},
                 "spouses": {"<talk number>": {"skin": [r, g, b], "tc": NN}},
                 "players": {"<look>": [r, g, b]},
                 "odd_eyes": {"<talk number>": [hue, saturation and value as parts of the left eye's]}}
The mask has the port's layout (blue = skin; green, on the expression sheets, the open eyes' irises). All colours are the skin's on the lit part of the face (_face),
so that a child given a parent's skin shows the parent's colour; a stage's sheet and outfits use its head's.
"""
import json
from pathlib import Path

import numpy as np
from PIL import Image

from . import looks, model, tpl

VERSION = 1
STAGES = ("BABY", "LITB", "LITG", "BOYA", "BOYB", "GIRLA", "GIRLB")
# talk number -> (tc, model cg/3d/chr/model/HRK)
SPOUSES = {k: (k + 1, 7 * (k - 1)) for k in range(1, 17)}
SPOUSES.update({60: (18, 112), 52: (19, 113), 61: (20, 114), 59: (21, 115)})
EYE = np.s_[76:174, 18:92]
OPEN_EYES = ((0, 0), (0, 1), (1, 0))  # an expression sheet's cells with an open eye
ODD_EYES = (61,)                # spouses with eyes of two colours (the Wizard)
ICONS = (64, 20)                # first icon_CHR number, spouses per stage
BARE = ("SM_body_tc04", "WI_body_tc00", "WI_body_tc01", "WI_body_tc05", "WI_body_tc07")   # the girls'


def _tex(path):
    """A character's loose texture (.tex: a FIPA FTEX with one TPL)."""
    buf = Path(path).read_bytes()
    (_, fmt, w, h, data, pal, pf, _), = tpl.parse_tpl(buf[buf.index(b"\0\x20\xaf\x30"):], 0)
    return tpl.decode(fmt, data, w, h, pal, pf)


def _load(files, name, clean):
    """A texture of cg/3d/chr/tex by its name; the cleaned copy when there is one (clean/tex/<STAGE>/
    <name>_tex/*.png beside the player's PCC folder's parent)."""
    stage = name.split("_")[0]
    if clean:
        for base in (Path(clean), Path(clean).parent, Path(clean).parent.parent):
            for f in sorted((base / "tex" / stage / f"{name}_tex").glob("*.png")):
                return np.asarray(Image.open(f).convert("RGBA"))
    return _tex(Path(files) / "cg/3d/chr/tex" / stage / f"{name}.tex")


def _face(rgb, big):
    """The skin's colour on the lit part of a face, as it shows in the game (always the upper left of its
    texture): on a 512x512 body texture (big) or a child's 256x512 head. A patch of the cheek says what is
    skin; of all the skin there, the middle of the light half (faces are shaded differently, so one patch
    alone would compare a lit cheek with a shaded one)."""
    y0, y1, x0, x1 = (158, 184, 24, 62) if big else (172, 200, 20, 60)
    cheek = np.median(rgb[y0:y1, x0:x1].reshape(-1, 3), axis=0)
    area = rgb[40:200, :110 if big else 100].reshape(1, -1, 3)
    h, s, v = looks.hsv(area)
    ch, cs, cv = (float(x.flat[0]) for x in looks.hsv(cheek.reshape(1, 1, 3)))
    skin = area[(looks._hue_d(h, ch) < 0.03) & (abs(s - cs) < 0.18) & (v > cv - 0.25)]
    order = np.argsort(skin @ [0.30, 0.59, 0.11])
    n = len(order)
    return skin[order[int(n * 0.70):int(n * 0.80)]].mean(axis=0)


def _differs(pics):
    """How much of each texel is hair or iris: what changes between the versions (0-1)."""
    a = np.stack([p[..., :3].astype(float) for p in pics])
    return np.clip((a.max(0) - a.min(0)).max(-1) / 48, 0, 1)


def _hairline(pics, keep):
    """keep (0-1) with its edge to the hair as soft as the painted hairline: a texel there is as much skin
    as it isn't hair, and that is how much less than the hair itself it differs between the versions."""
    a = np.stack([p[..., :3].astype(float) for p in pics])
    d = (a.max(0) - a.min(0)).max(-1)
    full = np.percentile(d[d > 60], 40) if (d > 60).any() else 255.0
    edge = looks.dilate(keep, 7) & (d > 6)
    w = keep.astype(float)
    w[edge] = np.clip(1 - d[edge] / full, 0, 1)
    gap = looks.dilate(keep, 3) & ~keep & ~edge & looks.dilate(d > 6, 4)    # (what the compression left between them)
    w[gap] = 1
    return w


def _sheet(rgb, alpha, iris, white):
    """The skin (0-1) on an expression sheet: all of it but the open eyes and mouths. The dark lines (lashes,
    brows) count as skin: darkening them a little doesn't show, a rim of the old skin around them would.
    An open eye is an ellipse around the iris, with `white` more texels of eye-white (left, right)."""
    h, s, v = looks.hsv(np.clip(rgb, 0, 1))
    mouth = ((h < 0.045) | (h > 0.95)) & (s > 0.55) & (v > 0.25)
    mouth[:, :rgb.shape[1] // 4] &= np.arange(len(mouth))[:, None] >= len(mouth) // 2   # (eyes above)
    lab, n = looks.label(mouth)
    mouth = np.isin(lab, np.flatnonzero(looks.sizes(lab, n) >= 12) + 1)
    w = (alpha & ~looks.fill_holes(looks.closing(mouth, 1))).astype(float)
    T = rgb.shape[0] // 4
    y, x = np.mgrid[0:T, 0:T]
    for r, c in OPEN_EYES:
        tile = np.s_[r * T:(r + 1) * T, c * T:(c + 1) * T]
        ys, xs = np.nonzero(looks.opening(iris[tile] > 0.4, 1))
        if not len(ys):
            continue
        y0, y1, x0, x1 = ys.min() - 3, ys.max() + 1.5, xs.min(), xs.max()
        cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
        ax = np.where(x < cx, cx - x0 + white[0], x1 - cx + white[1])
        # (a little rounder than an ellipse)
        d = (abs(x - cx) / ax) ** 2.05 + (abs(y - cy) / ((y1 - y0) / 2)) ** 2.05
        w[tile] = np.minimum(w[tile], np.clip((d - 0.92) / 0.16, 0, 1))
    return w


def _irises(differs):
    """The irises (pupils and lights too) of a sheet's open eyes: what differs between the versions, filled."""
    out = np.zeros(differs.shape, bool)
    T = differs.shape[0] // 4
    for r, c in OPEN_EYES:
        tile = np.s_[r * T:(r + 1) * T, c * T:(c + 1) * T]
        found = looks.fill_holes(looks.closing(looks.opening(differs[tile] > 0.25, 1), 2))
        out[tile] = looks.opening(found, 6)      # (without the odd texel of eye-white beside it)
    return out


def _odd_eye(files, spouse):
    """How a spouse's right eye differs from the left, whose face sheet has a row of eyes for each: its hue,
    and its saturation and brightness as parts of the left one's."""
    m = model.load((Path(files) / f"cg/3d/chr/model/HRK/HRK{spouse:03d}.cmp").read_bytes())
    sheet = next(t for t, n in zip(m["textures"], m["texture_names"]) if n == "T_Mouth")[..., :3] / 255
    T = sheet.shape[0] // 8
    eyes = []
    for row in (0, 1):
        px = sheet[row * T:(row + 1) * T, :2 * T].reshape(1, -1, 3)
        h, s, v = looks.hsv(px)
        ok = (h > 0.12) & (h < 0.45) & (s > 0.35) & (v > 0.25)
        eyes.append([float(np.median(x[ok])) for x in (h, s, v)])
    left, right = eyes
    return [round(right[0], 4), round(right[1] / left[1], 4), round(right[2] / left[2], 4)]


def _skin(rgb, alpha, no, ref, least, fill=0, most=0.70):
    """The skin on one texture: like ref in hue, in patches of at least `least` texels, without `no`;
    dark lines painted on the skin (brows, nostrils, fingers: gaps of up to `fill` texels) belong to it."""
    h, s, v = looks.hsv(np.clip(rgb, 0, 1))
    rh, rs, rv = (float(x.flat[0]) for x in looks.hsv(np.asarray(ref, float).reshape(1, 1, 3)))
    like = alpha & (no < 0.1) & (looks._hue_d(h, rh) < 0.06) & (s > 0.10) & (s < most) & (v > 0.35)
    lab, n = looks.label(like)
    keep = np.isin(lab, np.flatnonzero(looks.sizes(lab, n) >= least) + 1)
    if fill:
        lab, n = looks.label(~keep)
        gaps = np.flatnonzero(looks.sizes(lab, n) <= fill) + 1
        keep |= np.isin(lab, gaps) & (no < 0.1) & alpha
    return keep


def make(files, out, log=print, clean=None):
    """Writes the children's masks into out and their part of its index.json (which must exist)."""
    files, out = Path(files), Path(out)
    index = json.loads((out / "index.json").read_text(encoding="utf-8"))
    textures = {}
    count = 0

    def save(file, keep, iris=None):
        nonlocal count
        img = np.zeros(keep.shape + (3,))
        img[..., 2] = np.clip(looks.gauss(keep.astype(float), 0.5, "nearest"), 0, 1)
        if iris is not None:
            img[..., 1] = np.minimum(np.clip(looks.gauss(iris.astype(float), 0.5, "nearest"), 0, 1), 1 - img[..., 2])
        Image.fromarray((img * 255 + 0.5).astype(np.uint8), "RGB").save(out / file, optimize=True)
        count += 1

    def colour(c):
        return [round(float(x), 4) for x in c]

    refs = {}
    for stage in STAGES:
        heads = [_load(files, f"{stage}_head_tc{i:02d}", clean) for i in range(22)]
        rgb = heads[2][..., :3].astype(float) / 255
        ref = refs[stage] = _face(rgb, False)
        no = looks.dilate(_differs(heads) > 0.25, 1).astype(float)
        h, s, v = looks.hsv(np.clip(rgb, 0, 1))
        eye = np.zeros(no.shape, bool)          # the eye painted on the face (brown on every version)
        eye[EYE] = True
        no[eye & ((s > 0.52) | (s < 0.16) | (v < 0.55))] = 1
        if stage in ("BABY", "LITB", "LITG"):
            no[160:256, 192:] = 1               # the bib
        keep = _skin(rgb, heads[2][..., 3] > 100, no, ref, 1200, 40)
        keep = _hairline(heads, keep)
        file = f"child_{stage}_head.png"
        save(file, keep)
        for i in range(22):
            textures[f"cg/3d/chr/tex/{stage}/{stage}_head_tc{i:02d}/0"] = {"mask": file, "skin": colour(ref), "tc": i}
        sheets = [_load(files, f"{stage}_facial_tc{i:02d}", clean) for i in range(22)]
        rgb = sheets[2][..., :3].astype(float) / 255
        keep = _sheet(rgb, sheets[2][..., 3] > 100, _differs(sheets),
                      (3, 5) if stage == "BABY" else (4, 9) if stage[:3] == "LIT" else (3, 5))
        file = f"child_{stage}_facial.png"
        save(file, keep, _irises(_differs(sheets)))
        for i in range(22):
            textures[f"cg/3d/chr/tex/{stage}/{stage}_facial_tc{i:02d}/0"] = {"mask": file, "skin": colour(ref), "tc": i}
    for stage in ("GIRLA", "GIRLB"):
        for body in BARE:
            pic = _load(files, f"{stage}_{body}", clean)
            rgb = pic[..., :3].astype(float) / 255
            area = np.zeros(rgb.shape[:2], bool)   # the leg (winter) or the sandal's foot: the lower part
            area[360:, :] = True
            if body.startswith("WI"):
                area[:, 122:] = False
            keep = _skin(rgb, (pic[..., 3] > 100) & area, np.zeros(area.shape), refs[stage], 300, 40,
                         0.70 if body.startswith("WI") else 0.50)
            file = f"child_{stage}_{body}.png"
            save(file, keep)
            textures[f"cg/3d/chr/tex/{stage}/{stage}_{body}/0"] = {"mask": file, "skin": colour(refs[stage]), "tc": -1}
    first, per = ICONS
    for row in range(7):
        pics = []
        for i in range(per):
            p = files / f"cg/2d/face_icon/child/icon_CHR_{first + row * per + i:03d}.tpl"
            (_, fmt, w, h, data, pal, pf, _), = tpl.parse_tpl(p.read_bytes(), 0)
            pics.append(tpl.decode(fmt, data, w, h, pal, pf))
        rgb = np.median(np.stack([p[..., :3] for p in pics]), axis=0) / 255
        no = _differs(pics)
        warm = [c for c in rgb[(no < 0.1) & (pics[0][..., 3] > 200)] if c[0] > 0.9 and 0.2 < c[0] - c[2] < 0.45]
        ref = np.median(np.array(warm), axis=0)
        sat = lambda c: 1 - c.min(-1) / np.maximum(c.max(-1), 1e-6)   # (the hats are paler than the skin)
        like = (abs(rgb - ref).max(-1) < 0.16) & (sat(rgb) > sat(ref) - 0.08) & (no < 0.15) & (pics[0][..., 3] > 128)
        lab, n = looks.label(like)
        keep = np.isin(lab, np.flatnonzero(looks.sizes(lab, n) >= 4) + 1)
        if row >= 5:
            keep[:18] = False       # (the hats' ears)
        file = f"child_icon_{row}.png"
        save(file, keep)
        for i in range(per):
            textures[f"cg/2d/face_icon/child/icon_CHR_{first + row * per + i:03d}"] = {"mask": file, "skin": colour(ref), "tc": -1}

    def face(rel):
        m = model.load((files / rel).read_bytes())
        names = m["texture_names"]
        i = next(i for i, x in enumerate(names) if x and x.startswith("T_Body"))
        return colour(_face(m["textures"][i][..., :3].astype(float) / 255, True))

    spouses = {str(k): {"skin": face(f"cg/3d/chr/model/HRK/HRK{n:03d}.cmp"), "tc": tc} for k, (tc, n) in SPOUSES.items()}
    players = {look: face(f"cg/3d/chr/model/PCC/PCC{n:03d}.cmp") for look, n in looks.LOOKS.items()}
    index["children"] = {"version": VERSION, "textures": textures, "spouses": spouses, "players": players,
                         "odd_eyes": {str(k): _odd_eye(files, SPOUSES[k][1]) for k in ODD_EYES}}
    (out / "index.json").write_text(json.dumps(index, indent=1) + "\n")
    log(f"{count} masks for the children's skin")
    return count
