"""param_la/<lang>/<gender>/prop/prp.dat - furniture. The game reads the localized copy (file 0x3B4F
through 0x800507F4; parsed by 0x8014F42C in bb_prop_parameter.cpp); the Japanese param/prop/prp.dat
has shorter text and no model table, and isn't read.

  u32 count (192), u32 model_count (192), u32 0x50, u32 1
  count x 100-byte records: name (32 UTF-16 characters, 64 bytes), then 9 s32:
      width, depth     its size on the room's grid (1x1 a stool, 2x3 a bed, 4x2 a table set)
      kind             what it does: 29 kitchen utensil, 36 bed / diary, 31 cabinet / dresser,
                       43 toolbox / shelf / fridge, 9 bookshelf, 32 TV, 7 phone, 14 frame / poster,
                       30 dyeing pot, 8 calendar, -1 none (seats, tables, stoves, trophies)
      subkind          which of its kind (the utensil, the TV's grade, the picture)
      capacity         how much it holds (shelves and fridges 5/10/15, the toolbox 30)
      unk5             -1, 0 or 3
      placement        its tab in the rearranging menu: 0 storage, 1 kitchen, 2 chairs, 3 electronics, 4 other;
                       -1 none
      flags            bit field (0x40 on most, 0x50 wall pieces, 0x60 utensils, 0x4F beds...)
      unk8             0
  count x u32: the order furniture lists show them in (a permutation of 0..count-1)
  count x 256 bytes: the description (128 UTF-16 characters)
  model_count x 16 bytes: model, variant, 0, 0. The model file is entry 0x273A + model of the
      game's file table (main.dol 0x80431340: cg/3d/prp/PRP*.pBin in order, 80 files; 0x8014F760);
      variant (0-4) is the style within that model (the small cabinet: 0 Normal, 1 Chic, 2 Cute).

Slots 175-191 are spare (named 予備 "spare", pointing at model 79): room for new furniture.
"""

import struct

NAME_LEN, DESC_LEN = 64, 256
REC = 100
FIELDS = ("width", "depth", "kind", "subkind", "capacity", "unk5", "placement", "flags", "unk8")
FIRST_SPARE = 175
MODEL_BASE = 0x273A   # file-table entry of model 0 (PRP000.pBin)


def _text(raw):
    return raw.decode("utf-16-be", "replace").split("\0")[0]


def _slot(text, size, what):
    b = text.encode("utf-16-be")
    if len(b) > size - 2:
        raise ValueError(f"{what} too long: {len(text)} characters (at most {size // 2 - 1})")
    return b + b"\0" * (size - len(b))


def parse(buf):
    count, model_count, h2, h3 = struct.unpack_from(">4I", buf, 0)
    rec0 = 16
    order0 = rec0 + count * REC
    desc0 = order0 + count * 4
    model0 = desc0 + count * DESC_LEN
    if len(buf) != model0 + model_count * 16:
        raise ValueError("not a localized prp.dat (size doesn't match its counts)")
    items = []
    for i in range(count):
        r = buf[rec0 + REC * i: rec0 + REC * (i + 1)]
        name_raw = r[:NAME_LEN]
        d_raw = buf[desc0 + DESC_LEN * i: desc0 + DESC_LEN * (i + 1)]
        e = {"index": i, "name": _text(name_raw), "description": _text(d_raw)}
        e.update(zip(FIELDS, struct.unpack_from(">9i", r, NAME_LEN)))
        if i < model_count:
            m = struct.unpack_from(">4i", buf, model0 + 16 * i)
            e["model"], e["variant"] = m[0], m[1]
            if m[2] or m[3]:
                e["_model_extra"] = [m[2], m[3]]
        # the text slots as stored (they can hold leftovers after the end), kept until edited
        e["_name_slot"], e["_description_slot"] = name_raw.hex(), d_raw.hex()
        items.append(e)
    order = list(struct.unpack_from(f">{count}I", buf, order0))
    return {"format": "apmod/prp.dat", "header": [h2, h3], "model_count": model_count, "furniture": items,
            "order": order}


def build(doc):
    items = doc["furniture"]
    count, model_count = len(items), doc["model_count"]
    out = bytearray(struct.pack(">4I", count, model_count, *doc["header"]))
    descs = bytearray()
    models = bytearray()
    for e in items:
        name = bytes.fromhex(e["_name_slot"]) if "_name_slot" in e else _slot(e["name"], NAME_LEN, f"furniture {e['index']} name")
        desc = (bytes.fromhex(e["_description_slot"]) if "_description_slot" in e
                else _slot(e["description"], DESC_LEN, f"furniture {e['index']} description"))
        out += name + struct.pack(">9i", *(e[f] for f in FIELDS))
        descs += desc
        if e["index"] < model_count:
            models += struct.pack(">4i", e["model"], e["variant"], *e.get("_model_extra", [0, 0]))
    out += struct.pack(f">{count}I", *doc["order"])
    return bytes(out + descs + models)
