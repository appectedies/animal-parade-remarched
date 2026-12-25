"""Finding the game's files by name. Each folder is searched once, however many files a build asks for."""

import os
from functools import lru_cache
from pathlib import Path


@lru_cache(maxsize=None)
def _index(root):
    out = {}
    for folder, _, names in os.walk(root):
        for name in names:
            out.setdefault(name, []).append(Path(folder) / name)
    return {name: sorted(paths) for name, paths in out.items()}


def named(root, name):
    """Every file called name under root, sorted."""
    return _index(str(root)).get(name, [])
