"""Recolors one of the four player looks: writes recolored copies of the look's body texture (T_Body)
for all 27 outfits, from your own disc, and the mod.json that lists them. Ships no game data.

    python3 mods/recolor-look/make.py ["../Animal Parade Files/DATA/files"]

settings.json: {"looks": {"girl_a": {"hair": "#EDCC78", "eyes": "#3A7BD5"}, ...}} (hair and eyes are each
optional); the looks are boy_a, girl_a, boy_b and
girl_b (the four on the new-game screen: girl A has long hair, girl B short). Then run apmod.py build.

How the player is drawn: each look is 27 complete models (one per outfit, cg/3d/chr/model/PCC), each
with one 512x512 texture holding skin, hair, eyes and clothes. The hair is found by the hair mesh's
own texture area (its UVs) plus hair-colored pixels in the face corner of the texture (the hairline and
the hair behind the neck are painted on the face mesh), leaving out the painted eye. Each pixel keeps
its shading: the new color is scaled by the pixel's brightness relative to the hair's average
(highlights above the average are softened so light patches, like the boys' crown, don't turn white).
"""
import json
import sys
from pathlib import Path

import matplotlib.colors as mc
import numpy as np
from PIL import Image, ImageDraw
from scipy import ndimage

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT))
from apmod import model, tpl  # noqa: E402

LOOKS = {"boy_a": 0, "girl_a": 27, "boy_b": 121, "girl_b": 148}   # first model of each look's 27 outfits


def hair_weights(m, tex):
    """0-1 weight per texel: how much of it is hair."""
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
    tex = np.clip(tex, 0, 1)
    hsv = mc.rgb_to_hsv(tex)
    h, s, v = hsv[..., 0], hsv[..., 1], hsv[..., 2]
    core = hair_uv & (v < 0.8)
    if core.sum() < 100:
        return None, None
    hh, hs, vref = np.median(h[core]), np.median(s[core]), np.median(v[core])
    hue_d = np.minimum(abs(h - hh), 1 - abs(h - hh))
    like = (hue_d < 0.03) & (abs(s - hs) < 0.22) & (v < 0.92) & (v > 0.12)
    region = ndimage.binary_dilation(hair_uv, iterations=6)
    corner = np.zeros((H, W), bool)
    corner[:H // 2, :W // 2] = True                  # the face and hairline sit in the top-left quarter
    eye = np.zeros((H, W), bool)
    eye[H * 85 // 512:H * 160 // 512, W * 15 // 512:W * 100 // 512] = True
    # outside the hair mesh only dark, clearly-hair pixels: the face mesh also paints the scalp (a skin
    # patch with a darker hair swirl), and tan skin is close to brown hair in hue
    dark = v < min(0.64, vref + 0.12)
    cand = ((like & region) | (like & corner & dark)) & ~eye
    lab, n = ndimage.label(cand)
    sizes = ndimage.sum(cand, lab, range(1, n + 1))
    keep = np.isin(lab, [i + 1 for i, sz in enumerate(sizes) if sz >= 400 * H * W // 512 // 512])
    # second pass: hair-hued highlights touching the hair found so far (too light for the dark rule)
    keep |= like & ndimage.binary_dilation(keep, iterations=3) & (corner | region) & ~eye & (v < vref + 0.3)
    keep = ndimage.binary_fill_holes(ndimage.binary_closing(keep, iterations=2))
    for row in (2, 1, 0):         # the texture's top rows (seen as a dot at the crown) follow the row below
        keep[row] |= keep[row + 1]
    w = ndimage.gaussian_filter(keep.astype(float), 0.8, mode="nearest")
    # outside the hair mesh's area, fade out lighter (part skin) edge pixels so no light rim appears
    # (only at the hair's outer edge: highlights inside the hair keep their full weight)
    inside = ndimage.binary_erosion(keep, iterations=2, border_value=1)
    w = np.where(region | inside, w, w * np.clip((min(0.70, vref + 0.18) - v) / 0.12, 0, 1))
    return w, vref


def recolor(tex, w, vref, target):
    v = mc.rgb_to_hsv(tex)[..., 2]
    r = v / vref
    r = np.where(r > 1, 1 + (r - 1) * 0.35, r)     # keep shadows, soften highlights (no blown-out white)
    new = np.clip(target[None, None, :] * r[..., None], 0, 1)
    return tex * (1 - w[..., None]) + new * w[..., None]


def iris_in(tex, box):
    """Weights for the iris inside box (y0, y1, x0, x1): the non-skin blob nearest the middle is the eye;
    inside it, everything but the near-black lash line and the bluish/white eye-white, holes filled
    (pupil, highlights). None unless it looks like an open iris (tall, compact, not touching the box edge)."""
    y0, y1, x0, x1 = box
    sub = tex[y0:y1, x0:x1]
    h, s, v = np.moveaxis(mc.rgb_to_hsv(np.clip(sub, 0, 1)), -1, 0)
    skin = (v > 0.8) & (s < 0.5) & ((h < 0.15) | (h > 0.95))
    lab, k = ndimage.label(ndimage.binary_opening(~skin, iterations=1))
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
    lab, k = ndimage.label(ndimage.binary_opening(iris, iterations=1))
    if k == 0:
        return None
    iris = lab == (np.argmax(ndimage.sum(lab > 0, lab, range(1, k + 1))) + 1)
    iris = ndimage.binary_fill_holes(ndimage.binary_closing(iris, iterations=2))
    ys, xs = np.nonzero(iris)
    hh, ww = np.ptp(ys) + 1, np.ptp(xs) + 1
    if iris.sum() < 30 or not 0.35 < ww / hh < 3.0 or iris.sum() / (hh * ww) < 0.4:
        return None
    if hh < 0.15 * (y1 - y0) or ys.min() == 0 or xs.min() == 0 or xs.max() == (x1 - x0) - 1:
        return None
    w = np.zeros(tex.shape[:2])
    w[y0:y1, x0:x1] = ndimage.gaussian_filter(iris.astype(float), 0.6)
    return w


def hue_swap(tex, w, target):
    """Eyes: keep each pixel's brightness, take the target's hue, scale saturation (highlights stay white)."""
    tex = np.clip(tex, 0, 1)
    hsv = mc.rgb_to_hsv(tex)
    th, ts, tv = mc.rgb_to_hsv(target[None, None, :])[0, 0]
    sref = np.median(hsv[..., 1][w > 0.5]) if (w > 0.5).any() else 0.5
    new = hsv.copy()
    new[..., 0] = th
    new[..., 1] = np.clip(hsv[..., 1] / max(sref, 1e-3) * ts, 0, 1)
    new[..., 2] = np.clip(hsv[..., 2] * (0.6 + 0.4 * tv / 0.6), 0, 1)
    return tex * (1 - w[..., None]) + mc.hsv_to_rgb(new) * w[..., None]


# the expression sheet (4x4 tiles): open, half-open and second open eye; the other tiles are winks,
# closed eyes, brows and mouths
EYE_TILES = [(0, 0), (0, 1), (1, 0)]
# HUD portraits (cg/2d/face_icon/pc/icon_CHR_00N.tpl, 48x48), eye boxes (x0, x1, y0, y1) measured by hand
PORTRAITS = {"boy_a": (1, [(7, 15, 22, 30), (21, 29, 21, 29)]),
             "girl_a": (2, [(8, 16, 22, 31), (22, 32, 22, 30)]),
             "boy_b": (3, [(8, 16, 23, 31), (20, 29, 23, 31)]),
             "girl_b": (4, [(8, 16, 23, 31), (22, 32, 23, 31)])}


def recolor_portrait(rgba, boxes, hair, eyes):
    a = rgba[..., 3] > 128
    tex = rgba[..., :3].astype(float) / 255
    h, s, v = np.moveaxis(mc.rgb_to_hsv(tex), -1, 0)
    eyebox = np.zeros(a.shape, bool)
    for x0, x1, y0, y1 in boxes:
        eyebox[y0:y1, x0:x1] = True
    hue_d = lambda c: np.minimum(abs(h - c), 1 - abs(h - c))
    out = tex
    if hair is not None:
        strong = a & ((h < 0.12) | (h > 0.95)) & (s > 0.45) & (v > 0.12) & (v < 0.8) & ~eyebox
        lab, n = ndimage.label(strong)
        core = lab == (np.argmax(ndimage.sum(strong, lab, range(1, n + 1))) + 1)
        hh = np.median(h[core])
        vlo = max(0.08, np.percentile(v[core], 5) * 0.7)
        like = a & (hue_d(hh) < 0.04) & (s > 0.3) & (v > vlo) & (v < 0.92) & ~eyebox
        lab, n = ndimage.label(like)
        hairm = np.isin(lab, np.unique(lab[core & like])) & (lab > 0)
        top = np.mgrid[0:a.shape[0], 0:a.shape[1]][0] < a.shape[0] * 0.45
        for _ in range(2):           # lighter highlights of the same hue next to the hair, upper part only
            hairm |= a & (hue_d(hh) < 0.04) & (s > 0.28) & (v >= 0.5) & top & ~eyebox & \
                ndimage.binary_dilation(hairm, iterations=1)
        vref = np.median(v[hairm])
        r = v / vref
        r = np.where(r > 1, 1 + (r - 1) * 0.35, r)
        out = np.where(hairm[..., None], np.clip(hair[None, None, :] * r[..., None], 0, 1), out)
    if eyes is not None:
        irism = eyebox & a & ((h < 0.13) | (h > 0.93)) & (s > 0.3) & (v > 0.1) & (v < 0.85)
        out = hue_swap(out, irism.astype(float), eyes)
    return np.concatenate([(out * 255 + 0.5).astype(np.uint8), rgba[..., 3:]], axis=2)



# 2D busts: the HUD (cg/2d/lyt/menu_FLD_000?.arc, image FLD_000?_PC.tpl: 4 expressions of 64x96) and the
# save/load screen (menu_OTHR_001a.arc, OTHR_001_PC.tpl: the four looks side by side, 72x88 each).
# Eye boxes (x0, x1, y0, y1) measured by hand; the head sits in the same place in every expression.
HUD = {"boy_a": ("a", [(26, 36, 31, 43), (39, 49, 31, 43)]),
       "boy_b": ("b", [(13, 24, 33, 44), (32, 42, 33, 44)]),
       "girl_a": ("c", [(13, 23, 33, 45), (30, 40, 33, 45)]),
       "girl_b": ("d", [(13, 22, 32, 43), (28, 38, 32, 43)])}
SAVE = {"boy_a": (0, [(29, 39, 35, 48), (43, 53, 35, 48)]),
        "girl_a": (1, [(19, 29, 38, 51), (36, 46, 38, 51)]),
        "boy_b": (2, [(15, 25, 36, 48), (32, 42, 36, 48)]),
        "girl_b": (3, [(14, 24, 39, 51), (32, 42, 39, 51)])}


def recolor_bust(rgba, boxes, hair, eyes, hair_bottom):
    """One head: hair (the largest hair-hued area above hair_bottom, outside the eye boxes, with its
    lighter highlights) and eyes (iris-colored pixels inside the eye boxes)."""
    a = rgba[..., 3] > 100
    tex = rgba[..., :3].astype(float) / 255
    h, s, v = np.moveaxis(mc.rgb_to_hsv(tex), -1, 0)
    H, W = a.shape
    eyebox = np.zeros((H, W), bool)
    for x0, x1, y0, y1 in boxes:
        eyebox[y0:y1, x0:x1] = True
    above = np.mgrid[0:H, 0:W][0] < hair_bottom
    hue_d = lambda c: np.minimum(abs(h - c), 1 - abs(h - c))
    skin = a & (v > 0.78) & (s < 0.45) & ((h < 0.15) | (h > 0.95))
    out = tex
    if hair is not None:
        strong = a & above & ~eyebox & ((h < 0.12) | (h > 0.95)) & (s > 0.4) & (v > 0.12) & (v < 0.85)
        lab, n = ndimage.label(strong)
        core = lab == (np.argmax(ndimage.sum(strong, lab, range(1, n + 1))) + 1)
        hh = np.median(h[core])
        vlo = max(0.08, np.percentile(v[core], 5) * 0.7)
        like = a & above & ~eyebox & (hue_d(hh) < 0.035) & (s > 0.28) & (v > vlo) & (v < 0.93)
        lab, n = ndimage.label(like)
        hm = np.isin(lab, np.unique(lab[core & like])) & (lab > 0)
        for _ in range(2):
            hm |= a & above & ~eyebox & ~skin & (hue_d(hh) < 0.035) & (s > 0.2) & (v >= 0.5) & \
                ndimage.binary_dilation(hm, iterations=1)
        # small gaps inside the hair (the pale shine band); not big ones (a face ringed by hair and chin line)
        holes = ndimage.binary_fill_holes(hm) & ~hm & above & ~eyebox & a
        lab, n = ndimage.label(holes)
        sizes = ndimage.sum(holes, lab, range(1, n + 1))
        hm |= np.isin(lab, [i + 1 for i, sz in enumerate(sizes) if sz <= 120])
        vref = np.median(v[hm])
        r = v / vref
        r = np.where(r > 1, 1 + (r - 1) * 0.35, r)
        w = ndimage.gaussian_filter(hm.astype(float), 0.5)
        out = out * (1 - w[..., None]) + np.clip(hair[None, None, :] * r[..., None], 0, 1) * w[..., None]
    if eyes is not None:
        iris = eyebox & a & ((h < 0.13) | (h > 0.93)) & (s > 0.3) & (v > 0.12) & (v < 0.88) & ~skin
        # irises are solid; closed-eye and lid lines are thin, so they drop out here
        iris = ndimage.binary_dilation(ndimage.binary_opening(iris, iterations=1), iterations=1) & iris
        out = hue_swap(out, ndimage.gaussian_filter(iris.astype(float), 0.4), eyes)
    return np.concatenate([(np.clip(out, 0, 1) * 255 + 0.5).astype(np.uint8), rgba[..., 3:]], axis=2)


def archive_image(files, arc, name):
    from apmod import u8
    buf = (files / "cg/2d/lyt" / arc).read_bytes()
    off, size = u8.find(buf, name)
    (_, fmt, w, h, data, pal, pf, _), = tpl.parse_tpl(buf[off:off + size], 0)
    return tpl.decode(fmt, data, w, h, pal, pf)


def main():
    files = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT.parent / "Animal Parade Files/DATA/files")
    settings = json.loads((HERE / "settings.json").read_text())
    for old in [*HERE.glob("PCC*.png"), *HERE.glob("portrait_*.png"), *HERE.glob("hud_*.png"), *HERE.glob("save_*.png")]:
        old.unlink()
    textures, images, archive_images, summary = {}, {}, {}, []
    save_strip = None
    for look, colors in settings["looks"].items():
        if look not in LOOKS:
            raise SystemExit(f"settings.json: looks are {', '.join(LOOKS)}")
        hair = np.array(mc.to_rgb(colors["hair"])) if colors.get("hair") else None
        eyes = np.array(mc.to_rgb(colors["eyes"])) if colors.get("eyes") else None
        summary.append(f"{look}" + "".join(f" {k} {colors[k]}" for k in ("hair", "eyes") if colors.get(k)))
        for n in range(LOOKS[look], LOOKS[look] + 27):
            rel = f"cg/3d/chr/model/PCC/PCC{n:03d}.cmp"
            m = model.load((files / rel).read_bytes())
            names = m.get("texture_names", [])
            body = next((x for x in names if x and x.startswith("T_Body")), None)
            if body is None:
                print(f"PCC{n:03d}: no body texture, skipped")
                continue
            rgba = m["textures"][names.index(body)]
            tex = rgba[..., :3].astype(float) / 255
            if hair is not None:
                w, vref = hair_weights(m, tex)
                if w is None:
                    print(f"PCC{n:03d}: no hair found")
                else:
                    tex = recolor(tex, w, vref, hair)
            entry = {}
            if eyes is not None:
                H = tex.shape[0]
                w = iris_in(tex, (H * 80 // 512, H * 165 // 512, H * 10 // 512, H * 105 // 512))
                if w is None:
                    print(f"PCC{n:03d}: no eye found on the body texture")
                else:
                    tex = hue_swap(tex, w, eyes)
                sheet_name = next((x for x in names if x and x != body and m["textures"][names.index(x)].shape[0] == 256), None)
                if sheet_name:
                    srgba = m["textures"][names.index(sheet_name)]
                    sheet = srgba[..., :3].astype(float) / 255
                    T = sheet.shape[0] // 4
                    for r_, c_ in EYE_TILES:
                        w = iris_in(sheet, (r_ * T, (r_ + 1) * T, c_ * T, (c_ + 1) * T))
                        if w is not None:
                            sheet = hue_swap(sheet, w, eyes)
                    img = np.concatenate([(sheet * 255 + 0.5).astype(np.uint8), srgba[..., 3:]], axis=2)
                    Image.fromarray(img, "RGBA").save(HERE / f"PCC{n:03d}_{sheet_name}.png")
                    entry[sheet_name] = f"PCC{n:03d}_{sheet_name}.png"
            img = np.concatenate([(tex * 255 + 0.5).astype(np.uint8), rgba[..., 3:]], axis=2)
            Image.fromarray(img, "RGBA").save(HERE / f"PCC{n:03d}_{body}.png")
            entry[body] = f"PCC{n:03d}_{body}.png"
            textures[rel] = entry
        num, boxes = PORTRAITS[look]
        rel = f"cg/2d/face_icon/pc/icon_CHR_{num:03d}.tpl"
        (_, fmt, w_, h_, data, pal, pf, _), = tpl.parse_tpl((files / rel).read_bytes(), 0)
        portrait = recolor_portrait(tpl.decode(fmt, data, w_, h_, pal, pf), boxes, hair, eyes)
        Image.fromarray(portrait, "RGBA").save(HERE / f"portrait_{look}.png")
        images[rel] = f"portrait_{look}.png"
        letter, boxes = HUD[look]
        arc, name = f"menu_FLD_000{letter}.arc", f"FLD_000{letter}_PC.tpl"
        strip = archive_image(files, arc, name)
        fw = strip.shape[1] // 4
        for k in range(4):
            strip[:, k * fw:(k + 1) * fw] = recolor_bust(strip[:, k * fw:(k + 1) * fw], boxes, hair, eyes,
                                                         int(strip.shape[0] * 0.61))
        Image.fromarray(strip, "RGBA").save(HERE / f"hud_{look}.png")
        archive_images[f"cg/2d/lyt/{arc}"] = {name: f"hud_{look}.png"}
        col, boxes = SAVE[look]
        if save_strip is None:
            save_strip = archive_image(files, "menu_OTHR_001a.arc", "OTHR_001_PC.tpl")
        sw = save_strip.shape[1] // 4
        save_strip[:, col * sw:(col + 1) * sw] = recolor_bust(save_strip[:, col * sw:(col + 1) * sw], boxes, hair,
                                                              eyes, int(save_strip.shape[0] * 0.68))
    if save_strip is not None:
        Image.fromarray(save_strip, "RGBA").save(HERE / "save_screen.png")
        archive_images["cg/2d/lyt/menu_OTHR_001a.arc"] = {"OTHR_001_PC.tpl": "save_screen.png"}
    mod = {"name": "Recolored looks (" + "; ".join(summary) + ")",
           "priority": 20,
           "description": "Made by make.py from settings.json: recolors player looks' hair and eyes in all their outfits the map marker, the HUD bust and the save screen.",
           "textures": textures,
           "images": images,
           "archive_images": archive_images}
    (HERE / "mod.json").write_text(json.dumps(mod, indent=1) + "\n")
    print(f"wrote {len(textures)} textures and mod.json")


if __name__ == "__main__":
    main()
