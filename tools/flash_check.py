"""Count one-frame flashes in a run's screenshots (shot_*.ppm from NWII_SHOTEVERY).

  python3 flash_check.py [RUN_DIR]

A flash = a frame that differs a lot from the frame before while the frames on either side agree.
"""
import glob, sys
import numpy as np
from PIL import Image

d = sys.argv[1] if len(sys.argv) > 1 else "."
fs = sorted(glob.glob(f"{d}/shot_*.ppm"), key=lambda f: float(f.rsplit("_", 1)[1][:-4]))
im = [np.asarray(Image.open(f).convert("L"), dtype=np.int16) for f in fs]
bad = [fs[i].rsplit("_", 1)[1][:-4] for i in range(1, len(im) - 1)
       if np.mean(np.abs(im[i - 1] - im[i + 1]) > 40) < 0.02 and np.mean(np.abs(im[i] - im[i - 1]) > 40) > 0.05]
print(len(fs), "shots", len(bad), "flashes", " ".join(bad[:12]))
