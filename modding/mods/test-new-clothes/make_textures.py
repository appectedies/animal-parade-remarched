"""Make the test's textures from your own copy of the game (they hold game art, so they aren't
shipped with the mod):

    python3 mods/test-new-clothes/make_textures.py GAME_FILES

GAME_FILES is the extracted disc's "files" folder. Writes green_hat_<model>.png next to this script:
the Blue Straw Hat's texture (style 0 of ATC070, male, and ATC148, female) painted green, keeping its
weave and shading.
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1]))
from apmod import model as M  # noqa: E402


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    for name in ("ATC070", "ATC148"):
        tex = M.load((Path(sys.argv[1]) / f"cg/3d/atc/{name}.cmp").read_bytes())["textures"][0].astype(np.float64)
        lum = tex[..., :3].mean(2, keepdims=True) / 255
        out = tex.copy()
        out[..., :3] = np.clip(np.array([70, 190, 80]) * (0.35 + 0.95 * lum), 0, 255)
        Image.fromarray(out.astype(np.uint8), "RGBA").save(HERE / f"green_hat_{name}.png")
    print("wrote 2 textures to", HERE)


if __name__ == "__main__":
    main()
