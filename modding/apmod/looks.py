"""Masks for recolouring the player's looks in the native port (its Character tab): where the hair and
the eyes are on every texture that shows the player, found from the player's own copy of the game.

    apmod.py looks-masks GAME_FILES OUT_DIR

writes OUT_DIR/index.json and one PNG per texture and look: red = how much of a texel is hair, green =
how much is iris, blue = how much is skin (0-255; the three add up to at most 255). index.json:
    {"version": 3, "textures": {"<readable texture name>": {"<look>": {"mask": "<file>.png",
                                 "hair_v": <the hair's median brightness>, "eye_s": <the iris's median saturation>,
                                 "skin": <the skin's median colour, sRGB 0-1>}}}}
The readable names are the texture-pack ones (apmod/texnames.py); the port finds the textures by them.
The looks are boy_a, girl_a, boy_b and girl_b (the four on the new-game screen).

What shows the player:
- 3D: each look is 27 models (one per outfit, cg/3d/chr/model/PCC), each with a 512x512 body texture
  (skin, hair, eyes and clothes: T_Body) and a 256x256 sheet of eye, brow and mouth expressions (T_BrowL);
- 2D: the map marker (cg/2d/face_icon/pc/icon_CHR_001-004, 48x48), the HUD bust (cg/2d/lyt/
  menu_FLD_000a-d.arc, FLD_000?_PC: 4 expressions; a boy A, b boy B, c girl A, d girl B) and the save
  screen (menu_OTHR_001a.arc, OTHR_001_PC: the four looks side by side).

Finding the hair on a body texture: the hair mesh's own texture area (its UVs), plus hair-coloured
pixels in the face corner of the texture (the hairline and the hair behind the neck are painted on the
face mesh), leaving out the painted eye. The iris: the non-skin blob in the eye area, minus the lash line
and the eye-white. The 2D pictures use eye boxes measured by hand.

Finding the skin: on a body texture, the face, arm, hand and leg meshes' texture areas (and the body's,
for necks and bare shoulders), the texels close to the face's own skin colour (more leeway in shadow),
in patches whose typical colour is skin too (gloves - most outfits have white work gloves - and
cream-coloured clothes are left out). On an
expression sheet and the 2D pictures, the most common light skin colour there and what is like it.
The 2D pictures are small and cel-shaded: their skin masks are rough (clothes of a similar colour), the
first place hand edits help.

Only numpy and Pillow (a release's bundled Python has those): the few image operations needed are below.
"""
import json
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

from . import model, tpl, u8

VERSION = 3   # (2: the busts' pale shine band counts as hair; 3: skin, the blue channel)
LOOKS = {"boy_a": 0, "girl_a": 27, "boy_b": 121, "girl_b": 148}   # first model of each look's 27 outfits

# ---- image operations (as scipy.ndimage does them, with its default 4-neighbour structure)


def _grow(m, border=False):
    """m and its 4 neighbours (OR); outside the image counts as border."""
    p = np.pad(m, 1, constant_values=border)
    return p[1:-1, 1:-1] | p[:-2, 1:-1] | p[2:, 1:-1] | p[1:-1, :-2] | p[1:-1, 2:]


def _shrink(m, border=False):
    p = np.pad(m, 1, constant_values=border)
    return p[1:-1, 1:-1] & p[:-2, 1:-1] & p[2:, 1:-1] & p[1:-1, :-2] & p[1:-1, 2:]


def dilate(m, n=1):
    for _ in range(n):
        m = _grow(m)
    return m


def erode(m, n=1, border=False):
    for _ in range(n):
        m = _shrink(m, border)
    return m


def closing(m, n=1):
    return erode(dilate(m, n), n)


def opening(m, n=1):
    return dilate(erode(m, n), n)


def label(m):
    """Connected areas of m (4 neighbours): (labels 1..n, 0 outside m; n)."""
    H, W = m.shape
    big = H * W
    lab = np.where(m, np.arange(big).reshape(H, W), big)
    while True:
        p = np.pad(lab, 1, constant_values=big)
        low = np.minimum.reduce([lab, p[:-2, 1:-1], p[2:, 1:-1], p[1:-1, :-2], p[1:-1, 2:]])
        low = np.where(m, low, big)
        flat = np.append(low.ravel(), big)
        low = flat[np.minimum(low, big)]         # jump to the neighbour's label (converges much faster)
        low = np.where(m, low, big)
        if np.array_equal(low, lab):
            break
        lab = low
    roots, inv = np.unique(lab.ravel(), return_inverse=True)
    out = inv.reshape(H, W) + 1
    out[~m] = 0
    n = len(roots) - (1 if roots[-1] == big else 0)
    return out, n


def sizes(lab, n):
    return np.bincount(lab.ravel(), minlength=n + 1)[1:]


def fill_holes(m):
    """m with the areas it encloses filled (background not reaching the image edge)."""
    lab, n = label(~m)
    edge = np.unique(np.concatenate([lab[0], lab[-1], lab[:, 0], lab[:, -1]]))
    return m | ~np.isin(lab, edge[edge > 0])


def gauss(a, sigma, mode="reflect"):
    r = int(4 * sigma + 0.5)
    x = np.arange(-r, r + 1)
    k = np.exp(-0.5 * (x / sigma) ** 2)
    k /= k.sum()
    pad = "edge" if mode == "nearest" else "symmetric"
    a = a.astype(float)
    p = np.pad(a, ((r, r), (0, 0)), mode=pad)
    a = sum(k[i] * p[i:i + a.shape[0]] for i in range(2 * r + 1))
    p = np.pad(a, ((0, 0), (r, r)), mode=pad)
    return sum(k[i] * p[:, i:i + a.shape[1]] for i in range(2 * r + 1))


def hsv(rgb):
    """rgb (..., 3) in 0-1 -> h, s, v in 0-1 (as matplotlib.colors.rgb_to_hsv)."""
    r, g, b = np.moveaxis(rgb, -1, 0)
    v = rgb.max(-1)
    d = v - rgb.min(-1)
    s = np.where(v > 0, d / np.where(v > 0, v, 1), 0)
    dd = np.where(d > 0, d, 1)
    h = np.where(v == r, (g - b) / dd, np.where(v == g, 2 + (b - r) / dd, 4 + (r - g) / dd))
    h = np.where(d > 0, (h / 6) % 1, 0)
    return h, s, v


# ---- finding hair and eyes


def hair_weights(m, tex):
    """0-1 weight per texel of a body texture: how much of it is hair; and the hair's median brightness."""
    H, W = tex.shape[:2]
    im = Image.new("L", (W, H), 0)
    draw = ImageDraw.Draw(im)
    for mesh in m["meshes"]:
        # the main hair mesh only: hair_hide (a small patch shown under hats) is mostly skin, so it's
        # left to the stricter dark-pixel rule below
        if mesh.get("name", "").lower() == "hairshape" and mesh["uv"]:
            for t in mesh["tris"]:
                draw.polygon([(mesh["uv"][v[3]][0] % 1 * W, mesh["uv"][v[3]][1] % 1 * H) for v in t], fill=255)
    hair_uv = np.array(im) > 0
    h, s, v = hsv(np.clip(tex, 0, 1))
    core = hair_uv & (v < 0.8)
    if core.sum() < 100:
        return None, None
    hh, hs, vref = np.median(h[core]), np.median(s[core]), np.median(v[core])
    hue_d = np.minimum(abs(h - hh), 1 - abs(h - hh))
    like = (hue_d < 0.03) & (abs(s - hs) < 0.22) & (v < 0.92) & (v > 0.12)
    region = dilate(hair_uv, 6)
    corner = np.zeros((H, W), bool)
    corner[:H // 2, :W // 2] = True                  # the face and hairline sit in the top-left quarter
    eye = np.zeros((H, W), bool)
    eye[H * 85 // 512:H * 160 // 512, W * 15 // 512:W * 100 // 512] = True
    # outside the hair mesh only dark, clearly-hair pixels: the face mesh also paints the scalp (a skin
    # patch with a darker hair swirl), and tan skin is close to brown hair in hue
    dark = v < min(0.64, vref + 0.12)
    cand = ((like & region) | (like & corner & dark)) & ~eye
    lab, n = label(cand)
    big = np.flatnonzero(sizes(lab, n) >= 400 * H * W // 512 // 512) + 1
    keep = np.isin(lab, big)
    # second pass: hair-hued highlights touching the hair found so far (too light for the dark rule)
    keep |= like & dilate(keep, 3) & (corner | region) & ~eye & (v < vref + 0.3)
    keep = fill_holes(closing(keep, 2))
    for row in (2, 1, 0):         # the texture's top rows (seen as a dot at the crown) follow the row below
        keep[row] |= keep[row + 1]
    w = gauss(keep, 0.8, "nearest")
    # outside the hair mesh's area, fade out lighter (part skin) edge pixels so no light rim appears
    # (only at the hair's outer edge: highlights inside the hair keep their full weight)
    inside = erode(keep, 2, border=True)
    w = np.where(region | inside, w, w * np.clip((min(0.70, vref + 0.18) - v) / 0.12, 0, 1))
    return w, float(vref)


def iris_in(tex, box):
    """Weights for the iris inside box (y0, y1, x0, x1): the non-skin blob nearest the middle is the eye;
    inside it, everything but the near-black lash line and the bluish/white eye-white, holes filled
    (pupil, highlights). None unless it looks like an open iris (tall, compact, not touching the box edge)."""
    y0, y1, x0, x1 = box
    h, s, v = hsv(np.clip(tex[y0:y1, x0:x1], 0, 1))
    skin = (v > 0.8) & (s < 0.5) & ((h < 0.15) | (h > 0.95))
    lab, k = label(opening(~skin, 1))
    cy, cx = (y1 - y0) / 2, (x1 - x0) / 2
    best, bd = None, 1e9
    for i in range(1, k + 1):
        comp = lab == i
        if comp.sum() < 30:
            continue
        ys, xs = np.nonzero(comp)
        d = np.hypot(ys.mean() - cy, xs.mean() - cx) - np.sqrt(comp.sum())
        if d < bd:
            best, bd = comp, d
    if best is None:
        return None
    sclera = ((h > 0.35) & (h < 0.75) & (s > 0.04)) | ((s < 0.12) & (v > 0.75))
    iris = best & ~(v < 0.22) & ~sclera & ((h < 0.15) | (h > 0.93)) & (s > 0.18)
    lab, k = label(opening(iris, 1))
    if k == 0:
        return None
    iris = lab == (np.argmax(sizes(lab, k)) + 1)
    iris = fill_holes(closing(iris, 2))
    ys, xs = np.nonzero(iris)
    hh, ww = np.ptp(ys) + 1, np.ptp(xs) + 1
    if iris.sum() < 30 or not 0.35 < ww / hh < 3.0 or iris.sum() / (hh * ww) < 0.4:
        return None
    if hh < 0.15 * (y1 - y0) or ys.min() == 0 or xs.min() == 0 or xs.max() == (x1 - x0) - 1:
        return None
    w = np.zeros(tex.shape[:2])
    w[y0:y1, x0:x1] = gauss(iris, 0.6)
    return w


# the expression sheet (4x4 tiles): open, half-open and second open eye; the other tiles are winks,
# closed eyes, brows and mouths
EYE_TILES = [(0, 0), (0, 1), (1, 0)]
# map markers (cg/2d/face_icon/pc/icon_CHR_00N.tpl, 48x48), eye boxes (x0, x1, y0, y1) measured by hand
PORTRAITS = {"boy_a": (1, [(7, 15, 22, 30), (21, 29, 21, 29)]),
             "girl_a": (2, [(8, 16, 22, 31), (22, 32, 22, 30)]),
             "boy_b": (3, [(8, 16, 23, 31), (20, 29, 23, 31)]),
             "girl_b": (4, [(8, 16, 23, 31), (22, 32, 23, 31)])}
# 2D busts: the HUD (4 expressions of 64x96) and the save/load screen (the four looks, 72x88 each); the
# head sits in the same place in every expression
HUD = {"boy_a": ("a", [(26, 36, 31, 43), (39, 49, 31, 43)]),
       "boy_b": ("b", [(13, 24, 33, 44), (32, 42, 33, 44)]),
       "girl_a": ("c", [(13, 23, 33, 45), (30, 40, 33, 45)]),
       "girl_b": ("d", [(13, 22, 32, 43), (28, 38, 32, 43)])}
SAVE = {"boy_a": (0, [(29, 39, 35, 48), (43, 53, 35, 48)]),
        "girl_a": (1, [(19, 29, 38, 51), (36, 46, 38, 51)]),
        "boy_b": (2, [(15, 25, 36, 48), (32, 42, 36, 48)]),
        "girl_b": (3, [(14, 24, 39, 51), (32, 42, 39, 51)])}


def _hue_d(h, c):
    return np.minimum(abs(h - c), 1 - abs(h - c))


def portrait_masks(rgba, boxes):
    """Map marker: (hair weight, iris weight, hair brightness)."""
    a = rgba[..., 3] > 128
    h, s, v = hsv(rgba[..., :3].astype(float) / 255)
    eyebox = np.zeros(a.shape, bool)
    for x0, x1, y0, y1 in boxes:
        eyebox[y0:y1, x0:x1] = True
    strong = a & ((h < 0.12) | (h > 0.95)) & (s > 0.45) & (v > 0.12) & (v < 0.8) & ~eyebox
    lab, n = label(strong)
    core = lab == (np.argmax(sizes(lab, n)) + 1)
    hh = np.median(h[core])
    vlo = max(0.08, np.percentile(v[core], 5) * 0.7)
    like = a & (_hue_d(h, hh) < 0.04) & (s > 0.3) & (v > vlo) & (v < 0.92) & ~eyebox
    lab, n = label(like)
    hairm = np.isin(lab, np.unique(lab[core & like])) & (lab > 0)
    top = np.mgrid[0:a.shape[0], 0:a.shape[1]][0] < a.shape[0] * 0.45
    for _ in range(2):           # lighter highlights of the same hue next to the hair, upper part only
        hairm |= a & (_hue_d(h, hh) < 0.04) & (s > 0.28) & (v >= 0.5) & top & ~eyebox & dilate(hairm, 1)
    irism = eyebox & a & ((h < 0.13) | (h > 0.93)) & (s > 0.3) & (v > 0.1) & (v < 0.85)
    return hairm.astype(float), irism.astype(float), float(np.median(v[hairm]))


def bust_masks(rgba, boxes, hair_bottom):
    """One head of a 2D bust: (hair weight, iris weight, hair brightness). Hair: the largest hair-hued area
    above hair_bottom, outside the eye boxes, with its lighter highlights; eyes: iris-coloured pixels in the boxes."""
    a = rgba[..., 3] > 100
    h, s, v = hsv(rgba[..., :3].astype(float) / 255)
    H, W = a.shape
    eyebox = np.zeros((H, W), bool)
    for x0, x1, y0, y1 in boxes:
        eyebox[y0:y1, x0:x1] = True
    above = np.mgrid[0:H, 0:W][0] < hair_bottom
    skin = a & (v > 0.78) & (s < 0.45) & ((h < 0.15) | (h > 0.95))
    strong = a & above & ~eyebox & ((h < 0.12) | (h > 0.95)) & (s > 0.4) & (v > 0.12) & (v < 0.85)
    lab, n = label(strong)
    core = lab == (np.argmax(sizes(lab, n)) + 1)
    hh = np.median(h[core])
    vlo = max(0.08, np.percentile(v[core], 5) * 0.7)
    like = a & above & ~eyebox & (_hue_d(h, hh) < 0.035) & (s > 0.28) & (v > vlo) & (v < 0.93)
    lab, n = label(like)
    hm = np.isin(lab, np.unique(lab[core & like])) & (lab > 0)
    for _ in range(2):
        hm |= a & above & ~eyebox & ~skin & (_hue_d(h, hh) < 0.035) & (s > 0.2) & (v >= 0.5) & dilate(hm, 1)
    # small gaps inside the hair (the pale shine band); not big ones (a face ringed by hair and chin line)
    holes = fill_holes(hm) & ~hm & above & ~eyebox & a
    lab, n = label(holes)
    hm |= np.isin(lab, np.flatnonzero(sizes(lab, n) <= 120) + 1)
    # the pale shine band across the top of the head: it reaches the hair's outline, so it's no hole;
    # bridged by closing the hair, only above the eyes (the forehead between the bangs stays skin)
    top = min(b[2] for b in boxes)
    hm |= closing(hm, 3) & a & (np.mgrid[0:H, 0:W][0] < top - 9)
    iris = eyebox & a & ((h < 0.13) | (h > 0.93)) & (s > 0.3) & (v > 0.12) & (v < 0.88) & ~skin
    # irises are solid; closed-eye and lid lines are thin, so they drop out here
    iris = dilate(opening(iris, 1), 1) & iris
    return gauss(hm, 0.5), gauss(iris, 0.4), float(np.median(v[hm]))


def _uv_area(m, parts, W, H):
    im = Image.new("L", (W, H), 0)
    draw = ImageDraw.Draw(im)
    for mesh in m["meshes"]:
        if mesh.get("name", "").lower().replace("shape", "") in parts and mesh["uv"]:
            for t in mesh["tris"]:
                draw.polygon([(mesh["uv"][v[3]][0] % 1 * W, mesh["uv"][v[3]][1] % 1 * H) for v in t], fill=255)
    return np.array(im) > 0


def skin_weights(m, tex, hair, eyes):
    """0-1 weight per texel of a body texture: how much of it is skin."""
    H, W = tex.shape[:2]
    h, s, v = hsv(np.clip(tex, 0, 1))
    face = _uv_area(m, {"face"}, W, H)
    area = dilate(_uv_area(m, {"face", "arm", "hand", "hands", "leg", "body"}, W, H), 3)
    limbs = dilate(_uv_area(m, {"face", "arm", "hand", "hands", "leg"}, W, H), 2)
    warm = ((h < 0.14) | (h > 0.96)) & (s > 0.08) & (s < 0.65) & (v > 0.45)
    core = face & warm & (v > 0.75)
    if hair is not None:
        core &= hair < 0.2
    if core.sum() < 200:
        return None
    hh, ss, vv = np.median(h[core]), np.median(s[core]), np.median(v[core])
    like = (_hue_d(h, hh) < 0.045) & (abs(s - ss) < 0.13 + 0.25 * np.clip(vv - v, 0, 1)) & (v > vv - 0.4)
    cand = like & area
    if hair is not None:
        cand &= hair < 0.5
    if eyes is not None:
        cand &= eyes < 0.3
    lab, n = label(cand)
    sz = sizes(lab, n)
    touch = np.bincount(lab[limbs], minlength=n + 1)[1:]
    ok = ((sz >= 60) & (touch >= 20)) | (sz >= 1500)
    for i in np.flatnonzero(ok):      # a patch whose typical colour isn't skin: gloves, cream clothes
        c = lab == i + 1
        if abs(np.median(s[c]) - ss) > 0.08 or _hue_d(np.median(h[c]), hh) > 0.025 or np.median(v[c]) < vv - 0.2:
            ok[i] = False
    keep = fill_holes(closing(np.isin(lab, np.flatnonzero(ok) + 1), 1)) & area
    if hair is not None:
        keep &= hair < 0.5
    return gauss(keep, 0.7, "nearest")


def skin_plain(rgb, alpha, exclude, min_size=20, flat=False):
    """Skin on an expression sheet (flat=False) or a 2D picture (flat=True: cel shading), from the most
    common light skin colour there; exclude: hair and eyes."""
    h, s, v = hsv(np.clip(rgb, 0, 1))
    warm = ((h < 0.14) | (h > 0.96)) & (s > 0.08) & (s < 0.5) & (v > 0.75) & alpha & ~exclude
    if warm.sum() < 30:
        return None
    hh, ss, vv = np.median(h[warm]), np.median(s[warm]), np.median(v[warm])
    if flat:
        like = alpha & ~exclude & (_hue_d(h, hh) < 0.035) & (s > 0.05) & (s < 0.42) & (v > 0.6)
    else:   # (no hole filling: the brow and closed-eye lines stay out)
        like = alpha & ~exclude & (_hue_d(h, hh) < 0.045) & (abs(s - ss) < 0.13 + 0.25 * np.clip(vv - v, 0, 1)) & (v > vv - 0.35)
    lab, n = label(like)
    keep = np.isin(lab, np.flatnonzero(sizes(lab, n) >= min_size) + 1)
    return gauss(keep, 0.5)


def _eye_s(rgb, w):
    s = hsv(np.clip(rgb, 0, 1))[1]
    return float(np.median(s[w > 0.5])) if (w > 0.5).any() else 0.5


def _archive_image(files, arc, name):
    buf = (files / "cg/2d/lyt" / arc).read_bytes()
    off, size = u8.find(buf, name)
    (_, fmt, w, h, data, pal, pf, _), = tpl.parse_tpl(buf[off:off + size], 0)
    return tpl.decode(fmt, data, w, h, pal, pf)


def _clean(clean, n, size):
    """A cleaned copy of model n's texture of this size (clean/PCCnnn_cmp/tex1_<size>x<size>_*.png, as
    Dolphin dumps them), or None. Cleaned textures (without the game's block compression) give
    smoother masks; they are only looked at, never copied."""
    if not clean:
        return None
    for f in sorted((Path(clean) / f"PCC{n:03d}_cmp").glob(f"tex1_{size}x{size}_*.png")):
        return np.asarray(Image.open(f).convert("RGBA"))
    return None


def make(files, out, log=print, clean=None):
    """Writes the masks and index.json into out (made if missing); returns the number of masks.
    clean: a folder of cleaned body textures and expression sheets (see _clean), or None."""
    files, out = Path(files), Path(out)
    out.mkdir(parents=True, exist_ok=True)
    index = {}
    count = 0

    def put(name, look, rgb, hair, eyes, hair_v, skin=None):
        nonlocal count
        if hair is None and eyes is None and skin is None:
            return
        H, W = rgb.shape[:2]
        z = np.zeros((H, W))
        hair = z if hair is None else np.clip(hair, 0, 1)
        eyes = np.minimum(z if eyes is None else np.clip(eyes, 0, 1), 1 - hair)
        skin = np.clip(np.minimum(z if skin is None else skin, 1 - hair - eyes), 0, 1)
        img = np.stack([hair, eyes, skin], -1)
        file = name.replace("/", "_") + f"-{look}.png"
        Image.fromarray((img * 255 + 0.5).astype(np.uint8), "RGB").save(out / file, optimize=True)
        ref = np.median(rgb[skin > 0.5], axis=0) if (skin > 0.5).sum() >= 10 else np.array([0.96, 0.82, 0.70])
        index.setdefault(name, {})[look] = {"mask": file, "hair_v": round(hair_v or 0.5, 4),
                                            "eye_s": round(_eye_s(rgb, eyes), 4),
                                            "skin": [round(float(x), 4) for x in ref]}
        count += 1

    for look, first in LOOKS.items():
        for n in range(first, first + 27):
            rel = f"cg/3d/chr/model/PCC/PCC{n:03d}"
            m = model.load((files / (rel + ".cmp")).read_bytes())
            names = m.get("texture_names", [])
            body = next((x for x in names if x and x.startswith("T_Body")), None)
            if body is None:
                log(f"PCC{n:03d}: no body texture")
                continue
            rgba = m["textures"][names.index(body)]
            c = _clean(clean, n, rgba.shape[0])
            tex = (rgba if c is None or c.shape != rgba.shape else c)[..., :3].astype(float) / 255
            hair, vref = hair_weights(m, tex)
            if hair is None:
                log(f"PCC{n:03d}: no hair found")
            H = tex.shape[0]
            eyes = iris_in(tex, (H * 80 // 512, H * 165 // 512, H * 10 // 512, H * 105 // 512))
            if eyes is None:
                log(f"PCC{n:03d}: no eye found on the body texture")
            put(f"{rel}/{body}", look, tex, hair, eyes, vref, skin_weights(m, tex, hair, eyes))
            sheet = next((x for x in names if x and x != body and m["textures"][names.index(x)].shape[0] == 256), None)
            if sheet:
                st = m["textures"][names.index(sheet)]
                c = _clean(clean, n, st.shape[0])
                st = (st if c is None or c.shape != st.shape else c)[..., :3].astype(float) / 255
                T = st.shape[0] // 4
                w = np.zeros(st.shape[:2])
                for r_, c_ in EYE_TILES:
                    t = iris_in(st, (r_ * T, (r_ + 1) * T, c_ * T, (c_ + 1) * T))
                    if t is not None:
                        w = np.maximum(w, t)
                alpha = m["textures"][names.index(sheet)][..., 3] > 100
                put(f"{rel}/{sheet}", look, st, None, w if w.any() else None, None, skin_plain(st, alpha, w > 0.3))
        num, boxes = PORTRAITS[look]
        rel = f"cg/2d/face_icon/pc/icon_CHR_{num:03d}"
        (_, fmt, w_, h_, data, pal, pf, _), = tpl.parse_tpl((files / (rel + ".tpl")).read_bytes(), 0)
        rgba = tpl.decode(fmt, data, w_, h_, pal, pf)
        hair, eyes, hv = portrait_masks(rgba, boxes)
        skin = skin_plain(rgba[..., :3] / 255, rgba[..., 3] > 128, (hair > 0.5) | (eyes > 0.3), 6, flat=True)
        put(rel, look, rgba[..., :3] / 255, hair, eyes, hv, skin)
        letter, boxes = HUD[look]
        strip = _archive_image(files, f"menu_FLD_000{letter}.arc", f"FLD_000{letter}_PC.tpl")
        fw = strip.shape[1] // 4
        hair, eyes, skin = (np.zeros(strip.shape[:2]) for _ in range(3))
        hvs = []
        for k in range(4):
            part = strip[:, k * fw:(k + 1) * fw]
            a, b, hv = bust_masks(part, boxes, int(strip.shape[0] * 0.61))
            hair[:, k * fw:(k + 1) * fw], eyes[:, k * fw:(k + 1) * fw] = a, b
            sk = skin_plain(part[..., :3] / 255, part[..., 3] > 100, (a > 0.5) | (b > 0.3), 10, flat=True)
            if sk is not None:
                skin[:, k * fw:(k + 1) * fw] = sk
            hvs.append(hv)
        put(f"cg/2d/lyt/menu_FLD_000{letter}/arc/timg/FLD_000{letter}_PC", look, strip[..., :3] / 255, hair, eyes,
            float(np.median(hvs)), skin)
        col, boxes = SAVE[look]
        save = _archive_image(files, "menu_OTHR_001a.arc", "OTHR_001_PC.tpl")
        sw = save.shape[1] // 4
        hair, eyes, skin = (np.zeros(save.shape[:2]) for _ in range(3))
        part = save[:, col * sw:(col + 1) * sw]
        a, b, hv = bust_masks(part, boxes, int(save.shape[0] * 0.68))
        hair[:, col * sw:(col + 1) * sw], eyes[:, col * sw:(col + 1) * sw] = a, b
        sk = skin_plain(part[..., :3] / 255, part[..., 3] > 100, (a > 0.5) | (b > 0.3), 10, flat=True)
        if sk is not None:
            skin[:, col * sw:(col + 1) * sw] = sk
        put("cg/2d/lyt/menu_OTHR_001a/arc/timg/OTHR_001_PC", look, save[..., :3] / 255, hair, eyes, hv, skin)
    same_reference(index)
    shared = shared_regions(files, out)
    (out / "index.json").write_text(json.dumps({"version": VERSION, "textures": index, "shared": shared},
                                               indent=1) + "\n")
    from . import looks_children
    return count + looks_children.make(files, out, log, clean)


def same_reference(index):
    """An expression sheet's patches (eyes, brows, mouth, with skin around them) are drawn over the face
    and match it in the game, so the sheet is painted with its outfit's body texture's reference colours
    (skin, hair_v, eye_s): the same change for both, and the patches keep matching. (The sheet's own skin
    is lighter than the body texture's, so measured separately the patches stood out as rectangles.)

    All of a look's outfits share one reference too, the middle of their measurements: the sheet is one
    texture for all of them (the game shows the first outfit's mask for it), and their heads are the same,
    so an outfit measured on its own (a pink outfit's clothes pass for skin) drew its face a different
    shade from the sheet's patches, and from its other outfits."""
    looks = {}
    for name, per in index.items():
        if "/chr/model/PCC/" in name and name.rsplit("/", 1)[1].startswith("T_Body"):
            for look, e in per.items():
                looks.setdefault(look, []).append(e["skin"])
    middle = {look: [round(float(x), 4) for x in np.median(np.array(v), axis=0)] for look, v in looks.items()}
    for name, per in index.items():
        if "/chr/model/PCC/" in name and name.rsplit("/", 1)[1].startswith("T_Body"):
            for look, e in per.items():
                e["skin"] = middle[look]
    bodies = {}
    for name, per in index.items():
        model_, tex = name.rsplit("/", 1)
        if "/chr/model/PCC/" in name and tex.startswith("T_Body"):
            bodies[model_] = per
    for name, per in index.items():
        model_, tex = name.rsplit("/", 1)
        if "/chr/model/PCC/" in name and not tex.startswith("T_Body") and model_ in bodies:
            for look, e in per.items():
                b = bodies[model_].get(look)
                if b:
                    e.update(skin=b["skin"], hair_v=b["hair_v"], eye_s=b["eye_s"])


def shared_regions(files, out):
    """The part of the body texture that all of a look's outfits have in common (the head: face, ears
    and hair), as out/shared-<look>.png (white = shared); returns {look: file}. looks-spread copies hand
    fixes in that part from one outfit's mask to the others'."""
    files, out = Path(files), Path(out)
    result = {}
    for look, first in LOOKS.items():
        texs = []
        for n in range(first, first + 27):
            m = model.load((files / f"cg/3d/chr/model/PCC/PCC{n:03d}.cmp").read_bytes())
            names = m.get("texture_names", [])
            body = next((x for x in names if x and x.startswith("T_Body")), None)
            if body is not None:
                texs.append(m["textures"][names.index(body)][..., :3].astype(int))
        size = max((t.shape for t in texs), key=lambda s: s[0])
        texs = [t for t in texs if t.shape == size]
        if len(texs) < 2:
            continue
        st = np.stack(texs)
        same = (st.max(0) - st.min(0)).max(-1) <= 12
        lab, n = label(opening(same, 2))
        if not n:
            continue
        keep = lab == 1 + int(np.argmax(sizes(lab, n)))
        file = f"shared-{look}.png"
        Image.fromarray((keep * 255).astype(np.uint8), "L").save(out / file, optimize=True)
        result[look] = file
    return result


def _parse_mask_name(name):
    """'cg_3d_chr_model_PCC_PCC027_T_Body-girl_a.png' -> (27, 'T_Body', 'girl_a'), or None."""
    import re
    m = re.fullmatch(r"cg_3d_chr_model_PCC_PCC(\d{3})_(T_\w+?)-(boy_a|girl_a|boy_b|girl_b)\.png", name)
    return (int(m[1]), m[2], m[3]) if m else None


def spread(sources, bundled, out=None, log=print):
    """Copies hand fixes from edited outfit masks to the same look's other outfits.

    sources: edited mask files (a body texture's mask or an expression sheet's). For a body texture,
    the part all of the look's outfits share (index.json "shared": the head) is copied; an expression
    sheet is the same picture in every outfit, so it's copied whole. The other outfits' masks are taken
    from out if there already, else from bundled (the masks that come with the mod builder); the results
    go into out (default: each source's own folder). A mask about to be replaced is kept in
    out/spread-backup first. Returns the number of masks written."""
    bundled = Path(bundled)
    index = json.loads((bundled / "index.json").read_text(encoding="utf-8"))
    shared = index.get("shared", {})
    count = 0
    for src in map(Path, sources):
        parsed = _parse_mask_name(src.name)
        if not parsed:
            log(f"{src.name}: not an outfit's mask (cg_3d_chr_model_PCC_PCCnnn_T_...-look.png); skipped")
            continue
        n, tex, look = parsed
        body = tex.startswith("T_Body")
        dest = Path(out) if out else src.parent
        dest.mkdir(parents=True, exist_ok=True)
        a = np.asarray(Image.open(src).convert("RGB"))
        region = None
        if body:
            if look not in shared:
                log(f"{src.name}: no shared region for {look} in {bundled / 'index.json'}; skipped")
                continue
            region = np.asarray(Image.open(bundled / shared[look]).convert("L")) > 127
        targets = []
        for name, per in index["textures"].items():
            e = per.get(look)
            p = e and _parse_mask_name(e["mask"])
            if p and p[0] != n and p[1].startswith("T_Body") == body:
                targets.append(e["mask"])
        for file in targets:
            here = dest / file
            base = here if here.is_file() else bundled / file
            if not base.is_file():
                log(f"{file}: missing; skipped")
                continue
            b = np.asarray(Image.open(base).convert("RGB"))
            H, W = max(a.shape[0], b.shape[0]), max(a.shape[1], b.shape[1])
            aa = a if a.shape[:2] == (H, W) else np.asarray(Image.fromarray(a).resize((W, H), Image.NEAREST))
            bb = b if b.shape[:2] == (H, W) else np.asarray(Image.fromarray(b).resize((W, H), Image.NEAREST))
            if region is None:
                new = aa
            else:
                r = np.asarray(Image.fromarray(region).resize((W, H), Image.NEAREST))
                new = np.where(r[..., None], aa, bb)
            if new.shape == b.shape and np.array_equal(new, b):
                continue
            if here.is_file():
                (dest / "spread-backup").mkdir(exist_ok=True)
                here.replace(dest / "spread-backup" / file)
            Image.fromarray(new.astype(np.uint8), "RGB").save(here, optimize=True)
            count += 1
        log(f"{src.name}: copied to {len(targets)} other {look} outfits")
    return count
