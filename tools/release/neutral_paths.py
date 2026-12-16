#!/usr/bin/env python3
"""neutral_paths.py RELEASE_DIR ZIG_DIR: takes the building computer's folder names out of a release.

Compilers leave full source paths in libraries and programs (asserts, file names), and Python in its
__pycache__. The folder that holds both this repository and Zig is replaced by a made-up one of the same
length, so nothing in the files moves. Stops if the home folder's name is still found anywhere after that."""
import os
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent.parent
out, zig = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
old = os.path.commonpath([REPO, zig])
home = str(Path.home())
if len(old) < 8:   # (nothing but / or /home in common)
    old = home
new = "/build".ljust(len(old), "_")
changed, left = 0, []
for f in sorted(out.rglob("*")):
    if not f.is_file() or f.is_symlink():
        continue
    data = f.read_bytes()
    clean = data.replace(old.encode(), new.encode())
    if clean != data:
        st = f.stat()
        f.write_bytes(clean)   # (the mode stays; the times are put back)
        os.utime(f, ns=(st.st_atime_ns, st.st_mtime_ns))
        changed += 1
    if home.encode() in clean:
        left.append(str(f.relative_to(out)))
if left:
    sys.exit(f"{home} is still in: " + ", ".join(left[:10]))
print(f"build paths taken out of {changed} files")
