"""Fishing: param/fishing/fish_param.dat (the fish), fish_table.dat (what each fishing area holds) and
the fishing areas themselves (boxes in each outdoor map's param/field/info/fld_info{4N}.pBin). Shared
by all languages. Read from the game's code (0x80142880 loads both files; 0x80142a0c picks the fish).

fish_param.dat  "FSPM", u32 count (64), then 20-byte records (an unused one has item 0xFFFF):
  +0x00 u16 item          the item caught
  +0x02 s8  weight        its share of the area's picks, and of the bite rate (below)
  +0x03 u8  class         0-3, added up per class for the float's behaviour before a bite (0 junk
                          and small fish ... 3 the big ones: Shark, Skull Jellyfish, Tarpon)
  +0x04 u16 size_min      the size caught is a random value from size_min to size_max, x 0.1
  +0x06 u16 size_max      (Swordfish 800-1500: 80.0-150.0)
  +0x08 u16 fight_a       used while reeling in (the big fish have far more: Dorado 850);
  +0x0A u16 fight_b       which is stamina and which strength isn't confirmed
  +0x0C f32 f_c           1.0-2.0 (unconfirmed)
  +0x10 u32 when          when it bites: bits 0-7 weather (clear, sunny, cloudy, rain, thunderstorm,
                          typhoon, snow, heavy snow), 8-11 time of day (morning 5-7, day 8-14,
                          evening 15-18, night 19-4 o'clock), 12-15 season (spring ... winter)

fish_table.dat  "FSTB", u32 rows (64), u32 slots (8), then rows x slots u16 fish numbers (records
  of fish_param, 0-63). Row n is fishing area n. An unused row is all fish 45 (the Empty Can).

How a bite happens (every 5 s while the line is in the water, giving up after 23 s): the game adds
up the weights of the area's 8 slots whose fish may bite now (weather, time of day and season all
in its "when"), rolls 0-100, and a fish bites when the roll is at most that total (plus a bonus the
caller passes). The fish is then picked by weight among those slots: a fish in two slots is twice
as likely, and an area of light fish gets fewer bites.

Fishing areas: in each outdoor map's fld_info file, the EAD region nodes (0x44 bytes) of type 11
(+0x1C u16) are fishing areas. +0x00 name (16 bytes, e.g. FLD000fpl003), +0x18 u32 the fish_table
row, +0x20 three floats: the centre (x, y, z), +0x2C three floats: the box's size (its whole width:
confirmed in-game), +0x38 a turn (yaw, radians). The game looks straight down from the float; of the areas it is inside, the highest one
wins, so a big low box covers a pond and small higher boxes give its edges their own rows (the
farm pond: row 8, with 5, 6 and 7 along its banks).
"""

import struct
from pathlib import Path

WEATHER = ("clear", "sunny", "cloudy", "rain", "thunderstorm", "typhoon", "snow", "heavy_snow")
TIMES = ("morning", "day", "evening", "night")
SEASONS = ("spring", "summer", "fall", "winter")
EMPTY_ITEM = 0xFFFF
FILLER = 45          # the game's unused table cells: fish 45, the Empty Can
REC = struct.Struct(">HbBHHHHfI")
AREA_TYPE = 11


def when_names(mask):
    """{"weather": [...], "time": [...], "season": [...]} from a "when" mask (all of a kind: that list in full)."""
    return {"weather": [w for i, w in enumerate(WEATHER) if mask >> i & 1],
            "time": [t for i, t in enumerate(TIMES) if mask >> (8 + i) & 1],
            "season": [s for i, s in enumerate(SEASONS) if mask >> (12 + i) & 1]}


def when_mask(when):
    m = 0
    for key, names, shift in (("weather", WEATHER, 0), ("time", TIMES, 8), ("season", SEASONS, 12)):
        for n in when.get(key, names):
            if n not in names:
                raise ValueError(f"unknown {key} {n!r} (one of {', '.join(names)})")
            m |= 1 << (shift + names.index(n))
    return m | (when.get("_high", 0) << 16)


def parse_param(buf):
    if buf[:4] != b"FSPM":
        raise ValueError("not a fish_param.dat")
    (n,) = struct.unpack_from(">I", buf, 4)
    if len(buf) != 8 + REC.size * n:
        raise ValueError("fish_param.dat: unexpected size")
    fish = []
    for k in range(n):
        item, weight, cls, smin, smax, fa, fb, fc, mask = REC.unpack_from(buf, 8 + REC.size * k)
        when = when_names(mask)
        if mask >> 16:
            when["_high"] = mask >> 16
        fish.append({"fish": k, "item": -1 if item == EMPTY_ITEM else item, "weight": weight, "class": cls,
                     "size": [smin, smax], "fight_a": fa, "fight_b": fb, "f_c": fc, "when": when})
    return {"format": "apmod/fish_param.dat", "fish": fish}


def build_param(doc):
    out = bytearray(b"FSPM" + struct.pack(">I", len(doc["fish"])))
    for f in doc["fish"]:
        item = EMPTY_ITEM if f["item"] < 0 else f["item"]
        out += REC.pack(item, f["weight"], f["class"], f["size"][0], f["size"][1], f["fight_a"], f["fight_b"],
                        f["f_c"], when_mask(f["when"]))
    return bytes(out)


def parse_table(buf):
    if buf[:4] != b"FSTB":
        raise ValueError("not a fish_table.dat")
    rows, slots = struct.unpack_from(">II", buf, 4)
    if len(buf) != 12 + 2 * rows * slots:
        raise ValueError("fish_table.dat: unexpected size")
    v = struct.unpack_from(f">{rows * slots}H", buf, 12)
    return {"format": "apmod/fish_table.dat", "slots": slots,
            "areas": [list(v[r * slots:(r + 1) * slots]) for r in range(rows)]}


def build_table(doc):
    slots, rows = doc["slots"], doc["areas"]
    out = bytearray(b"FSTB" + struct.pack(">II", len(rows), slots))
    for r, row in enumerate(rows):
        if len(row) != slots:
            raise ValueError(f"fishing area {r}: exactly {slots} slots")
        out += struct.pack(f">{slots}H", *row)
    return bytes(out)


# apmod verify: parse/build pairs by file name
class _Fmt:
    def __init__(self, parse, build):
        self.parse, self.build = parse, build


param_dat = _Fmt(parse_param, build_param)
table_dat = _Fmt(parse_table, build_table)


# the maps' info files: (category as schedule.map_names numbers them, folder, file prefix, number -> map)
INFO = ((0, "param/field/info", "fld_info", lambda n: n // 4), (1, "param/ins/info", "ins_info", lambda n: n),
        (2, "param/dungeon/info", "drm_info", lambda n: n))


def areas(files):
    """Every fishing area box: [{"category" (0 outdoors, 1 inside, 2 mines), "map", "file", "name",
    "row", "centre", "size", "yaw"}]."""
    from . import model as M
    out = []
    paths = [(cat, folder, num, p) for cat, folder, prefix, num in INFO
             for p in sorted(Path(files, folder).glob(prefix + "*.pBin"))]
    for cat, folder, num, p in paths:
        n = num(int("".join(ch for ch in p.stem if ch.isdigit())))
        buf = p.read_bytes()
        for _tag, off, size in M.chunks(buf):
            c = buf[off:off + size]
            if c[:4] != b"EAD\0" or len(c) < 20:
                continue
            hdr, _one, _zero, count = struct.unpack_from(">4I", c, 4)
            for k in range(count):
                o = hdr + 0x44 * k
                if o + 0x44 > len(c):
                    break
                row, typ = struct.unpack_from(">IH", c, o + 0x18)
                if typ != AREA_TYPE:
                    continue
                f = struct.unpack_from(">7f", c, o + 0x20)
                out.append({"category": cat, "map": n, "file": f"{folder}/{p.name}",
                            "name": c[o:o + 16].split(b"\0")[0].decode("latin1"), "row": row,
                            "centre": [round(x, 3) for x in f[0:3]], "size": [round(x, 3) for x in f[3:6]],
                            "yaw": round(f[6], 4)})
    return out


# ---- mods: the "fishing" section
#
#   "fishing": {
#     "fish":  {"0": {"weight": 8},                              change a fish (any of FISH_EDITABLE)
#               "52": {"copy_from": 26, "item": 1490, "when": {"season": ["summer"]}}},  a new fish
#     "areas": {"8": [0, 0, 0, 0, 0, 0, 0, 0]},                  an area's slots (1-8 fish numbers)
#     "boxes": {"FLD000fpl003": {"row": 48}},                    move, resize or re-point a box
#     "new_boxes": [{"map": 0, "row": 48, "centre": [20, 7.5, 30], "size": [2, 1, 5], "yaw": 0}]
#   }
# "when" replaces only the kinds it names (a fish keeps its seasons when only "time" is given).
# An area given fewer than 8 fish has its other slots pointed at an unused, weightless fish, so they
# never bite. A new box goes on an outdoor map ("map": N) or a mine map ("mine": N).

FISH_EDITABLE = {"item", "weight", "class", "size", "fight_a", "fight_b", "f_c", "when"}
BOX_EDITABLE = {"row", "centre", "size", "yaw"}
NODE = struct.Struct(">16sIHHIHH9f")


class FishingError(ValueError):
    pass


def _check_fish(f, where):
    if not isinstance(f["item"], int) or not -1 <= f["item"] < EMPTY_ITEM:
        raise FishingError(f"{where}: item must be an item number")
    if not isinstance(f["weight"], int) or not 0 <= f["weight"] <= 127:
        raise FishingError(f"{where}: weight must be 0-127")
    if f["class"] not in (0, 1, 2, 3):
        raise FishingError(f"{where}: class must be 0-3")
    s = f["size"]
    if not (isinstance(s, list) and len(s) == 2 and all(isinstance(x, int) and 0 <= x <= 0xFFFF for x in s)
            and s[0] <= s[1]):
        raise FishingError(f"{where}: size must be [min, max] (whole numbers, 0.1 units)")
    for k in ("fight_a", "fight_b"):
        if not isinstance(f[k], int) or not 0 <= f[k] <= 0xFFFF:
            raise FishingError(f"{where}: {k} must be 0-65535")
    try:
        when_mask(f["when"])
    except ValueError as e:
        raise FishingError(f"{where}: {e}") from None


def apply_fishing(param, table, section, mod):
    """One mod's "fishing" fish and areas onto the parsed fish_param/fish_table docs."""
    fish, rows = param["fish"], table["areas"]
    for key, changes in (section.get("fish") or {}).items():
        k = int(key)
        where = f"[{mod}] fishing fish {k}"
        if not 0 <= k < len(fish):
            raise FishingError(f"{where}: no such fish (0-{len(fish) - 1})")
        changes = dict(changes)
        src = changes.pop("copy_from", None)
        if src is not None:
            if not 0 <= int(src) < len(fish):
                raise FishingError(f"{where}: copy_from {src}: no such fish")
            fish[k] = {**json_copy(fish[int(src)]), "fish": k}
        for f, v in changes.items():
            if f not in FISH_EDITABLE:
                raise FishingError(f"{where}: unknown field {f!r} (editable: {', '.join(sorted(FISH_EDITABLE))})")
            if f == "when":
                if not isinstance(v, dict):
                    raise FishingError(f"{where}: when must be {{\"weather\"/\"time\"/\"season\": [...]}}")
                fish[k]["when"] = {**fish[k]["when"], **v}
            else:
                fish[k][f] = v
        _check_fish(fish[k], where)
    for key, slots in (section.get("areas") or {}).items():
        r = int(key)
        where = f"[{mod}] fishing area {r}"
        if not 0 <= r < len(rows):
            raise FishingError(f"{where}: no such area (0-{len(rows) - 1})")
        if not isinstance(slots, list) or not 1 <= len(slots) <= table["slots"]:
            raise FishingError(f"{where}: give 1-{table['slots']} fish numbers")
        for x in slots:
            if not isinstance(x, int) or not 0 <= x < len(fish):
                raise FishingError(f"{where}: {x!r} is not a fish number (0-{len(fish) - 1})")
        rows[r] = list(slots) + [None] * (table["slots"] - len(slots))   # filled in by finish()


def finish(param, table):
    """Points short areas' spare slots at an unused weightless fish; checks every used slot has a fish."""
    blank = next((f["fish"] for f in param["fish"] if f["item"] < 0 and f["weight"] == 0), None)
    for r, row in enumerate(table["areas"]):
        if None in row:
            if blank is None:
                raise FishingError(f"fishing area {r}: give all {table['slots']} fish (every unused fish slot is "
                                   "taken, so there is no blank one for the rest)")
            row[:] = [blank if x is None else x for x in row]
        for x in row:
            f = param["fish"][x]
            if f["item"] < 0 and f["weight"] > 0:
                raise FishingError(f"fishing area {r}: fish {x} has no item but a weight")


def json_copy(v):
    import copy
    return copy.deepcopy(v)


def _info_rel(cat, n):
    return f"param/field/info/fld_info{4 * n:02d}.pBin" if cat == 0 else f"param/dungeon/info/drm_info{n:03d}.pBin"


def _read_info(buf):
    """(pbin doc with the file's own tags, index of the fishing-box chunk or None, [node dicts])."""
    from . import pbin
    doc = pbin.parse(buf)
    for k, ch in enumerate(doc["chunks"]):
        ch[0] = buf[0x20 + 16 * k:0x24 + 16 * k].decode("latin1")
    for k, (_tag, c) in enumerate(doc["chunks"]):
        if c[:4] != b"EAD\0" or len(c) < 20:
            continue
        hdr, _one, _zero, count = struct.unpack_from(">4I", c, 4)
        nodes = [list(NODE.unpack_from(c, hdr + 0x44 * i)) for i in range(count)]
        if nodes and all(n[5] == AREA_TYPE for n in nodes):
            return doc, k, nodes
    return doc, None, []


def _empty_box_chunk(doc, cat):
    """A map with no fishing: its (empty) fishing chunk, at the place the others use."""
    k = 9 if cat == 0 else 2
    ch = doc["chunks"]
    if k < len(ch) and ch[k][1][:4] == b"EAD\0" and len(ch[k][1]) == 20 and struct.unpack_from(">I", ch[k][1], 16)[0] == 0:
        return k
    return None


def apply_boxes(files, mods):
    """{relative path: new bytes} for the map info files the mods' boxes change."""
    from . import pbin
    by_name = {b["name"]: b for b in areas(files)}
    edits = {}      # rel -> {name: changes}
    added = {}      # rel -> [(mod, box)]
    for m in mods:
        sec = m.get("fishing") or {}
        for name, changes in (sec.get("boxes") or {}).items():
            if name not in by_name:
                raise FishingError(f"[{m['name']}] fishing box {name}: no such box (reference/fishing.json lists them)")
            for f in changes:
                if f not in BOX_EDITABLE:
                    raise FishingError(f"[{m['name']}] fishing box {name}: unknown field {f!r} "
                                       f"(editable: {', '.join(sorted(BOX_EDITABLE))})")
            b = by_name[name]
            edits.setdefault(_info_rel(b["category"], b["map"]), {}).setdefault(name, {}).update(changes)
        for i, box in enumerate(sec.get("new_boxes") or []):
            where = f"[{m['name']}] fishing new_boxes {i}"
            if ("map" in box) == ("mine" in box):
                raise FishingError(f"{where}: give \"map\" (outdoors) or \"mine\" (a mine map)")
            cat, n = (0, box["map"]) if "map" in box else (2, box["mine"])
            for f in ("row", "centre", "size"):
                if f not in box:
                    raise FishingError(f"{where}: needs \"{f}\"")
            added.setdefault(_info_rel(cat, n), []).append((where, cat, box))
    out = {}
    for rel in sorted(set(edits) | set(added)):
        path = Path(files, rel)
        if not path.is_file():
            raise FishingError(f"fishing boxes: no map file {rel}")
        doc, k, nodes = _read_info(path.read_bytes())
        cat = 0 if "/field/" in rel else 2
        for name, changes in edits.get(rel, {}).items():
            n = next(n for n in nodes if n[0].split(b"\0")[0].decode("latin1") == name)
            _set_node(n, changes, f"fishing box {name}")
        if added.get(rel):
            if k is None:
                k = _empty_box_chunk(doc, cat)
                if k is None:
                    raise FishingError(f"fishing boxes: {rel} has no place for fishing boxes")
            stem = (nodes[0][0].split(b"\0")[0].decode("latin1")[:-3] if nodes else
                    (f"FLD{int(Path(rel).stem[8:]):03d}fpl" if cat == 0 else f"DRM{int(Path(rel).stem[8:]):03d}fpl"))
            used = {n[0].split(b"\0")[0].decode("latin1") for n in nodes}
            for where, _cat, box in added[rel]:
                name = box.get("name")
                if name is None:
                    j = 0
                    while f"{stem}{j:03d}" in used:
                        j += 1
                    name = f"{stem}{j:03d}"
                if name in used or len(name.encode("latin1")) > 15:
                    raise FishingError(f"{where}: name {name!r} is taken or longer than 15 letters")
                used.add(name)
                n = [name.encode("latin1"), 2, 2, 0, 0, AREA_TYPE, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0]
                _set_node(n, {f: box[f] for f in BOX_EDITABLE if f in box}, where)
                nodes.append(n)
        c = bytearray(doc["chunks"][k][1][:20])
        struct.pack_into(">I", c, 16, len(nodes))
        for n in nodes:
            c += NODE.pack(*n)
        doc["chunks"][k][1] = bytes(c)
        out[rel] = pbin.build(doc)
    return out


def _set_node(n, changes, where):
    for f, v in changes.items():
        if f == "row":
            if not isinstance(v, int) or not 0 <= v < 64:
                raise FishingError(f"{where}: row must be a fishing area 0-63")
            n[4] = v
        elif f in ("centre", "size"):
            if not (isinstance(v, list) and len(v) == 3 and all(isinstance(x, (int, float)) for x in v)):
                raise FishingError(f"{where}: {f} must be [x, y, z]")
            i = 7 if f == "centre" else 10
            n[i:i + 3] = [float(x) for x in v]
        elif f == "yaw":
            if not isinstance(v, (int, float)):
                raise FishingError(f"{where}: yaw must be a number (radians)")
            n[13] = float(v)
