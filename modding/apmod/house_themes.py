"""House themes: the carpenter's remodels (orders 11-14 in param/menu/house_rebuild.dat, "RBLD":
u32 count, then 8-byte {type, building, level, theme} s16 records; type 2 = remodel) set the house's
theme, world value 0x5C (0 Casual, 1 Luxury, 2 Country, 3 Cute); its size is world value 0x55 (0-3,
the shop's House Lv. 1-4).

The house's model outside is bld_model.dat row 0 slot sum([1, 4, 4, 4][:level]) + theme (main.dol
0x80237700, the table at 0x803FB450) and inside ins.pBin interior 0 slot level*4 - 3 + theme, or 0 at
level 0 (0x80150334); both rows hold 0..12, so the files are cg/3d/bld/bld_p/BLD<slot>.cmp and
cg/3d/ins/ins_p/INS<slot>.cmp (with param/ins/info/ins_info<slot>.pBin), each used only by the house.
Lv. 1 (slot 0) is the same for every theme. Within a level the four themes are the same model with
their own pictures (the same texture names), so a theme is restyled by changing its files' textures
(or meshes) in place.

A mod's "house_themes" section:
    "house_themes": {"cute": {"3": {"outside": {"textures": {"T_PCLv3_b0": "roof.png"}, "model": "x.glb"},
                                    "inside": {"textures": {...}}}}}
is expanded into the "models" / "textures" entries of those files when the mod is loaded (the port
does the same in mod_models.cpp), so building and the port's loose files treat it like them.
"""

THEMES = ("casual", "luxury", "country", "cute")
LEVELS = (2, 3, 4)          # the shop's House Lv. 2-4 (Lv. 1 has no theme)
PARTS = {"outside": "cg/3d/bld/bld_p/BLD{:03d}.cmp", "inside": "cg/3d/ins/ins_p/INS{:03d}.cmp"}


class HouseThemeError(ValueError):
    pass


def slot(theme, level):
    """The model number (BLD / INS) of a theme (0-3) at House Lv. level (1-4)."""
    return 0 if level == 1 else 1 + 4 * (level - 2) + theme


def theme_number(key):
    k = str(key).strip().lower()
    if k in THEMES:
        return THEMES.index(k)
    if k.isdigit() and int(k) < len(THEMES):
        return int(k)
    raise HouseThemeError(f"house theme {key!r}: use one of {', '.join(THEMES)}")


def files(theme, level):
    """{"outside": BLD path, "inside": INS path} under the disc's files/."""
    n = slot(theme, level)
    return {part: fmt.format(n) for part, fmt in PARTS.items()}


def expand(doc, where="mod"):
    """A copy of the mod's doc with "house_themes" turned into "models" / "textures" entries (the
    section itself is kept, for the editors). Raises HouseThemeError on a bad theme, level or part."""
    themes = doc.get("house_themes")
    if not themes:
        return doc
    if not isinstance(themes, dict):
        raise HouseThemeError(f"{where}: house_themes must be an object")
    out = dict(doc)
    models = dict(out.get("models") or {})
    textures = {k: dict(v) for k, v in (out.get("textures") or {}).items()}
    for tkey, levels in themes.items():
        t = theme_number(tkey)
        for lkey, parts in (levels or {}).items():
            if not str(lkey).isdigit() or int(lkey) not in LEVELS:
                raise HouseThemeError(f"{where}: house theme {tkey}: level {lkey!r} "
                                      f"(House Lv. {', '.join(map(str, LEVELS))}; Lv. 1 has no theme)")
            for part, spec in (parts or {}).items():
                if part not in PARTS:
                    raise HouseThemeError(f"{where}: house theme {tkey} level {lkey}: {part!r} "
                                          "(use \"outside\" or \"inside\")")
                rel = files(t, int(lkey))[part]
                for k in spec:
                    if k not in ("model", "textures"):
                        raise HouseThemeError(f"{where}: house theme {tkey} level {lkey} {part}: unknown {k!r} "
                                              "(use \"model\" and \"textures\")")
                if spec.get("model"):
                    models[rel] = spec["model"]
                if spec.get("textures"):
                    textures.setdefault(rel, {}).update(spec["textures"])
    if models:
        out["models"] = models
    if textures:
        out["textures"] = textures
    return out


def reference(files_root):
    """Text listing each theme's files and textures (names and sizes only), for reference/."""
    from pathlib import Path
    from . import model as M
    root = Path(files_root)
    lines = ["# House themes: each theme's model files per House level, and their textures",
             "# (Lv. 1 is the same for every theme: BLD000 / INS000). Name a texture in a mod's",
             "# \"house_themes\" section: {\"cute\": {\"3\": {\"outside\": {\"textures\": {NAME: \"x.png\"}}}}}", ""]
    seen = {}
    for level in LEVELS:
        for t, name in enumerate(THEMES):
            for part, rel in files(t, level).items():
                lines.append(f"{name} Lv. {level} {part}: {rel}")
                key = (level, part)
                m = M.load((root / rel).read_bytes())
                tex = [f"{n or k} {img.shape[1]}x{img.shape[0]}" if img is not None else f"{n or k} ?"
                       for k, (n, img) in enumerate(zip(m.get("texture_names") or [], m["textures"]))]
                if seen.get(key) == tex:
                    lines.append("    (the same textures as casual's)")
                else:
                    seen.setdefault(key, tex)
                    lines += [f"    {x}" for x in tex]
        lines.append("")
    return "\n".join(lines) + "\n"
