"""Make the Blue Cabinet's texture from your own copy of the game (the file it writes holds game art,
so it isn't shipped with the mod):

    python3 mods/test-furniture/make_textures.py GAME_FILES

GAME_FILES is the extracted disc's "files" folder. Writes blue_cabinet.png next to this script: the
small Normal cabinet's wood (cg/3d/prp/PRP063.pBin, texture T_PRP063_CLSTS) painted blue, keeping
its grain and shading.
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
    src = Path(sys.argv[1]) / "cg/3d/prp/PRP063.pBin"
    tex = M.load(src.read_bytes())["textures"][0].astype(np.float64)
    lum = tex[..., :3].mean(2, keepdims=True) / 255          # the wood's light and dark (grain, edges)
    blue = np.array([60, 120, 215]) * (0.35 + 0.9 * lum)      # painted blue, shaded the same way
    out = tex.copy()
    out[..., :3] = np.clip(blue, 0, 255)
    Image.fromarray(out.astype(np.uint8), "RGBA").save(HERE / "blue_cabinet.png")
    print("wrote", HERE / "blue_cabinet.png")


if __name__ == "__main__":
    main()
