#!/usr/bin/env python3
"""Animal Parade (RBIEE9) modding tool.

  apmod.py dump   GAME_FILES OUT_DIR                 readable JSON of items and shops
  apmod.py verify GAME_FILES                         check every supported file rebuilds exactly
  apmod.py build  GAME_FILES MODS_DIR [--dolphin DIR]  apply mods, write a Riivolution patch
  apmod.py export-model MODEL.cmp... OUT_DIR           models -> .glb (or --format obj) for Blender
                                                       (characters: --animations, --motion N, --face N)
  apmod.py expressions MODEL.cmp [--preview OUT.png]   a character's face expressions
  apmod.py import-model MODEL.cmp EDITED.glb OUT.cmp   put edited meshes from Blender back into a model
  apmod.py export-textures MODEL.cmp... OUT_DIR        model textures -> PNG (named after the originals)
  apmod.py import-textures MODEL.cmp OUT.cmp NAME=FILE.png...  replace textures
  apmod.py pack-export GAME_FILES OUT_DIR [--only PREFIX]  every game texture as PNG, under its readable
                                                       texture-pack name (for making a pack)
  apmod.py pack-rename GAME_FILES PACK OUT_DIR       copy a Dolphin texture pack, renaming its files to
                                                       readable names (the port reads both)
  apmod.py pack-wrap GAME_FILES OUT.txt [--seen FILE]  which textures the game tiles, mirrors or stretches
                                                       (the padding to upscale each with)
  apmod.py looks-masks GAME_FILES OUT_DIR [--clean DIR]  where the player's hair and eyes are (the port's Character tab)
  apmod.py looks-masks GAME_FILES OUT_DIR --children  only the masks for the children's skin
  apmod.py looks-spread MASK... [--out DIR]   copy hand fixes in one outfit's mask to the look's other outfits

GAME_FILES is the extracted disc's "files" folder (the one containing param_la/).
"""

import argparse
import json
import re
import struct
import sys
from pathlib import Path

from apmod import gamefiles, mod_settings
from apmod import item_dat, shop_dat, cook_dat, book_dat, ecp_dat, crp_dat, forage_dat, mine_dat, judge_dat, emt_dat, fishing_dat, prp_dat, model, patch
from apmod import house_themes, costume_dat

PATCH_ID = "apmod"
# packages only some mods need (models and images): module name -> package to install
OPTIONAL_PACKAGES = {"numpy": "numpy", "PIL": "Pillow"}
DEFAULT_DOLPHIN = Path.home() / ".local/share/dolphin-emu"


def text_roots(files):
    """Every folder holding a copy of the localized params: param_la/<lang>/<gender>."""
    roots = sorted(p for p in (files / "param_la").glob("*/*") if (p / "item/item.dat").exists())
    if not roots:
        sys.exit(f"no param_la/<lang>/<gender>/item/item.dat under {files}; "
                 "pass the extracted disc's 'files' folder")
    return roots


def load_json(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def save_json(path, doc):
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(doc, f, ensure_ascii=False, indent=1)
        f.write("\n")


def cmd_dump(args):
    files, out = Path(args.files), Path(args.out)
    root = files / "param_la" / args.lang / "female"
    save_json(out / "items.json", item_dat.parse((root / "item/item.dat").read_bytes()))
    for f in sorted((root / "shop/shop_item").glob("SHOP_ITEM_*.dat")):
        save_json(out / "shops" / (f.stem + ".json"), shop_dat.parse(f.read_bytes()))
    items = item_dat.parse((root / "item/item.dat").read_bytes())["items"]
    cook = cook_dat.parse((root / "menu/cook.dat").read_bytes())
    save_json(out / "recipes.json", cook)
    crops = crp_dat.parse((files / "param/crop/crp.dat").read_bytes())
    save_json(out / "crops.json", crops)
    write_crop_list(out / "crops.txt", crops, items)
    save_json(out / "identify.json", judge_dat.parse((root / "menu/item_judgment.dat").read_bytes()))
    forage = forage_dat.parse((files / "param/etc/find_item.pBin").read_bytes())
    save_json(out / "forage.json", {k: v for k, v in forage.items() if k != "_raw"})
    for f in sorted((files / "param/dungeon").glob("DungeonTable_*.dat")):
        mine = mine_dat.parse(f.read_bytes(), f.stem[-1])
        for fl in mine["floors"]:
            del fl["_raw"]
        save_json(out / "mines" / (f.stem + ".json"), mine)
    write_recipe_list(out / "recipes.txt", cook, items)
    fish = fishing_dat.parse_param((files / "param/fishing/fish_param.dat").read_bytes())
    table = fishing_dat.parse_table((files / "param/fishing/fish_table.dat").read_bytes())
    areas = fishing_dat.areas(files)
    save_json(out / "fishing.json", {"fish": fish["fish"], "areas": table["areas"], "boxes": areas})
    prp = prp_dat.parse((root / "prop/prp.dat").read_bytes())
    save_json(out / "furniture.json", [{k: v for k, v in e.items() if not k.startswith("_")} for e in prp["furniture"]])
    lines = ["# Furniture: number. name  [width x depth, kind, subkind, capacity, placement, flags]  model / variant", ""]
    for e in prp["furniture"]:
        lines.append(f"{e['index']}. {e['name']}  [{e['width']}x{e['depth']}, kind {e['kind']}, {e['subkind']}, "
                     f"{e['capacity']}, placement {e['placement']}, {e['flags']:#x}]  model {e['model']} / {e['variant']}"
                     + ("  (spare)" if e['index'] >= prp_dat.FIRST_SPARE else ""))
    (out / "furniture.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    write_fishing_list(out / "fishing.txt", fish, table, areas, items, __import__("apmod.schedule", fromlist=["x"]).map_names(files))
    (out / "house_themes.txt").write_text(house_themes.reference(files), encoding="utf-8")
    clothes = costume_dat.parse((root / "menu/costume.dat").read_bytes(), (root / "menu/costume_text.dat").read_bytes())
    lines = ["# Clothes (menu/costume.dat): record. name  [who: what, value, wardrobe tab]  model / textures",
             "# The clothing shops sell them by record number; the save has room for 470.", ""]
    look = costume_dat.looks(files, clothes)
    lines += [f"{e['index']}. {e['name']}  [{costume_dat.label(e)}]  "
              + ", ".join(f.split("/")[-1] + (f" style {v}" if v is not None else "") for f, v in look[e["index"]])
              for e in clothes["clothes"]]
    (out / "clothes.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"wrote items, recipes, crops, forage, mines, fishing, furniture, house themes, clothes and shops to {out} (from {root.relative_to(files)})")


def write_fishing_list(path, fish, table, boxes, items, maps):
    """Each fishing area's fish (with their chances when all may bite) and where the area is."""
    name = lambda i: items[i]["name"] if 0 <= i < len(items) else "-"
    fl = fish["fish"]
    short = {"weather": "weather", "time": "time", "season": ""}
    lines = ["# Fish: number. item  weight, class, size (x0.1), when (only what's limited)", ""]
    for f in fl:
        if f["item"] < 0:
            lines.append(f"{f['fish']}. (unused)")
            continue
        lim = [f"{short[k]} {'/'.join(v)}".strip() for k, v in f["when"].items() if not k.startswith("_")
               and len(v) < {"weather": 8, "time": 4, "season": 4}[k]]
        lines.append(f"{f['fish']}. {name(f['item'])}  weight {f['weight']}, class {f['class']}, "
                     f"size {f['size'][0] / 10:g}-{f['size'][1] / 10:g}" + (f", {'; '.join(lim)}" if lim else ""))
    by_row = {}
    for b in boxes:
        by_row.setdefault(b["row"], []).append(b)
    lines += ["", "# Fishing areas: row. where (map: boxes)  then each fish with its share of the row's weight", ""]
    for r, row in enumerate(table["areas"]):
        if all(x == fishing_dat.FILLER for x in row) and r not in by_row:
            continue
        total = sum(fl[x]["weight"] for x in row if 0 <= x < len(fl)) or 1
        where = {}
        for b in by_row.get(r, []):
            where.setdefault(maps.get((b["category"], b["map"]), b["file"]), []).append(b["name"])
        lines.append(f"{r}. " + ("; ".join(f"{m}: {len(v)} box{'es' if len(v) > 1 else ''}" for m, v in where.items())
                                 or "not on any map"))
        shares = {}
        for x in row:
            shares[x] = shares.get(x, 0) + (fl[x]["weight"] if 0 <= x < len(fl) else 0)
        lines.append("      " + ", ".join(f"{name(fl[x]['item'])} {100 * w / total:.0f}%" for x, w in shares.items()))
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def write_crop_list(path, crops, items):
    name = lambda i: items[i]["name"] if 0 <= i < len(items) else "-"
    lines = ["# Crops: row. seed -> harvest  [type, season, regrows, days per growth speed]  models (one per stage)", ""]
    for c in crops["crops"]:
        if c["seed"] < 0:
            lines.append(f"{c['row']}. (empty)")
            continue
        days = sorted({sum(r) for r in c["stage_days"]})
        lines.append(f"{c['row']}. {name(c['seed'])} -> {name(c['harvest'][0])}  [{c['type']}, {c['season']}, "
                     f"{'regrows' if c['regrows'] else 'once'}, {days[0]}-{days[-1]} days]  "
                     f"models {' '.join(str(x) for x in c['models'] if x >= 0)}")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def write_recipe_list(path, cook, items):
    """A readable recipe list with names, for looking up recipe and group numbers."""
    name = lambda i: items[i]["name"] if 0 <= i < len(items) else f"#{i}"
    lines = ["# Recipes: index. dish  [utensil, min ingredients, quality value]",
             "#   ingredient slots as  group: members", ""]
    for r in cook["recipes"]:
        if r["utensil"] == "unused":
            lines.append(f"{r['index']}. (unused slot)")
            continue
        lines.append(f"{r['index']}. {name(r['dish'])}  [{r['utensil']}, min {r['min_ingredients']}, "
                     f"value {r['quality_value']}]")
        for g in r["ingredients"]:
            members = [name(i) for i in cook["groups"][g]]
            shown = ", ".join(members[:6]) + (f", ... ({len(members)} items)" if len(members) > 6 else "")
            lines.append(f"      {g}: {shown}")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def cmd_verify(args):
    files = Path(args.files)
    checked = failed = 0
    # The Japanese copies in param/ use a different shop layout and aren't read
    # by the localized releases, so only param_la/ is checked.
    targets = [(p, item_dat) for p in files.glob("param*/**/item/item.dat")]
    targets += [(p, shop_dat) for p in files.glob("param_la/**/SHOP_ITEM_*.dat")]
    targets += [(p, cook_dat) for p in files.glob("param*/**/menu/cook.dat")]
    targets += [(p, book_dat) for p in files.glob("param_la/**/menu/book.dat")]
    targets += [(p, ecp_dat) for p in files.glob("param*/**/menu/ecp_rgst.dat")]
    targets += [(p, crp_dat) for p in files.glob("param/crop/crp.dat")]
    targets += [(p, forage_dat) for p in files.glob("param/etc/find_item.pBin")]
    targets += [(p, judge_dat) for p in files.glob("param*/**/menu/item_judgment.dat")]
    targets += [(p, mine_dat) for p in files.glob("param/dungeon/DungeonTable_*.dat")]
    targets += [(p, emt_dat) for p in files.glob("param/emote/emt.dat")]
    targets += [(p, fishing_dat.param_dat) for p in files.glob("param/fishing/fish_param.dat")]
    targets += [(p, prp_dat) for p in files.glob("param_la/*/*/prop/prp.dat")]
    targets += [(p, costume_dat.dat) for p in files.glob("param*/**/menu/costume.dat")]
    targets += [(p, costume_dat.text) for p in files.glob("param_la/*/*/menu/costume_text.dat")]
    targets += [(p, fishing_dat.table_dat) for p in files.glob("param/fishing/fish_table.dat")]
    for path, fmt in sorted(targets):
        data = path.read_bytes()
        checked += 1
        try:
            ok = fmt.build(fmt.parse(data)) == data
        except Exception as e:  # report and keep checking the rest
            ok, msg = False, str(e)
        else:
            msg = "rebuilt file differs"
        if not ok:
            failed += 1
            print(f"FAIL {path.relative_to(files)}: {msg}")
    print(f"{checked - failed}/{checked} files rebuild byte-for-byte")
    return 1 if failed else 0


def texture_variants(path, m):
    """Animals and creatures (chr/model/BST, CRT, PET) keep no textures in the .cmp: each colour
    variant is a separate cg/3d/chr/tex/<MODEL>/<MODEL>_tcNN.ptex (same pBin/FTEX layout).
    Returns [(suffix, textures)], suffix "" for the model's own textures or tc00."""
    from apmod import model
    if m["textures"]:
        return [("", m["textures"])]
    files = sorted((path.parent.parent.parent / "tex" / path.stem).glob(f"{path.stem}_tc*.ptex"))
    out = []
    for f in files:
        tc = f.stem[len(path.stem) + 1:]
        out.append(("" if tc == "tc00" else f"_{tc}", model.load(f.read_bytes())["textures"]))
    return out or [("", [])]


def crop_archive_models(path):
    """cg/3d/crp/*.cmp are archives of many models (crop growth stages, seasonal trees, rocks and
    ore veins; apmod/crop_archive.py). Returns [(name, model bytes)] or None for an ordinary model."""
    from apmod import crop_archive, model
    try:
        doc = crop_archive.parse(path.read_bytes())
    except (ValueError, struct.error):
        return None
    out = []
    for m in doc["models"]:
        name = f"g{m['group']}_{m['number']:03d}"
        try:
            meshes = model.load(m["data"])["meshes"]
            mesh_name = meshes[0].get("name", "") if meshes else ""
        except (ValueError, struct.error):
            mesh_name = ""
        mesh_name = re.sub(r"_?Shape$", "", mesh_name)
        if mesh_name:
            name += "_" + re.sub(r"[^A-Za-z0-9_.-]", "_", mesh_name)
        out.append((name, m["data"]))
    return out


def character_motions(path, m, args):
    """[(name, motion)] for export-model's --animations / --motion options (characters only)."""
    from apmod import motion, motions
    if not (args.animations or args.motion) or not any(x.get("skin") for x in m["meshes"]):
        return []
    chr_dir = path.parents[2]
    body = args.body or motion.body_type(m, chr_dir, path.parent.name)
    out = []
    if args.animations:
        pack = motion.pack_path(path, body)
        if pack is None:
            print(f"  {path.stem}: no motion pack found (body type {body or 'unknown'})")
        else:
            for i, mo in enumerate(motion.load_pack(pack.read_bytes())):
                out.append((f"{pack.stem}_{i:03d}", mo))
            print(f"  {path.stem}: body type {body}, {len(out)} motions from {pack.relative_to(chr_dir)}")
    if args.motion:
        if not body:
            print(f"  {path.stem}: no body type found for --motion; give one with --body MOCnn")
        else:
            names = {**motions.PLAYER_MOTIONS, **motions.VILLAGER_MOTIONS}
            files = sorted((chr_dir / "mot" / body).glob("*.motma"))
            wanted = range(len(files)) if args.motion == ["all"] else [int(x) for x in args.motion]
            for n in wanted:
                f = chr_dir / "mot" / body / f"{body.lower()}{n:04d}.motma"
                if not f.exists():
                    print(f"  {path.stem}: no motion {n} in {body}")
                    continue
                label = names.get(n)
                out.append((f"{n:04d}" + (f" {label}" if label else ""), motion.load(f.read_bytes())))
            print(f"  {path.stem}: body type {body}, {len(wanted)} motions from mot/{body}")
    return out


def cmd_export_model(args):
    from apmod import model
    out = Path(args.out)
    jobs = []
    for path in map(Path, args.models):
        inner = crop_archive_models(path)
        if inner is None:
            jobs.append((path, path.read_bytes(), out, path.stem))
        else:
            print(f"{path.name}: crop archive with {len(inner)} models -> {out / path.stem}")
            jobs += [(path, data, out / path.stem, name) for name, data in inner]
    for path, data, out, stem in jobs:
        try:
            m = model.load(data)
        except (ValueError, struct.error) as e:
            print(f"skipped {stem}: {e}")
            continue
        if args.face is not None:
            from apmod import expressions
            exprs = expressions.load(data)
            if not exprs:
                print(f"  {stem}: no expressions (UVM) in this model; --face ignored")
            elif not 0 <= args.face < len(exprs):
                print(f"  {stem}: --face {args.face}: this model has expressions 0-{len(exprs) - 1}")
            else:
                found = expressions.apply(m, exprs[args.face])
                print(f"  {stem}: face {args.face} ({expressions.role(args.face, len(exprs))}): "
                      f"{', '.join(sorted(found)) or 'no face parts moved'}")
        variants = texture_variants(path, m) if stem == path.stem else [("", m["textures"])]
        anims = character_motions(path, m, args) if stem == path.stem else []
        for suffix, textures in variants:
            m["textures"] = textures
            if args.format == "obj":
                model.export_obj(m, out, stem + suffix)
            else:
                from apmod import gltf
                out.mkdir(parents=True, exist_ok=True)
                gltf.export_glb(m, out / f"{stem}{suffix}.glb", stem, args.season, args.hour,
                                args.all, anims)
        tris = sum(len(x["tris"]) for x in m["meshes"])
        extra = f" ({len(variants)} colour variants)" if len(variants) > 1 else ""
        print(f"{stem}: {len(m['meshes'])} meshes, {tris} triangles, {len(m['textures'])} textures{extra}")
        dropped = [x for x in m["meshes"] if x.get("dropped")]
        if dropped:
            print(f"  note: {len(dropped)} meshes use a layout that isn't decoded yet; "
                  f"{sum(x['dropped'] for x in dropped)} broken triangles left out")
    print(f"wrote to {args.out}")


def cmd_expressions(args):
    """A character model's face expressions (UVM): what each one is for and which face-sheet cell each
    part moves to; --preview draws them all into one picture."""
    from apmod import expressions, model
    data = Path(args.model).read_bytes()
    exprs = expressions.load(data)
    if not exprs:
        sys.exit(f"{args.model}: no expressions (UVM) in this model")
    print(f"{Path(args.model).stem}: {len(exprs)} expressions (cells across, down; '-' = unchanged)")
    parts = [p for p in ("BrowL", "BrowR", "EyeL", "EyeR", "Eye", "Mouth") if any(p in e for e in exprs)]
    print(f"{'':4}{'':34}" + "".join(f"{p:>8}" for p in parts))
    for n, e in enumerate(exprs):
        cells = "".join(f"{(f'{round(e[p][0] * 4):+d},{round(-e[p][1] * 4):+d}' if p in e else '-'):>8}" for p in parts)
        print(f"{n:>3} {expressions.role(n, len(exprs))[:34]:34}{cells}")
    if args.preview:
        expressions.preview(model.load(data), exprs, args.preview)
        print(f"wrote {args.preview}")


def cmd_import_model(args):
    from apmod import gltf_import
    src = Path(args.model).read_bytes()
    print(f"importing {args.gltf} into {Path(args.model).name}:")
    try:
        data, replaced = gltf_import.import_meshes(src, args.gltf)
    except ValueError as e:
        sys.exit(f"can't import: {e}")
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    Path(args.out).write_bytes(data)
    print(f"replaced {len(replaced)} meshes; wrote {args.out}")


def cmd_export_textures(args):
    from apmod import model
    from PIL import Image
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    for path in map(Path, args.models):
        m = model.load(path.read_bytes())
        names = m.get("texture_names", [])
        count = 0
        for suffix, textures in texture_variants(path, m):
            for i, img in enumerate(textures):
                if img is None:
                    continue
                nm = re.sub(r"[^A-Za-z0-9_.-]", "_", names[i]) if i < len(names) and names[i] else f"tex{i}"
                Image.fromarray(img, "RGBA").save(out / f"{path.stem}{suffix}_{i:02d}_{nm}.png")
                count += 1
        print(f"{path.stem}: {count} textures")
    print(f"wrote to {out}")


def cmd_import_textures(args):
    from apmod import model_write
    images = {}
    for item in args.textures:
        key, _, png = item.partition("=")
        if not png:
            sys.exit(f"expected NAME=FILE.png, got {item!r}")
        images[key] = model_write.load_png(png)
    data = model_write.import_textures(Path(args.model).read_bytes(), images)
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    Path(args.out).write_bytes(data)
    print(f"wrote {args.out}")


def cmd_pack_export(args):
    from apmod import texnames, tpl
    from PIL import Image
    out = Path(args.out)
    groups = texnames.by_dolphin_name(Path(args.files))
    n = 0
    for dname, (best, names, (fmt, w, h, data, pal, pal_fmt)) in sorted(groups.items(), key=lambda kv: kv[1][0]):
        if args.only and not best.lower().startswith(args.only.lower()):
            continue
        dest = out / (best + ".png")
        dest.parent.mkdir(parents=True, exist_ok=True)
        Image.fromarray(tpl.decode(fmt, data, w, h, pal, pal_fmt), "RGBA").save(dest)
        n += 1
    # every place each image is stored, and its Dolphin name
    with open(out / "texture-names.txt", "w", encoding="utf-8") as f:
        f.write("# readable name <tab> Dolphin name <tab> other places the same image is stored\n")
        for dname, (best, names, _) in sorted(groups.items(), key=lambda kv: kv[1][0]):
            f.write("\t".join([best, "tex1_" + dname] + [x for x in names if x != best]) + "\n")
    print(f"wrote {n} textures and texture-names.txt to {out}")


def cmd_pack_rename(args):
    import shutil
    from apmod import texnames
    groups = texnames.by_dolphin_name(Path(args.files))
    pack, out = Path(args.pack), Path(args.out)
    if out.resolve() == pack.resolve():
        sys.exit("OUT_DIR must be a new folder")
    pat = re.compile(r"tex1_(\d+x\d+)_(?:m_)?([0-9a-f]{16})_(?:([0-9a-f]{16}|\$)_)?(\d+)(_mip\d+|_arb)?$", re.I)
    renamed = kept = skipped = 0
    taken = {}
    for src in sorted(pack.rglob("*")):
        if not src.is_file():
            continue
        m = pat.match(src.stem) if src.suffix.lower() in (".png", ".dds") else None
        dest = out / src.relative_to(pack)
        if m and not m[5]:
            wh, th, ph, fmt = m[1], m[2].lower(), (m[3] or "").lower(), m[4]
            keys = [f"{wh}_{th}_{ph}_{fmt}"] if ph and ph != "$" else []
            # "$" (any palette) or no palette part: every image with this data
            hits = [k for k in groups if k in keys] or \
                   [k for k in groups if k.startswith(f"{wh}_{th}_") and k.endswith(f"_{fmt}") and (not ph or ph == "$")]
            if len(hits) == 1 or (hits and ph == "$"):
                best = min((groups[k][0] for k in hits), key=texnames._rank)
                d = out / (best + src.suffix.lower())
                if str(d).lower() not in taken or (src.suffix.lower() == ".dds" and taken[str(d).lower()] != ".dds"):
                    taken[str(d).lower()] = src.suffix.lower()
                    dest = d
                    renamed += 1
                else:
                    kept += 1
            else:
                kept += 1
        elif m:
            skipped += 1  # (mip levels: the port makes its own)
            continue
        else:
            kept += 1
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dest)
    print(f"{renamed} files renamed, {kept} copied under their old names, {skipped} mip files left out; wrote {out}")


def load_mods(mods_dir):
    mods = []
    for f in sorted(Path(mods_dir).glob("*/mod.json")):
        m = load_json(f)
        if m.get("enabled", True):
            errors = []
            m = mod_settings.apply(m, f.parent, errors)
            try:
                m = house_themes.expand(m, f.parent.name)
            except house_themes.HouseThemeError as e:
                errors.append(str(e))
            for e in errors:
                print(f"{f.parent.name}: settings: {e}", file=sys.stderr)
        m.setdefault("name", f.parent.name)
        m["dir"] = f.parent
        if m.get("enabled", True):
            mods.append(m)
    # Mods with a lower "priority" apply first, so higher ones win conflicts.
    mods.sort(key=lambda m: m.get("priority", 0))
    return mods


def _raw_breft_names(buf):
    """The texture names in an effect texture bank as stored (before being made safe for file names)."""
    table = 0x18 + struct.unpack_from(">I", buf, 0x18)[0]
    p, out = table + 8, []
    for _ in range(struct.unpack_from(">H", buf, table + 4)[0]):
        n = struct.unpack_from(">H", buf, p)[0]
        out.append(buf[p + 2:p + 2 + n].split(b"\0")[0].decode("ascii", "replace"))
        p += 2 + n + 8
    return out


def cmd_pack_wrap(args):
    """How the game wraps each texture, so an upscale can pad it the same way: tiled (repeat) -> wrap
    padding, stretched (clamp) -> replicate, mirrored -> mirror. Sources, best first: what the port
    recorded while playing (NWII_TEXWRAP=<file>, --seen), the 2D layouts' materials, the effects'
    emitters, 3D models (always repeat), else the TPL image header (a guess). Textures whose edges are fully see-through are marked
    "any": padding doesn't change them."""
    import numpy as np
    from apmod import breff, brlyt, texnames, tpl, u8
    files = Path(args.files)
    groups = texnames.by_dolphin_name(files)
    best = {n: b for b, names, _ in groups.values() for n in names}
    modes = {}      # best name -> {source: {(s, t)}}

    def note(name, source, st):
        modes.setdefault(best.get(name, name), {}).setdefault(source, set()).add(st)
    for path in args.seen:
        for line in open(path, encoding="utf-8"):
            parts = line.rstrip("\n").split("\t")
            if len(parts) == 3:
                note(parts[0], "seen", (parts[1], parts[2]))
    for arc in sorted(files.glob("**/lyt/*.arc")):
        buf = arc.read_bytes()
        try:
            members = u8.files(buf)
        except ValueError:
            continue
        used = {}
        for p, o, s in members:
            if p.endswith(".brlyt"):
                for img, st in brlyt.wraps(buf[o:o + s]).items():
                    used.setdefault(img, set()).update(st)
        base = arc.relative_to(files).with_suffix("").as_posix()
        for p, o, s in members:
            if p.endswith(".tpl") and p.rsplit("/", 1)[-1] in used:
                for st in used[p.rsplit("/", 1)[-1]]:
                    note(f"{base}/{p[:-4]}", "layout", st)
    for eff in sorted(files.glob("**/*.breff")):
        bank = eff.with_suffix(".breft")
        if not bank.exists():
            continue
        try:
            found = breff.wraps(eff.read_bytes(), set(_raw_breft_names(bank.read_bytes())))
        except (ValueError, struct.error, IndexError):
            continue
        base = eff.relative_to(files).with_suffix("").as_posix()
        for tex, sts in found.items():
            for st in sts:
                note(f"{base}/{texnames._safe(tex)}", "effect", st)
    W = brlyt.WRAP
    for name, (s, t) in texnames.TPL_WRAP.items():
        if name.startswith("cg/3d/"):
            note(name, "3D model", ("repeat", "repeat"))
        else:
            note(name, "TPL header", (W.get(s, "?"), W.get(t, "?")))
    pad = {"clamp": "replicate", "repeat": "wrap", "mirror": "mirror"}
    rows, count = [], {}
    for dname, (name, names, (fmt, w, h, data, pal, pal_fmt)) in sorted(groups.items(), key=lambda kv: kv[1][0]):
        by = modes.get(name, {})
        source = next((s for s in ("seen", "layout", "effect", "3D model", "TPL header") if s in by), None)
        sts = sorted(by.get(source, ()))
        a = tpl.decode(fmt, data, w, h, pal, pal_fmt)[..., 3]
        clear = not (a[0].any() or a[-1].any() or a[:, 0].any() or a[:, -1].any())
        if clear:
            padding = "any"
        elif not sts:
            padding = "unknown"
        elif len(sts) > 1:
            padding = "mixed"
        elif sts[0][0] == sts[0][1]:
            padding = pad.get(sts[0][0], "unknown")
        else:
            padding = f"{pad.get(sts[0][0], '?')} left-right, {pad.get(sts[0][1], '?')} top-bottom"
        count[padding] = count.get(padding, 0) + 1
        rows.append((name, padding, " ".join(f"{s}/{t}" for s, t in sts) or "-", source or "-"))
    with open(args.out, "w", encoding="utf-8") as f:
        f.write("# texture <tab> padding to upscale with <tab> the game's wrap (left-right/top-bottom) <tab> "
                "where that comes from\n# padding: replicate = stretched or clamped, wrap = tiled, mirror = "
                "mirrored, any = edges fully see-through (padding makes no difference)\n")
        for r in rows:
            f.write("\t".join(r) + "\n")
    print(f"wrote {len(rows)} textures to {args.out}")
    for k, v in sorted(count.items(), key=lambda kv: -kv[1]):
        print(f"  {v:5}  {k}")


def cmd_looks_masks(args):
    from apmod import looks, looks_children
    make = looks_children.make if args.children else looks.make
    n = make(args.game_files, args.out_dir, clean=args.clean)
    print(f"wrote {n} masks to {args.out_dir}")


def cmd_looks_spread(args):
    from apmod import looks
    n = looks.spread(args.masks, Path(args.bundled), args.out)
    print(f"wrote {n} masks")


def cmd_build(args):
    files = Path(args.files)
    mods = load_mods(args.mods)
    if not mods and not any(Path(args.mods).glob("*/mod.json")):
        sys.exit(f"no */mod.json found in {args.mods}")
    # with none switched on, the patch is written empty: the game then runs without mods
    print("mods:", ", ".join(m["name"] for m in mods) if mods else "(none switched on)")
    from apmod import alloc, talk_rules
    problems = [f"{m['name']}: {p}" for m in mods if "talk_rules" in m
                for p in talk_rules.check(m["talk_rules"], m.get("flags", []))]
    if problems:
        sys.exit("talk_rules:\n  " + "\n  ".join(problems))
    if any(m.get("talk_rules") for m in mods):
        print("talk_rules: read by the native port when the game starts (Dolphin can't run them)")
    if any(m.get("seed_mixes") for m in mods):
        from apmod import seed_mixes
        crops = crp_dat.parse((files / "param/crop/crp.dat").read_bytes())
        for m in mods:
            patch.apply_crops(crops, m.get("crops", {}), m["name"])
        problems = [f"{m['name']}: {p}" for m in mods if "seed_mixes" in m
                    for p in seed_mixes.check(m["seed_mixes"], crops["crops"])]
        if problems:
            sys.exit("seed_mixes:\n  " + "\n  ".join(problems))
        print("seed_mixes: read by the native port when the game starts (Dolphin plants seed mixes as the "
              "game does)")
    alloc.resolve(files, mods, Path(args.mods), read_event_table(files))

    out_root = Path(args.dolphin) / "Load/Riivolution"
    data_root = out_root / PATCH_ID
    written = []

    def emit(rel, data):
        dst = data_root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)
        written.append(rel)

    rel_root = None
    try:
        new_events = plan_new_events(files, mods)
        for warning in alloc.check_conflicts(mods):
            print("warning:", warning)
        if any("crops" in m for m in mods):
            rel_root = Path("param/crop")
            doc = crp_dat.parse((files / rel_root / "crp.dat").read_bytes())
            for m in mods:
                patch.apply_crops(doc, m.get("crops", {}), m["name"])
            emit(rel_root / "crp.dat", crp_dat.build(doc))
        if any("crop_models" in m for m in mods):
            rel_root = Path("cg/3d/crp")
            build_crop_models(files / rel_root, mods, lambda name, data: emit(rel_root / f"{name}.cmp", data))
        if any("forage_tables" in m or "forage_spots" in m for m in mods):
            rel_root = Path("param/etc")
            doc = forage_dat.parse((files / rel_root / "find_item.pBin").read_bytes())
            for m in mods:
                patch.apply_forage(doc, m, m["name"])
            emit(rel_root / "find_item.pBin", forage_dat.build(doc))
        if any((m.get("fishing") or {}).get(k) for m in mods for k in ("fish", "areas")):
            rel_root = Path("param/fishing")
            param = fishing_dat.parse_param((files / rel_root / "fish_param.dat").read_bytes())
            table = fishing_dat.parse_table((files / rel_root / "fish_table.dat").read_bytes())
            for m in mods:
                if m.get("fishing"):
                    fishing_dat.apply_fishing(param, table, m["fishing"], m["name"])
            fishing_dat.finish(param, table)
            emit(rel_root / "fish_param.dat", fishing_dat.build_param(param))
            emit(rel_root / "fish_table.dat", fishing_dat.build_table(table))
        if any((m.get("fishing") or {}).get(k) for m in mods for k in ("boxes", "new_boxes")):
            rel_root = Path("param/field/info")
            for rel, data in fishing_dat.apply_boxes(files, mods).items():
                rel_root = Path(rel)
                emit(rel_root, data)
        for mine in sorted({k.upper() for m in mods for k in m.get("mines", {})}):
            rel_root = Path("param/dungeon")
            path = files / rel_root / f"DungeonTable_{mine}.dat"
            if not path.exists():
                sys.exit(f"no mine {mine}; mines are A, B, C and D")
            doc = mine_dat.parse(path.read_bytes(), mine)
            for m in mods:
                for k, changes in m.get("mines", {}).items():
                    if k.upper() == mine:
                        patch.apply_mine(doc, changes, m["name"], mine)
            emit(rel_root / path.name, mine_dat.build(doc))
        scaled = model_scale_paths(files, mods)
        for rel in sorted({k for m in mods for key in ("models", "textures", "model_names") for k in m.get(key, {})}
                          | set(scaled)):
            rel_root = Path(rel)
            data = (files / rel).read_bytes()
            for m in mods:
                if rel in m.get("models", {}):
                    from apmod import gltf_import
                    print(f"{m['name']}: importing {m['models'][rel]} into {rel}")
                    data, _ = gltf_import.import_meshes(data, m["dir"] / m["models"][rel])
            for m in mods:
                if rel in m.get("textures", {}):
                    from apmod import model_write
                    print(f"{m['name']}: textures for {rel}")
                    data = model_write.import_textures(data, {k: model_write.load_png(m["dir"] / v)
                                                              for k, v in m["textures"][rel].items()})
            for m in mods:
                if rel in m.get("model_names", {}):
                    data = model.rename(data, m["model_names"][rel])
            for m, scales in scaled.get(rel, []):
                print(f"{m['name']}: scaling {rel} ({', '.join(f'{k} x{v:g}' for k, v in scales.items())})")
                data = model.scale_nodes(data, scales)
            emit(rel_root, data)
        for rel in sorted({k for m in mods for k in m.get("images", {})}):
            # "images": {"cg/2d/face_icon/pc/icon_CHR_004.tpl": "portrait.png"} replaces a 2D image (TPL)
            from apmod import model_write, tpl
            rel_root = Path(rel)
            src = files / rel
            if not src.exists():
                raise ValueError(f"images: no {rel}")
            data = src.read_bytes()
            for m in mods:
                if rel in m.get("images", {}):
                    print(f"{m['name']}: image {rel}")
                    data = tpl.build_tpl(data, model_write.load_png(m["dir"] / m["images"][rel]))
            emit(rel_root, data)
        for rel in sorted({k for m in mods for k in m.get("archive_images", {})}):
            # "archive_images": {"cg/2d/lyt/menu_FLD_000d.arc": {"FLD_000d_PC.tpl": "hud.png"}} replaces
            # an image inside a 2D layout archive, in every language's copy (cg_la/2d/<lang>/<gender>/lyt)
            from apmod import model_write, tpl, u8
            name = Path(rel).name
            copies = [Path(rel)] + sorted(p.relative_to(files) for p in files.glob(f"cg_la/2d/*/*/lyt/{name}"))
            for copy in copies:
                if not (files / copy).exists():
                    continue
                rel_root = copy
                data = (files / copy).read_bytes()
                for m in mods:
                    for img_name, png in m.get("archive_images", {}).get(rel, {}).items():
                        off, size = u8.find(data, img_name)
                        new = tpl.build_tpl(data[off:off + size], model_write.load_png(m["dir"] / png))
                        data = u8.replace(data, img_name, new + bytes(size - len(new)) if len(new) < size else new)
                emit(copy, data)
            print(f"archive images: {rel} ({len(copies)} copies)")
        if any("messages" in m or "talk_chances" in m or "talk_expressions" in m for m in mods):
            rel_root = Path("msglang")
            build_messages(files, mods, emit)
        if any("event_triggers" in m for m in mods):
            rel_root = Path("event")
            build_event_triggers(files, mods, emit)
        if any("event_vars" in m for m in mods):
            rel_root = Path("event")
            build_event_vars(files, mods, emit)
        if any("event_conditions" in m for m in mods):
            from apmod import evtp
            for group in sorted({g for m in mods for g in m.get("event_conditions", {})}):
                rel_root = Path("event") / f"prm_{group}.epc"
                doc = evtp.parse((files / rel_root).read_bytes())
                by_no = {e["event"]: e for e in doc["events"]}
                for m in mods:
                    for key, conds in m.get("event_conditions", {}).get(group, {}).items():
                        if int(key) not in by_no:
                            if (group, int(key)) not in new_events:
                                raise ValueError(f"{m['name']}: event_conditions {group}: no event {key}")
                            # the game looks blocks up by event number; an event without one never plays
                            by_no[int(key)] = {"event": int(key), "conditions": []}
                            doc["events"].append(by_no[int(key)])
                        if isinstance(conds, dict):    # {"add": [...]} keeps the event's own conditions
                            by_no[int(key)]["conditions"] += [evtp.condition(c) for c in conds.get("add", [])]
                        else:
                            by_no[int(key)]["conditions"] = [evtp.condition(c) for c in conds]
                emit(rel_root, evtp.build(doc))
        if any("scripts" in m for m in mods) or new_events:
            from apmod import opal
            known = opal.usage(files / "script")
            shared_done = set()
            for (group, no), (m, src, rel) in sorted(new_events.items()):
                rel_root = rel
                print(f"{m['name']}: new {group} event {no} from {src} -> {rel}")
                if rel in shared_done:
                    continue
                shared_done.add(rel)
                text = alloc.substitute(opal.expand((m["dir"] / src).read_text(encoding="utf-8"), files / "script"), m)
                problems = opal.check(opal.assemble(text), known)
                if problems:
                    raise ValueError(f"{m['name']}: {src}:\n  " + "\n  ".join(problems))
                emit(rel, opal.from_text(text, f"E{no:06d}"))
            for m in mods:
                for name, src in m.get("scripts", {}).items():
                    found = gamefiles.named(files / "script", f"{name}.opb")
                    if not found:
                        raise ValueError(f"{m['name']}: no event script {name} (scriptViewer.db lists them)")
                    rel_root = found[0].relative_to(files)
                    print(f"{m['name']}: event script {name} from {src}")
                    text = alloc.substitute(opal.expand((m["dir"] / src).read_text(encoding="utf-8"), files / "script"), m)
                    problems = opal.check(opal.assemble(text), known)
                    if problems:
                        raise ValueError(f"{m['name']}: {src}:\n  " + "\n  ".join(problems))
                    emit(rel_root, opal.from_text(text, name))
        if any("schedules" in m for m in mods):
            rel_root = Path("param/sche")
            build_schedules(files, mods, emit)
        item_model_slots = {}
        furniture_model_slots = {}
        if any("furniture_models" in m for m in mods):
            furniture_model_slots = build_furniture_models(
                files, mods, emit, sum(len(m.get("item_models", {})) for m in mods))
        if any("item_models" in m for m in mods):
            rel_root = Path("cg/3d/itm")
            item_model_slots = build_item_models(files, mods, emit)
        if any("accessories" in m or "accessory_models" in m for m in mods):
            accessory_model_slots = build_accessory_models(
                files, mods, emit, sum(len(m.get("item_models", {})) + len(m.get("furniture_models", {})) for m in mods))
            entries = [list(e) for e in costume_dat.atc_define((files / "param/atc/atc_define.dat").read_bytes())]
            for m in mods:
                patch.apply_accessories(entries, m.get("accessories", {}), m["name"])
            for i, e in enumerate(entries):
                if isinstance(e[0], str):
                    if e[0] not in accessory_model_slots:
                        raise ValueError(f"accessory {i}: no accessory model {e[0]!r} (define it under \"accessory_models\")")
                    e[0] = accessory_model_slots[e[0]]
            emit(Path("param/atc/atc_define.dat"), costume_dat.build_atc_define(entries))
        if any("items" in m for m in mods) and (files / "param/item/item.dat").exists():
            # the Japanese master copy: gameplay code reads some item fields (e.g. a seed's crop link)
            # from here rather than from the localized copies
            rel_root = Path("param")
            doc = item_dat.parse((files / rel_root / "item/item.dat").read_bytes())
            for m in mods:
                patch.apply_items(doc, m.get("items", {}), m["name"])
            assign_item_models(doc, item_model_slots)
            emit(rel_root / "item/item.dat", item_dat.build(doc))
        for root in text_roots(files):
            rel_root = root.relative_to(files)
            if any("items" in m for m in mods):
                doc = item_dat.parse((root / "item/item.dat").read_bytes())
                for m in mods:
                    patch.apply_items(doc, m.get("items", {}), m["name"])
                assign_item_models(doc, item_model_slots)
                emit(rel_root / "item/item.dat", item_dat.build(doc))
            if any("recipes" in m or "recipe_groups" in m for m in mods):
                doc = cook_dat.parse((root / "menu/cook.dat").read_bytes())
                for m in mods:
                    patch.apply_recipe_groups(doc, m.get("recipe_groups", {}), m["name"])
                    patch.apply_recipes(doc, m.get("recipes", {}), m["name"])
                emit(rel_root / "menu/cook.dat", cook_dat.build(doc))
            if any("recipe_pages" in m or "item_pages" in m for m in mods):
                doc = book_dat.parse((root / "menu/book.dat").read_bytes())
                for m in mods:
                    patch.apply_recipe_pages(doc, m.get("recipe_pages", []), m["name"])
                    patch.apply_item_pages(doc, m.get("item_pages", []), m["name"])
                emit(rel_root / "menu/book.dat", book_dat.build(doc))
            if any("furniture" in m for m in mods) and (root / "prop/prp.dat").exists():
                doc = prp_dat.parse((root / "prop/prp.dat").read_bytes())
                for m in mods:
                    patch.apply_furniture(doc, m.get("furniture", {}), m["name"])
                assign_furniture_models(doc, furniture_model_slots)
                emit(rel_root / "prop/prp.dat", prp_dat.build(doc))
            if any("clothes" in m for m in mods) and (root / "menu/costume_text.dat").exists():
                doc = costume_dat.parse((root / "menu/costume.dat").read_bytes(),
                                        (root / "menu/costume_text.dat").read_bytes())
                for m in mods:
                    patch.apply_clothes(doc, m.get("clothes", {}), m["name"])
                dat, text = costume_dat.build(doc)
                emit(rel_root / "menu/costume.dat", dat)
                emit(rel_root / "menu/costume_text.dat", text)
            if any("identify" in m for m in mods):
                doc = judge_dat.parse((root / "menu/item_judgment.dat").read_bytes())
                for m in mods:
                    patch.apply_judgment(doc, m.get("identify", {}), m["name"])
                emit(rel_root / "menu/item_judgment.dat", judge_dat.build(doc))
            if any("recipe_pages" in m or "recipe_dishes" in m or "item_pages" in m for m in mods):
                doc = ecp_dat.parse((root / "menu/ecp_rgst.dat").read_bytes())
                for m in mods:
                    patch.apply_recipe_registration(doc, m, m["name"])
                    patch.apply_item_page_unlocks(doc, m.get("item_pages", []), m["name"])
                emit(rel_root / "menu/ecp_rgst.dat", ecp_dat.build(doc))
            shop_nos = sorted({int(k) for m in mods for k in m.get("shops", {})})
            for no in shop_nos:
                path = root / f"shop/shop_item/SHOP_ITEM_{no:03d}.dat"
                if not path.exists():
                    sys.exit(f"shop {no} does not exist ({path})")
                doc = shop_dat.parse(path.read_bytes())
                for m in mods:
                    if str(no) in m.get("shops", {}):
                        patch.apply_shop(doc, m["shops"][str(no)], m["name"], no)
                emit(rel_root / f"shop/shop_item/{path.name}", shop_dat.build(doc))
    except (patch.PatchError, ValueError) as e:
        sys.exit(f"error in {rel_root}: {e}\n"
                 "(mods apply to every language; match shop entries by id and tab, not by name)")

    write_riivolution_xml(out_root, written, mods, files)
    print(f"wrote {len(written)} files under {data_root}")
    print("in Dolphin: right-click Harvest Moon: Animal Parade > Start with Riivolution Patches... > Start "
          "(with \"Animal Parade mods\" set to Enabled)")


def build_crop_models(crp_root, mods, emit):
    """Add or edit crop field models ("crop_models": {"300": {"archive": "spring", "copy_from": 41,
    "model": "x.glb", "textures": {"T_CRP041_KABU": "x.png"}}}). Copies take the new number in their
    names (T_CRP041_KABU -> T_CRP300_KABU) after the edits, so edits use the original's names."""
    from apmod import crop_archive, gltf_import, model_write
    docs = {n: crop_archive.parse((crp_root / f"{n}.cmp").read_bytes()) for n in crop_archive.ARCHIVES}
    changed = set()
    for m in mods:
        for key, spec in m.get("crop_models", {}).items():
            number = int(key)
            where = crop_archive.find(docs, number)
            if "copy_from" in spec:
                if where:
                    raise ValueError(f"{m['name']}: crop model {number} already exists (in {where[0]}.cmp); "
                                     f"pick an unused number (the game uses up to 201)")
                src = crop_archive.find(docs, spec["copy_from"])
                if not src:
                    raise ValueError(f"{m['name']}: no crop model {spec['copy_from']} to copy")
                archive = spec.get("archive", src[0])
                if archive not in docs:
                    raise ValueError(f"{m['name']}: archive must be one of {', '.join(crop_archive.ARCHIVES)}")
                data = docs[src[0]]["models"][src[1]]["data"]
                docs[archive]["models"].append({"group": 0, "number": number, "data": data})
                where = (archive, len(docs[archive]["models"]) - 1)
            elif not where:
                raise ValueError(f"{m['name']}: crop model {number} doesn't exist; give \"copy_from\" to make it")
            for f in [spec.get("model")] + list(spec.get("textures", {}).values()):
                if f and not (m["dir"] / f).exists():
                    raise ValueError(f"{m['name']}: missing {m['dir'] / f} (if the mod has a make_*.py script, "
                                     "run it first: it makes these files from your copy of the game)")
            entry = docs[where[0]]["models"][where[1]]
            data = entry["data"]
            if "model" in spec:
                print(f"{m['name']}: crop model {number}: importing {spec['model']}")
                data, _ = gltf_import.import_meshes(data, m["dir"] / spec["model"])
            if "textures" in spec:
                print(f"{m['name']}: crop model {number}: textures")
                data = model_write.import_textures(data, {k: model_write.load_png(m["dir"] / v)
                                                          for k, v in spec["textures"].items()})
            if "copy_from" in spec:
                data = crop_archive.renumber(data, spec["copy_from"], number)
            entry["data"] = data
            changed.add(where[0])
    for name in sorted(changed):
        emit(name, crop_archive.build(docs[name]))


def build_messages(files, mods, emit):
    """"messages": {"NPC_01Rina.tak": {"0": "text"}, "main1.mpc": {"5": "text"}} replaces (or adds)
    dialogue by message id in every language's copy (talk_la/ for .tak, msglang/ for .mpc). A text can
    also be {"eng": "...", "fre": "...", "*": "fallback"} to differ by language, or {"female": "..."}
    / {"male": "..."} to differ by the player's gender (a copy with no text left is not changed).
    "talk_chances": {"NPC_17Hrbl.tak": {"0": 100, "34": 0}} sets the chance (0-100) that a talk line
    can be picked when its turn comes (see README "How villagers pick a line")."""
    from apmod import mpc, pbin
    names = sorted({n for m in mods for n in m.get("messages", {})}
                   | {n for m in mods for key in ("talk_chances", "talk_expressions") for n in m.get(key, {})})
    for name in names:
        folder = {"tak": "talk_la", "mpc": "msglang"}.get(name.rsplit(".", 1)[-1])
        if folder is None:
            raise ValueError(f"messages: {name!r} must be a .tak (talk) or .mpc (event) file name")
        if folder != "talk_la" and any(name in m.get(k, {}) for m in mods for k in ("talk_chances", "talk_expressions")):
            raise ValueError(f"talk_chances / talk_expressions: {name!r} must be a .tak (talk) file name")
        paths = sorted((files / folder).glob(f"*/*/{name}"))
        if not paths:
            raise ValueError(f"messages: no {name} in {folder}/")
        for path in paths:
            lang = path.parent.parent.name
            data = path.read_bytes()
            container = pbin.parse(data) if folder == "talk_la" else None
            raw = next(c for t, c in container["chunks"] if t == "MPC") if container else data
            doc = mpc.parse(raw)
            by_id = {msg["id"]: msg for msg in doc["messages"]}
            for m in mods:
                for key, text in m.get("messages", {}).get(name, {}).items():
                    if isinstance(text, dict):     # by language, or by the player's gender
                        text = text.get(lang, text.get(path.parent.name, text.get("*")))
                        if text is None:
                            continue
                    if int(key) in by_id:
                        by_id[int(key)]["text"] = text
                    else:
                        msg = {"id": int(key), "text": text}
                        doc["messages"].append(msg)
                        by_id[msg["id"]] = msg
            raw = mpc.build(doc)
            if container:
                dat = bytearray(next(c for t, c in container["chunks"] if t == "DAT"))
                (count,) = struct.unpack_from(">I", dat, 0)
                for m in mods:
                    for key, chance in m.get("talk_chances", {}).get(name, {}).items():
                        if not 0 <= int(key) < count or not 0 <= int(chance) <= 100:
                            raise ValueError(f"{m['name']}: talk_chances {name} {key}: lines are 0-{count - 1}, "
                                             "chances 0-100")
                        struct.pack_into(">h", dat, 4 + 4 * int(key), int(chance))
                    for key, emote in m.get("talk_expressions", {}).get(name, {}).items():
                        if not 0 <= int(key) < count or not 0 <= int(emote) <= 40:
                            raise ValueError(f"{m['name']}: talk_expressions {name} {key}: lines are 0-{count - 1}, "
                                             "expressions 0-40 (the speaker's presets in param/emote/emt.dat)")
                        struct.pack_into(">h", dat, 6 + 4 * int(key), int(emote))
                container["chunks"] = [[t, raw if t == "MPC" else bytes(dat) if t == "DAT" else c]
                                       for t, c in container["chunks"]]
                raw = pbin.build(container)
            emit(path.relative_to(files), raw)


def build_event_vars(files, mods, emit):
    """"event_vars": {"loveW": {"893": {"chara0": 1, "msgPack": 40, "msg0_0": "RENA_L000015"}}} adds (or
    replaces) an event's block in event/varSet_<file>.db (main, sub, loveM, loveW): chara0 is who the
    event's character -10 is, msgPack the message file msg_bank_load(-1, 0) loads (bank numbers as in
    msg_bank_load), msg0_0 the message set its lines -320 + n come from. A new event needs one to use
    -10 or bank -1; the love files hold the bachelorettes' (W) and the bachelors' (M) events."""
    from apmod import evt_db
    for name in sorted({f for m in mods for f in m.get("event_vars", {})}):
        if name not in ("main", "sub", "loveM", "loveW"):
            raise ValueError(f"event_vars: {name!r} must be main, sub, loveM or loveW")
        rel = Path("event") / f"varSet_{name}.db"
        doc = evt_db.parse((files / rel).read_bytes())
        by_no = {str(evt_db.get(b, "evtNo")): b for b in doc["blocks"]}
        for m in mods:
            for key, spec in m.get("event_vars", {}).get(name, {}).items():
                fields = [["evtNo", str(int(key))]] + [[k, v] for k, v in spec.items()]
                if str(int(key)) in by_no:
                    by_no[str(int(key))]["fields"] = fields
                else:
                    block = {"fields": fields, "_gap": ""}
                    doc["blocks"].append(block)
                    by_no[str(int(key))] = block
        emit(rel, evt_db.build(doc))


TRIGGER_DEFAULTS = [("fdOut", 0), ("fdIn", 0), ("bgm", 0), ("oneShot", 0)]


def build_event_triggers(files, mods, emit):
    """"event_triggers": {"main": {"edit": [{"match": {"evtNo": 1}, "set": {"oneShot": 0},
    "remove": ["attr"]}] (a list in "match" matches any of its values), "add": [{"evtNo": 1, "type": "map", "nowMapCtg": 0, "nowMapId": 1}]}}
    edits event/trig_main.db (or trig_sub / trig_love). Added triggers get class "trig", fdOut/fdIn/bgm
    0, oneShot 0 and timeS -1 unless given. The game keeps one trigger per event, so adding one for an
    event that already has a trigger replaces it."""
    from apmod import evt_db

    def festival(spec):
        """"festival": "harmony_day" (see evt_db.FESTIVALS) -> "fes": 7"""
        spec = dict(spec)
        if "festival" in spec:
            f = spec.pop("festival")
            if isinstance(f, str) and f not in evt_db.FESTIVALS:
                raise ValueError(f"event_triggers: festival {f!r} is not one of {', '.join(evt_db.FESTIVALS)}")
            spec["fes"] = evt_db.FESTIVALS.get(f, f)
        return spec
    for group in sorted({g for m in mods for g in m.get("event_triggers", {})}):
        if group not in ("main", "sub", "love"):
            raise ValueError(f"event_triggers: {group!r} must be main, sub or love")
        rel = Path("event") / f"trig_{group}.db"
        doc = evt_db.parse((files / rel).read_bytes())
        for m in mods:
            spec = m.get("event_triggers", {}).get(group, {})
            for rule in spec.get("edit", []):
                hits = [b for b in doc["blocks"]
                        if all(evt_db.get(b, k) in v if isinstance(v, list) else evt_db.get(b, k) == v
                               for k, v in rule["match"].items())]
                if not hits:
                    raise ValueError(f"{m['name']}: event_triggers {group}: nothing matches {rule['match']}")
                for b in hits:
                    for k, v in festival(rule.get("set", {})).items():
                        evt_db.set_field(b, k, v)
                    for k in rule.get("remove", []):
                        evt_db.remove_field(b, k)
            for new in spec.get("add", []):
                new = festival(new)
                if "evtNo" not in new or "type" not in new:
                    raise ValueError(f"{m['name']}: an added trigger needs evtNo and type")
                fields = [["class", "trig"], ["evtNo", new["evtNo"]]]
                fields += [[k, new.get(k, d)] for k, d in TRIGGER_DEFAULTS]
                fields += [[k, v] for k, v in new.items() if k not in ("evtNo", "timeS", "timeE")
                           and k not in dict(TRIGGER_DEFAULTS)]
                fields += [["timeS", new.get("timeS", -1)]] + ([["timeE", new["timeE"]]] if "timeE" in new else [])
                # the game keeps one trigger per event (a table indexed by evtNo), so a trigger for an
                # event that already has one replaces it
                old = next((b for b in doc["blocks"] if evt_db.get(b, "evtNo") == new["evtNo"]), None)
                if old:
                    old["fields"] = fields
                    print(f"{m['name']}: replaced the trigger of {group} event {new['evtNo']}")
                else:
                    doc["blocks"].append({"fields": fields, "_gap": ""})
                    print(f"{m['name']}: added a {new['type']} trigger for {group} event {new['evtNo']}")
        emit(rel, evt_db.build(doc))


def build_schedules(files, mods, emit):
    """"schedules": {"17": {"normal": [{"hour": 6, "map": [1, 14], "point": "TG_HRBL_1ST"}, ...]}}
    replaces a villager's steps for the named day types (schedule.DAY_TYPES). Keys are talk numbers
    (17 = Hamilton) or a file name such as "SchA0141" for the alternative schedules."""
    from apmod import schedule
    docs = {}
    alts = schedule.alternatives((files / "param/sche/conditional.dat").read_bytes())
    fields = {}

    def field(n):
        if n not in fields:
            path = files / f"param/field/info/fld_info{4 * n:02d}.pBin"
            fields[n] = schedule.field_routes(path.read_bytes()) if path.exists() else ({}, {})
        return fields[n]

    for m in mods:
        for key, days in m.get("schedules", {}).items():
            n = int(key[4:]) if key.startswith("SchA") else schedule.talk_to_file(int(key))
            name = f"SchA{n:04d}.sca"
            if not key.startswith("SchA"):
                later = sorted({(f, flag) for f, flag in alts.get(int(key), []) if f != n and flag != 0xFFFF})
                if later:
                    print(f"{m['name']}: note: villager {key} later switches to "
                          + ", ".join(f"SchA{f:04d} (flag {flag})" for f, flag in later)
                          + "; edit those with their file name")
            if name not in docs:
                path = files / "param/sche" / name
                if not path.exists():
                    raise ValueError(f"{m['name']}: schedules: no {name}")
                docs[name] = schedule.parse(path.read_bytes())
            for day, steps in days.items():
                if day not in schedule.DAY_TYPES:
                    raise ValueError(f"{m['name']}: schedules {key}: day types are {', '.join(schedule.DAY_TYPES)}")
                hours = [s["hour"] for s in steps]
                if hours != sorted(hours):
                    raise ValueError(f"{m['name']}: schedules {key} {day}: steps must be in hour order")
                docs[name]["days"][schedule.DAY_TYPES.index(day)] = [
                    {"hour": s["hour"], "map": list(s["map"]), "point": s["point"],
                     "behaviour": list(s.get("behaviour", [0, 1, 2]))} for s in steps]
                for problem in schedule.check(docs[name]["days"][schedule.DAY_TYPES.index(day)], field,
                                              festival=schedule.DAY_TYPES.index(day) >= 4):
                    print(f"{m['name']}: warning: schedules {key} {day}: {problem}")
            print(f"{m['name']}: schedule {name} ({', '.join(days)})")
    for name, doc in docs.items():
        emit(Path("param/sche") / name, schedule.build(doc))


# Spare files for new event scripts and item models. The game finds files by number in main.dol's file
# table, so new content has to take over files that exist on the disc: the developers' test scripts
# (script/test/), which only the debug script viewer lists. Not script/test/matsuzawa/: events 256-258
# use three of its files. 183 files: item models take them from the start of SPARE_FILES, event
# scripts from the start of EVENT_SPARE_FILES (the other end).
_SAMPLES = [(18301 + k, f"script/test/sample/sample_{k:03d}.opb") for k in range(128)]
_EXTRA = [(first + k, f"script/test/{folder}/{prefix}_test{k:02d}.opb")
          for first, folder, prefix, count in ((18256, "kanno", "ka", 1), (18257, "kimura", "ki", 10),
                                               (18267, "kouda", "ko", 10), (18277, "matsu", "ma", 4),
                                               (18291, "nobo", "no", 10), (18429, "taka", "ta", 10),
                                               (18439, "yama", "ya", 10))
          for k in range(count)]
SPARE_FILES = _SAMPLES[::-1] + _EXTRA[::-1]
EVENT_SPARE_FILES = _SAMPLES + _EXTRA

# main.dol's event table: 3322 x (u32 category 0 main / 1 sub / 2 love, u32 script file number or -1,
# u32 variant: -1, or which character-specific scripts stand in, e.g. RENA_S000526). The event runner
# loads an event's script by that file number (lookups at 0x801320A0).
EVENT_TABLE, EVENT_COUNT = 0x80485160, 3322
EVENT_GROUPS = ["main", "sub", "love"]


def read_event_table(files):
    dol = files.parent / "sys" / "main.dol"
    data = dol.read_bytes()
    offs, addrs, sizes = (struct.unpack_from(">18I", data, o) for o in (0, 0x48, 0x90))
    for o, a, n in zip(offs, addrs, sizes):
        if a <= EVENT_TABLE < a + n:
            base = o + EVENT_TABLE - a
            return [struct.unpack_from(">3i", data, base + 12 * i) for i in range(EVENT_COUNT)]
    raise ValueError(f"{dol}: no event table (is this the USA disc?)")


def plan_new_events(files, mods):
    """"events": {"208": {"script": "x.opal", "trigger": {"type": "map", ...}, "conditions": [...]}}
    adds an event in one of the game's empty event slots (no script, no trigger; e.g. sub events
    208-226; a name instead of a number, e.g. "heart_2", gets a free one: apmod/alloc.py). The script goes into a spare disc file, a memory patch points the event table at it, and
    the trigger and condition block (empty unless given) are added to the event's group. Returns
    {(group, event): (mod, script, spare path)}; the trigger/condition/code entries are added to the mods."""
    if not any("events" in m for m in mods):
        return {}
    table = read_event_table(files)
    models = set(SPARE_FILES[:sum(len(m.get("item_models", {})) + len(m.get("furniture_models", {}))
                                  + len(m.get("accessory_models", {})) for m in mods)])
    spare = [f for f in EVENT_SPARE_FILES if f not in models]
    out, shared = {}, {}
    for m in mods:
        for key, spec in m.get("events", {}).items():
            no = int(key)
            if not 0 <= no < EVENT_COUNT:
                raise ValueError(f"{m['name']}: event {no}: events are numbered 0-{EVENT_COUNT - 1}")
            ctg, fileno, variant = table[no]
            group = EVENT_GROUPS[ctg]
            if fileno != -1 or variant != -1:
                raise ValueError(f"{m['name']}: event {no} already has a script; use \"scripts\" to replace it")
            if (group, no) in out:
                raise ValueError(f"{m['name']}: event {no} is added twice")
            if "script" not in spec or "trigger" not in spec:
                raise ValueError(f"{m['name']}: event {no} needs a script and a trigger")
            if (id(m), spec["script"]) not in shared:    # events of a mod with the same script share a file
                if not spare:
                    raise ValueError("out of spare files for new events")
                shared[(id(m), spec["script"])] = spare.pop(0)
            number, rel = shared[(id(m), spec["script"])]
            out[(group, no)] = (m, spec["script"], Path(rel))
            m.setdefault("event_triggers", {}).setdefault(group, {}).setdefault("add", []).append(
                {"evtNo": no, **spec["trigger"]})
            m.setdefault("event_conditions", {}).setdefault(group, {})[str(no)] = spec.get("conditions", [])
            m.setdefault("code", []).append({"address": EVENT_TABLE + 12 * no + 4, "original": "FFFFFFFF",
                                             "value": f"{number:08X}",
                                             "comment": f"{group} event {no} plays {rel}"})
    return out


def model_scale_paths(files, mods):
    """"model_scale": {"HRK077": 1.066} makes a character (or any skinned model) bigger or smaller: the
    number scales its "Bone_Root" node, which the game draws everything else under. {"HRK077":
    {"Bone_Root": 1.066, "Head": 0.95}} scales named nodes instead (multiplying their own scale; node
    names: the joints in an export-model .glb). Models are named by file (cg/3d/**/NAME.cmp). Returns {rel path:
    [(mod, {node: factor})]} in mod order."""
    out = {}
    for m in mods:
        for name, spec in m.get("model_scale", {}).items():
            found = gamefiles.named(files / "cg/3d", f"{name.upper()}.cmp")
            if not found:
                raise ValueError(f"{m['name']}: model_scale: no model {name} under cg/3d")
            scales = {"Bone_Root": spec} if isinstance(spec, (int, float)) else spec
            if not all(isinstance(v, (int, float)) and 0 < v < 10 for v in scales.values()):
                raise ValueError(f"{m['name']}: model_scale {name}: factors are numbers above 0, like 1.066")
            out.setdefault(found[0].relative_to(files).as_posix(), []).append((m, scales))
    return out


def build_item_models(files, mods, emit):
    """Make the "item_models" ({"radish": {"copy_from": "FRM024", "model": "x.glb", "textures":
    {"T_FRM024_KABU": "x.png"}}}) and write each into a spare file. Returns {name: (group, file number)}."""
    from apmod import gltf_import, model_write
    groups = [g for g, _ in item_dat.MODEL_GROUPS]
    slots, spare = {}, list(SPARE_FILES)
    for m in mods:
        for name, spec in m.get("item_models", {}).items():
            if name in slots:
                raise ValueError(f"{m['name']}: item model {name!r} is defined twice")
            src = spec.get("copy_from", "")
            group = src[:3].upper()
            path = files / "cg/3d/itm" / group / f"{src.upper()}.cmp"
            if group not in groups or not path.exists():
                raise ValueError(f"{m['name']}: item model {name!r}: copy_from must name a file in cg/3d/itm, "
                                 f"e.g. FRM024 (got {src!r})")
            for f in [spec.get("model")] + list(spec.get("textures", {}).values()):
                if f and not (m["dir"] / f).exists():
                    raise ValueError(f"{m['name']}: missing {m['dir'] / f} (if the mod has a make_*.py script, "
                                     "run it first: it makes these files from your copy of the game)")
            data = path.read_bytes()
            if "model" in spec:
                print(f"{m['name']}: item model {name}: importing {spec['model']}")
                data, _ = gltf_import.import_meshes(data, m["dir"] / spec["model"])
            if "textures" in spec:
                print(f"{m['name']}: item model {name}: textures")
                data = model_write.import_textures(data, {k: model_write.load_png(m["dir"] / v)
                                                          for k, v in spec["textures"].items()})
            if not spare:
                raise ValueError("out of spare files for item models")
            number, rel = spare.pop(0)
            emit(Path(rel), data)
            gi = groups.index(group)
            slots[name] = (gi, number - item_dat.MODEL_GROUPS[gi][1])
            print(f"{m['name']}: item model {name} -> {rel}")
    return slots


def furniture_model_files(files):
    """The furniture models in the order the game numbers them: cg/3d/prp/PRP*.pBin, sorted (the game's
    file table lists them so, from entry prp_dat.MODEL_BASE)."""
    return sorted((files / "cg/3d/prp").glob("PRP*.pBin"))


def build_furniture_models(files, mods, emit, first_spare):
    """Make the "furniture_models" ({"blue_cabinet": {"copy_from": "PRP063" or a furniture number,
    "model": "x.glb", "textures": {"T_PRP063_CLSTS": "x.png"}}}) and write each into a spare file (after
    the item models'). A model's textures are its styles: texture N is variant N. Returns {name: the
    model number the furniture table uses (file number - 0x273A)}."""
    from apmod import gltf_import, model_write
    pool = furniture_model_files(files)
    base = None
    slots, spare = {}, list(SPARE_FILES[first_spare:])
    for m in mods:
        for name, spec in m.get("furniture_models", {}).items():
            if name in slots:
                raise ValueError(f"{m['name']}: furniture model {name!r} is defined twice")
            src = spec.get("copy_from")
            if isinstance(src, int):
                if base is None:
                    base = prp_dat.parse((text_roots(files)[0] / "prop/prp.dat").read_bytes())
                if not 0 <= src < len(base["furniture"]):
                    raise ValueError(f"{m['name']}: furniture model {name!r}: no furniture {src}")
                k = base["furniture"][src]["model"]
                path = pool[k] if 0 <= k < len(pool) else None
            else:
                path = files / "cg/3d/prp" / f"{str(src).upper()}.pBin"
            if path is None or not path.exists():
                raise ValueError(f"{m['name']}: furniture model {name!r}: copy_from must be a furniture number or a "
                                 f"model in cg/3d/prp, e.g. PRP063 (got {src!r})")
            for f in [spec.get("model")] + list(spec.get("textures", {}).values()):
                if f and not (m["dir"] / f).exists():
                    raise ValueError(f"{m['name']}: missing {m['dir'] / f} (if the mod has a make_*.py script, "
                                     "run it first: it makes these files from your copy of the game)")
            data = path.read_bytes()
            if "model" in spec:
                print(f"{m['name']}: furniture model {name}: importing {spec['model']}")
                data, _ = gltf_import.import_meshes(data, m["dir"] / spec["model"])
            if "textures" in spec:
                print(f"{m['name']}: furniture model {name}: textures")
                data = model_write.import_textures(data, {k: model_write.load_png(m["dir"] / v)
                                                          for k, v in spec["textures"].items()})
            if not spare:
                raise ValueError("out of spare files for furniture models")
            number, rel = spare.pop(0)
            emit(Path(rel), data)
            slots[name] = number - prp_dat.MODEL_BASE
            print(f"{m['name']}: furniture model {name} ({path.name}) -> {rel}")
    return slots


def build_accessory_models(files, mods, emit, first_spare):
    """Make the "accessory_models" ({"green_hat": {"copy_from": "ATC070" or an accessory number,
    "model": "x.glb", "textures": {"0": "x.png"}}}) and write each into a spare file (after the item
    and furniture models'). An accessory model's textures are its styles (an accessory's "variant").
    Returns {name: the model number atc_define.dat uses (file number - 0x53C)}."""
    from apmod import gltf_import, model_write
    atc = sorted((files / "cg/3d/atc").glob("ATC*.cmp"))
    define = None
    slots, spare = {}, list(SPARE_FILES[first_spare:])
    for m in mods:
        for name, spec in m.get("accessory_models", {}).items():
            if name in slots:
                raise ValueError(f"{m['name']}: accessory model {name!r} is defined twice")
            src = spec.get("copy_from")
            if isinstance(src, int):
                if define is None:
                    define = costume_dat.atc_define((files / "param/atc/atc_define.dat").read_bytes())
                if not 0 <= src < len(define):
                    raise ValueError(f"{m['name']}: accessory model {name!r}: no accessory {src}")
                k = define[src][0]
                path = atc[k] if 0 <= k < len(atc) else None
            else:
                path = files / "cg/3d/atc" / f"{str(src).upper()}.cmp"
            if path is None or not path.exists():
                raise ValueError(f"{m['name']}: accessory model {name!r}: copy_from must be an accessory number or a "
                                 f"model in cg/3d/atc, e.g. ATC070 (got {src!r})")
            for f in [spec.get("model")] + list(spec.get("textures", {}).values()):
                if f and not (m["dir"] / f).exists():
                    raise ValueError(f"{m['name']}: missing {m['dir'] / f} (if the mod has a make_*.py script, "
                                     "run it first: it makes these files from your copy of the game)")
            data = path.read_bytes()
            if "model" in spec:
                print(f"{m['name']}: accessory model {name}: importing {spec['model']}")
                data, _ = gltf_import.import_meshes(data, m["dir"] / spec["model"])
            if "textures" in spec:
                print(f"{m['name']}: accessory model {name}: textures")
                data = model_write.import_textures(data, {k: model_write.load_png(m["dir"] / v)
                                                          for k, v in spec["textures"].items()})
            if not spare:
                raise ValueError("out of spare files for accessory models")
            number, rel = spare.pop(0)
            emit(Path(rel), data)
            slots[name] = number - costume_dat.ATC_BASE
            print(f"{m['name']}: accessory model {name} ({path.name}) -> {rel}")
    return slots


def assign_furniture_models(doc, slots):
    """Furniture with "model": NAME gets that furniture model's number."""
    for e in doc["furniture"]:
        if isinstance(e.get("model"), str):
            if e["model"] not in slots:
                raise ValueError(f"furniture {e['index']}: no furniture model {e['model']!r} "
                                 "(define it under \"furniture_models\")")
            e["model"] = slots[e["model"]]


def assign_item_models(doc, slots):
    """Give items with "model": NAME a new model-table entry for that item model, keeping the level and
    sparkle bytes of the entry they had (copied items keep their source's: quality sparkles)."""
    for item in doc["items"]:
        name = item.pop("model", None)
        if name is None:
            continue
        if name not in slots:
            raise ValueError(f"item {item['id']}: no item model {name!r} (define it under \"item_models\")")
        group, offset = slots[name]
        old = doc["models"][item["model_ref"]] if item["model_ref"] < len(doc["models"]) else [0, 0, 0, 0, 0]
        doc["models"].append([offset, old[1], group, old[3], old[4]])
        item["model_ref"] = len(doc["models"]) - 1


# Code patches (USA RBIEE9 main.dol), applied in memory by Riivolution: (address, original, new, why).
# The held-item classifier at 0x8015734C counts items 70-123 as seeds except the placeholder 89, and
# 124-143 as nothing ("Set Down"); these changes make them seeds, so the free crop rows 19 and 55-73
# (seed items 89 and 125-143) can be planted.
# "[dolphin]": the native port leaves these out and does the same itself (NWiiRecomp mods.cpp, SeedSlots),
# so they work there without translating the game again
EXTRA_SEED_SLOTS = [(0x801573E4, "2C03007C", "2C030090", "[dolphin] seeds end at item 144 instead of 124")]
SEED_89 = [(0x801573EC, "2C030059", "2C03FFFF", "[dolphin] item 89 is a seed")]


def talk_how_often(mods, files=None):
    """"talk_how_often": {"24": "day", "34": "visit", "36": "any"} sets how often a talk line can be said,
    by line number (the same line in every villager's talk file; README "When villagers say each line"):
    "day" once a day, "visit" once per area visit, "any" no limit (or 0 / 1 / 255). Later mods win.
    Returns code patches for the table in main.dol (0x804A9F40, one byte per line)."""
    from apmod import talk_triggers as tt
    values = {"day": 0, "visit": 1, "any": 255}
    final = {}
    for m in mods:
        for key, v in m.get("talk_how_often", {}).items():
            line = int(key)
            v = values.get(v, v) if isinstance(v, str) else v
            if not 0 <= line < tt.ONCE_LINES or v not in (0, 1, 255):
                raise ValueError(f"{m['name']}: talk_how_often {key}: lines are 0-{tt.ONCE_LINES - 1}, "
                                 "values \"day\", \"visit\" or \"any\"")
            final[line] = (v, m["name"])
    original = None
    if final and files is not None:
        try:
            original = tt.once_table((Path(files).parent / "sys" / "main.dol").read_bytes())
        except OSError:
            pass
    names = {0: "once a day", 1: "once per area visit", 255: "any time"}
    out = []
    for line, (v, who) in sorted(final.items()):
        orig = f"{original[line]:02X}" if original else ""
        if original and original[line] == v:
            continue
        out.append((tt.ONCE_ADDR + line, orig, f"{v:02X}", f"{who}: talk line {line} {names[v]}"))
    return out


def code_patches(mods, files=None):
    """Code patches the mods need: automatic ones (new seed slots, talk line how-often) plus any listed
    under "code"."""
    out = talk_how_often(mods, files)
    seeds = {int(c.get("seed", -1)) for m in mods for c in m.get("crops", {}).values()}
    items = {int(k) for m in mods for k in m.get("items", {})}
    if (seeds | items) & set(range(124, 144)):
        out += EXTRA_SEED_SLOTS
    if 89 in seeds | items:
        out += SEED_89
    for m in mods:
        for c in m.get("code", []):
            out.append((int(str(c["address"]), 16) if isinstance(c["address"], str) else c["address"],
                        c["original"], c["value"], c.get("comment", m["name"])))
    return out


def write_riivolution_xml(out_root, written, mods, files=None):
    from xml.sax.saxutils import quoteattr
    lines = "\n".join(
        f'    <file disc={quoteattr("/" + p.as_posix())} external={quoteattr(p.as_posix())} resize="true" />'
        for p in written)
    for addr, orig, new, why in code_patches(mods, files):
        check = f' original="{orig}"' if orig else ""
        lines += f'\n    <memory offset="0x{addr:08X}" value="{new}"{check} /> <!-- {why} -->'
        print(f"code patch at 0x{addr:08X}: {why}")
    names = quoteattr(", ".join(m["name"] for m in mods))
    # (the id: Dolphin otherwise remembers the choice under the mods' names, so it would be off again
    # after every change to which mods are on; default="1": on to begin with)
    xml = f"""<wiidisc version="1">
  <id game="RBIE" />
  <options>
    <section name="Animal Parade mods">
      <option id="{PATCH_ID}" name={names} default="1">
        <choice name="Enabled"><patch id="{PATCH_ID}" /></choice>
      </option>
    </section>
  </options>
  <patch id="{PATCH_ID}" root="/{PATCH_ID}">
{lines}
  </patch>
</wiidisc>
"""
    xml_dir = out_root / "riivolution"
    xml_dir.mkdir(parents=True, exist_ok=True)
    (xml_dir / f"{PATCH_ID}.xml").write_text(xml, encoding="utf-8")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("dump", help="write items and shops as JSON for reference")
    p.add_argument("files"); p.add_argument("out")
    p.add_argument("--lang", default="eng", help="language folder to dump (default eng)")
    p.set_defaults(func=cmd_dump)
    p = sub.add_parser("verify", help="check that every supported file rebuilds byte-for-byte")
    p.add_argument("files")
    p.set_defaults(func=cmd_verify)
    p = sub.add_parser("build", help="apply mods and write a Riivolution patch for Dolphin")
    p.add_argument("files"); p.add_argument("mods")
    p.add_argument("--dolphin", default=DEFAULT_DOLPHIN,
                   help=f"Dolphin user folder (default {DEFAULT_DOLPHIN})")
    p.set_defaults(func=cmd_build)
    p = sub.add_parser("export-model", help="export .cmp models to glTF (.glb) or OBJ")
    p.add_argument("--animations", action="store_true",
                   help="characters: add the everyday motions the game loads with them (their motion pack)")
    p.add_argument("--motion", action="append", default=[],
                   help="characters: add a cutscene motion by number (as motion_load uses them; can repeat), or 'all'")
    p.add_argument("--body", help="characters: the motion folder to use (MOC00-MOC10, MOA00...), instead of the matched one")
    p.add_argument("models", nargs="+"); p.add_argument("out")
    p.add_argument("--format", choices=["glb", "obj"], default="glb",
                   help="glb (default: one file, keeps vertex colors and transparency) or obj")
    p.add_argument("--season", choices=["spring", "summer", "fall", "winter"], default="spring",
                   help="glb: show the model as in this season (default spring)")
    p.add_argument("--hour", type=int, default=12, help="glb: show the model at this hour, 0-23 (default 12)")
    p.add_argument("--all", action="store_true",
                   help="glb: include every mesh; season/time-dependent ones are grouped so you can hide them")
    p.add_argument("--face", type=int, help="characters: show this expression (0-31; animals 0-1; "
                   "see the expressions command) instead of the default face")
    p.set_defaults(func=cmd_export_model)
    p = sub.add_parser("expressions", help="list a character model's face expressions (UVM); --preview draws them")
    p.add_argument("model"); p.add_argument("--preview", metavar="OUT.png")
    p.set_defaults(func=cmd_expressions)
    p = sub.add_parser("import-model", help="put edited meshes from a .glb/.gltf back into a .cmp model")
    p.add_argument("model", help="the original .cmp"); p.add_argument("gltf"); p.add_argument("out")
    p.set_defaults(func=cmd_import_model)
    p = sub.add_parser("export-textures", help="save a model's textures as PNG files")
    p.add_argument("models", nargs="+"); p.add_argument("out")
    p.set_defaults(func=cmd_export_textures)
    p = sub.add_parser("import-textures", help="replace a model's textures with PNG files")
    p.add_argument("model"); p.add_argument("out")
    p.add_argument("textures", nargs="+", help="NAME=FILE.png, NAME being the texture name or number")
    p.set_defaults(func=cmd_import_textures)
    p = sub.add_parser("pack-export", help="save every game texture as PNG under its readable texture-pack name")
    p.add_argument("files"); p.add_argument("out")
    p.add_argument("--only", default="", help="only names starting with this, e.g. cg/3d/bld")
    p.set_defaults(func=cmd_pack_export)
    p = sub.add_parser("pack-rename", help="copy a Dolphin texture pack with its files renamed to readable names")
    p.add_argument("files"); p.add_argument("pack"); p.add_argument("out")
    p.set_defaults(func=cmd_pack_rename)
    p = sub.add_parser("looks-masks", help="find the player's hair and eyes on their textures (for the native port's Character tab)")
    p.add_argument("game_files")
    p.add_argument("out_dir")
    p.add_argument("--clean", help="a folder of cleaned player textures (PCCnnn_cmp/tex1_*.png) to look at instead")
    p.add_argument("--children", action="store_true",
                   help="only the player's children's (their skin), into a folder that already has the player's")
    p.set_defaults(func=cmd_looks_masks)
    p = sub.add_parser("looks-spread", help="copy hand fixes in an outfit's mask (the head on a body texture, or a "
                       "whole expression sheet) to the same look's other outfits")
    p.add_argument("masks", nargs="+", help="edited mask files (cg_3d_chr_model_PCC_PCCnnn_T_...-look.png)")
    p.add_argument("--out", help="where the results go (default: each mask's own folder; masks already "
                   "there are updated, the old ones kept in spread-backup)")
    p.add_argument("--bundled", default=str(Path(__file__).resolve().parent / "looks-masks"),
                   help="the masks to start from and their index.json (default: looks-masks beside apmod.py)")
    p.set_defaults(func=cmd_looks_spread)
    p = sub.add_parser("pack-wrap", help="list which textures the game tiles, mirrors or stretches")
    p.add_argument("files"); p.add_argument("out")
    p.add_argument("--seen", action="append", default=[],
                   help="a file the port wrote while playing with NWII_TEXWRAP=<file> (can repeat)")
    p.set_defaults(func=cmd_pack_wrap)
    args = ap.parse_args()
    try:
        sys.exit(args.func(args) or 0)
    except ModuleNotFoundError as e:
        if e.name not in OPTIONAL_PACKAGES:
            raise
        # (models and images need these; the rest of apmod doesn't, so a plain Python can build most mods)
        sys.exit(f"apmod: a mod switched on needs the Python package {OPTIONAL_PACKAGES[e.name]}, which isn't "
                 f"installed (it's used for models and images). Install it (e.g. python3 -m pip install --user "
                 f"{OPTIONAL_PACKAGES[e.name]}), or switch off the mods that add models, clothes or textures.")


if __name__ == "__main__":
    main()
