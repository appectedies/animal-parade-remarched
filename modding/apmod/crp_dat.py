"""param/crop/crp.dat — crops: what each seed grows into, when, and how fast. Shared by all languages.

Layout (all big-endian):
  0x00  u32 crop_count (136), u32 371, u32 370, u32 3
  0x10  crop rows, 24 bytes each: i32 type, i32 seed item, i32 harvest item x4 (Decent..Shining)
        type: 0 crop, 1 tree (4 rows per tree, one lists the fruit), 3 grass, 4-6 seed mixes, 7 flower
  ....  growth records, 52 bytes each, one per crop row:
        i32 season (0 spring, 1 summer, 2 fall, 3 winter, -1 none),
        i32 harvests (1 = once, -1 = regrows),
        5 x 6 bytes  days per growth stage, one row per growth speed (row totals = the
                     "Days: 5-7" range in the Crop List; which row applies isn't confirmed),
        u16 0, u32 stage count (5 crops, 3 flowers), u32 0, 4 bytes (01 01 00 00)
  ....  n x 28 bytes, not decoded (kept as-is)
  ....  model table, 52 bytes per crop row: i32 model group x6, i32 model number x6, i32 flag.
        One (group, number) pair per growth stage, stage 0 being the planted seed (group 0, model 0
        "CRP000_SEED"); -1 = none. They name a model in the crop model archives cg/3d/crp/<season>.cmp
        (spring, summer, automn, winter, plus all.cmp), whose DAT chunk lists each embedded model's ID
        as u16 group, u16 number (crops are group 0, e.g. turnip = 0/37-41 "CRP037_KABU"...; trees 1;
        rocks and ore veins 2). Rows without seeds can still have models: 54 is the withered crop,
        124-135 field objects. The flag is 0 for tall crops (corn, cocoa, tomato), 1 for low ones,
        2 for the withered crop; meaning unconfirmed.
  ....  3224 more bytes, not decoded (kept as-is)

A seed item's `link` field is its crop row. Checked against all 50 Crop List and Flower List
pages in the bookshelf: season, day range and regrow match for every one.
"""

import struct

from .binutil import b64, unb64

ROW, REC = 24, 52
SEASONS = {"spring": 0, "summer": 1, "fall": 2, "winter": 3, "none": -1}
SEASON_NAMES = {v: k for k, v in SEASONS.items()}
TYPES = {0: "crop", 1: "tree", 3: "grass", 4: "seed_mix_spring", 5: "seed_mix_summer",
         6: "seed_mix_fall", 7: "flower"}
TYPE_CODES = {v: k for k, v in TYPES.items()}


def parse(buf):
    n, h1, h2, h3 = struct.unpack_from(">4I", buf, 0)
    rec_off = 0x10 + n * ROW
    end = rec_off + n * REC
    crops = []
    for i in range(n):
        typ, seed, *harvest = struct.unpack_from(">6i", buf, 0x10 + i * ROW)
        o = rec_off + i * REC
        season, harvests = struct.unpack_from(">2i", buf, o)
        grid = buf[o + 8:o + 38]
        pad, stages, zero, tail = struct.unpack_from(">HII4s", buf, o + 38)
        crop = {
            "row": i,
            "type": TYPES.get(typ, typ),
            "seed": seed,
            "harvest": harvest,
            "season": SEASON_NAMES.get(season, season),
            "regrows": harvests == -1,
            "stage_count": stages,
            "stage_days": [list(grid[r * 6:r * 6 + 6]) for r in range(5)],
        }
        if harvests not in (1, -1):
            crop["_harvests"] = harvests
        if pad or zero or tail != b"\x01\x01\x00\x00":
            crop["_extra"] = [pad, zero, tail.hex()]
        crops.append(crop)
    mt = end + n * 28
    for i, crop in enumerate(crops):
        v = struct.unpack_from(">13i", buf, mt + i * 52)
        crop["model_groups"] = list(v[:6])
        crop["models"] = list(v[6:12])
        crop["model_flag"] = v[12]
    return {"format": "apmod/crp.dat", "header": [h1, h2, h3], "crops": crops,
            "_rest": b64(buf[end:mt]), "_tail": b64(buf[mt + n * 52:])}


def _code(table, value, what):
    if isinstance(value, int):
        return value
    try:
        return table[value]
    except KeyError:
        raise ValueError(f"unknown {what} {value!r}; use one of {', '.join(table)}")


def build(doc):
    crops = doc["crops"]
    out = bytearray(struct.pack(">4I", len(crops), *doc["header"]))
    for i, c in enumerate(crops):
        if c["row"] != i:
            raise ValueError(f"crops must stay in row order; entry {i} has row {c['row']}")
        if len(c["harvest"]) != 4:
            raise ValueError(f"crop {i}: harvest needs 4 items (Decent, Good, Perfect, Shining)")
        out += struct.pack(">6i", _code(TYPE_CODES, c["type"], "crop type"), c["seed"], *c["harvest"])
    for c in crops:
        grid = c["stage_days"]
        if len(grid) != 5 or any(len(r) != 6 or not all(0 <= x <= 255 for x in r) for r in grid):
            raise ValueError(f"crop {c['row']}: stage_days needs 5 rows of 6 numbers (0-255)")
        pad, zero, tail = c.get("_extra", [0, 0, "01010000"])
        out += struct.pack(">2i", _code(SEASONS, c["season"], "season"),
                           c.get("_harvests", -1 if c["regrows"] else 1))
        out += bytes(x for r in grid for x in r)
        out += struct.pack(">HII4s", pad, c["stage_count"], zero, bytes.fromhex(tail))
    out += unb64(doc["_rest"])
    for c in crops:
        if len(c["models"]) != 6 or len(c["model_groups"]) != 6:
            raise ValueError(f"crop {c['row']}: models and model_groups need 6 entries, one per growth stage "
                             "starting with the planted seed (use -1 for unused stages)")
        out += struct.pack(">13i", *c["model_groups"], *c["models"], c["model_flag"])
    out += unb64(doc["_tail"])
    return bytes(out)
