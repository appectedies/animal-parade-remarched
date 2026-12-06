"""Make the test's textures from your own copy of the game (they hold game art, so they aren't
shipped with the mod):

    python3 mods/test-house-themes/make_textures.py GAME_FILES

GAME_FILES is the extracted disc's "files" folder. For every theme at House Lv. 2-4 it writes
roof_<theme>_<level>.png (the outside's roof texture, T_PCLv<level>_b0, painted purple) and
inside_<theme>_<level>.png (the interior's main texture, INS..._BASE_1, tinted green), keeping each
picture's shading.
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1]))
from apmod import model as M, house_themes as H  # noqa: E402


def tint(img, rgb, amount):
    tex = img.astype(np.float64)
    lum = tex[..., :3].mean(2, keepdims=True) / 255
    painted = np.array(rgb) * (0.3 + 0.95 * lum)
    out = tex.copy()
    out[..., :3] = np.clip(tex[..., :3] * (1 - amount) + painted * amount, 0, 255)
    return out.astype(np.uint8)


def texture(path, pick):
    m = M.load(path.read_bytes())
    for name, img in zip(m["texture_names"], m["textures"]):
        if pick(name):
            return name, img
    raise SystemExit(f"{path.name}: no texture found")


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    files = Path(sys.argv[1])
    for t, theme in enumerate(H.THEMES):
        for level in H.LEVELS:
            f = H.files(t, level)
            _, roof = texture(files / f["outside"], lambda n: n == f"T_PCLv{level}_b0")
            Image.fromarray(tint(roof, (150, 60, 200), 1.0), "RGBA").save(HERE / f"roof_{theme}_{level}.png")
            _, base = texture(files / f["inside"], lambda n: n.endswith("_BASE_1"))
            Image.fromarray(tint(base, (90, 200, 110), 0.6), "RGBA").save(HERE / f"inside_{theme}_{level}.png")
    print("wrote", len(H.THEMES) * len(H.LEVELS) * 2, "textures to", HERE)


if __name__ == "__main__":
    main()
