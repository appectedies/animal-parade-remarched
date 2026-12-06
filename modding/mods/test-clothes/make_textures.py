"""Make the test's textures from your own copy of the game (they hold game art, so they aren't
shipped with the mod):

    python3 mods/test-clothes/make_textures.py GAME_FILES

GAME_FILES is the extracted disc's "files" folder. Writes, next to this script:
- normal_<model>.png: the "Normal" outfit's body texture (T_Body) for the male and female player
  (PCC000 / PCC027) and their second set (PCC121 / PCC148), with the clothes' colours turned
  (hue +150 degrees). The face, skin and hair are left as they are: the texture's top-left quarter, and
  any soft orange or brown (skin, hair, leather) elsewhere.
- straw_hat_<model>.png: the Blue Straw Hat's texture (style 0 of ATC070 / ATC148), hue +180 degrees.
"""
import colorsys
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageFilter

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1]))
from apmod import model as M  # noqa: E402

OUTFITS = ("PCC000", "PCC121", "PCC027", "PCC148")
HATS = ("ATC070", "ATC148")


def hsv(img):
    rgb = img[..., :3].astype(np.float64) / 255
    return np.vectorize(colorsys.rgb_to_hsv, otypes=[float, float, float])(rgb[..., 0], rgb[..., 1], rgb[..., 2])


def rotate_hue(img, degrees, weight=None):
    """Turn the hue; weight(h, s, v) (0-1, on a blurred copy so regions turn as a whole) says how much."""
    h, s, v = hsv(img)
    h2 = (h + degrees / 360) % 1
    turned = np.stack(np.vectorize(colorsys.hsv_to_rgb, otypes=[float, float, float])(h2, s, v), -1) * 255
    w = np.ones(h.shape) if weight is None else weight(*hsv(np.asarray(
        Image.fromarray(img, "RGBA").filter(ImageFilter.GaussianBlur(4)))))
    res = img.copy()
    mixed = img[..., :3] * (1 - w[..., None]) + turned * w[..., None]
    res[..., :3] = np.clip(mixed, 0, 255).astype(np.uint8)
    return res


def ramp(x, lo, hi):
    return np.clip((x - lo) / (hi - lo), 0, 1)


def body(img):
    hgt, wid = img.shape[:2]
    face = np.zeros(img.shape[:2], bool)
    face[: hgt // 2, : wid // 2] = True

    def weight(h, s, v):
        colourful = ramp(s, 0.3, 0.55)                       # creams and greys stay, strong colours turn
        orange = (h > 0.02) & (h < 0.14)                     # skin, hair and leather tones...
        skin = np.where(orange, 1 - ramp(s, 0.6, 0.8), 0)    # ...unless strongly coloured
        return np.where(face, 0, colourful * (1 - skin))
    return rotate_hue(img, 150, weight)


def texture(path, k):
    return M.load(path.read_bytes())["textures"][k]


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    files = Path(sys.argv[1])
    for name in OUTFITS:
        img = texture(files / f"cg/3d/chr/model/PCC/{name}.cmp", 0)
        Image.fromarray(body(img), "RGBA").save(HERE / f"normal_{name}.png")
    for name in HATS:
        img = texture(files / f"cg/3d/atc/{name}.cmp", 0)
        Image.fromarray(rotate_hue(img, 180), "RGBA").save(HERE / f"straw_hat_{name}.png")
    print("wrote", len(OUTFITS) + len(HATS), "textures to", HERE)


if __name__ == "__main__":
    main()
