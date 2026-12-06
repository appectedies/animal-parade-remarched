"""param[_la/<lang>/<gender>]/item/item.dat — the master item table.

Layout (all big-endian):
  0x00  u32 item_count (1500)          then three counts for the trailing tables
  0x10  item_count x 0x50 records      name (UTF-16, 0x40) + 0x10 bytes of fields
  ....  item_count x u32 model_ref     item whose model/icon is shown; normally itself,
                                        grilled fish share one of four (very likely, unconfirmed)
  ....  item_count x description slot  0x100 bytes in the Japanese file, 0xA0 (79 chars)
                                        in the localized files
  ....  item_count x 92 bytes          gift values (signed bytes; see GIFT_* below)
  ....  model_count x 8 model table    model_ref indexes it: u32 file (offset from the group's first
                                        file in main.dol's file table), u8 level (tool level; crops 0 for
                                        the lowest quality, else 1), s8 group, u8 sparkle (0-2 for the
                                        top three crop qualities), u8 0. Groups, with their first file:
                                        see MODEL_GROUPS. model_count is the header's second count.
  ....  18 x 24 bytes                  not decoded yet; kept byte-for-byte
The game reads models from the localized copies (main.dol 0x80156970 parses 80+4+160+92 bytes per
item, then the model table); the table is identical in every copy.
"""

import struct

from .binutil import read_text, write_text, check_slot, b64, unb64

RECORD = 0x50
NAME = 0x40
# The tables after the descriptions (148680 bytes in every unmodded copy): per-item bytes, the model
# table, and 18 x 24 bytes.
END_SIZE = 18 * 24
TAIL_A = 92        # per-item bytes before the model table: gift values
# Gift values (main.dol: getters 0x80157238 / 0x80157284 / 0x801572D0, talk-gift code 0x801D5B90).
# Bytes 0-60: villager 1-61 (talk-file numbers, e.g. 17 Hamilton); 61-64 and 65-88: two more groups
# (indexed 0-3 and 0-23, likely pets and animals), 89-91 unused. When you give a villager an item, its
# value is added to their affection (100 = one heart) and picks the reaction: 9-30 love, 5-8 like,
# 0-4 neutral, -1 to -3 dislike, -4 and below hate (each with a birthday version, which adds a bonus).
GIFT_VILLAGERS = 61
GIFT_TIERS = [(9, "love"), (5, "like"), (0, "neutral"), (-3, "dislike"), (-128, "hate")]


def gift_tier(value):
    return next(name for low, name in GIFT_TIERS if value >= low)


def gifts(doc, item):
    """{villager: value} for an item."""
    raw = unb64(doc["_item_bytes"])[TAIL_A * item:TAIL_A * item + GIFT_VILLAGERS]
    return {v + 1: struct.unpack("b", raw[v:v + 1])[0] for v in range(GIFT_VILLAGERS)}


def set_gifts(doc, item, values, source=None):
    """Set gift values ({villager: value}); with source, first copy all 92 bytes from that item."""
    raw = bytearray(unb64(doc["_item_bytes"]))
    if source is not None:
        raw[TAIL_A * item:TAIL_A * (item + 1)] = raw[TAIL_A * source:TAIL_A * (source + 1)]
    for villager, value in values.items():
        villager, value = int(villager), int(value)
        if not 1 <= villager <= GIFT_VILLAGERS:
            raise ValueError(f"item {item}: gifts: villagers are numbered 1-{GIFT_VILLAGERS} (talk files)")
        if not -128 <= value <= 127:
            raise ValueError(f"item {item}: gifts: values are -128 to 127 (the game uses -5 to 30)")
        raw[TAIL_A * item + villager - 1] = value & 0xFF
    doc["_item_bytes"] = b64(bytes(raw))
MODEL_FMT = ">IBbBB"
# Item model groups (s8 in the model table) -> folder, and the index of its first file in main.dol's
# file table (USA RBIEE9, set up at 0x80152308). An entry's file is that index + its u32.
MODEL_GROUPS = [("EQP", 9643), ("SED", 9970), ("GRW", 9910), ("NAE", 9949), ("BBY", 9414), ("DAI", 9436),
                ("MAD", 9931), ("FRM", 9788), ("FLW", 9711), ("FND", 9749), ("FSH", 9840), ("EAT", 9507),
                ("STN", 10011), ("DRS", 9482), ("DRL", 9459), ("ACC", 9376), ("EVT", 9683), ("SPC", 9971)]
DESC_SLOTS = (0xA0, 0x100)

# Field meanings worked out so far. Unknowns keep neutral names until confirmed.
FIELDS = [
    ("category", "H"),     # 17 dish, 16 fish, 22 ore/gem, 8 seed, 11 crop, 33 unused...
    ("stamina", "h"),      # stamina restored when eaten; negative drains (Spicy Pepper -40)
    ("ship_price", "H"),   # gold paid when shipped (confirmed in-game); tools: blacksmith charges 1.2x
    ("flags_a", "B"),
    ("flags_b", "B"),
    ("link", "h"),         # seeds: crop index they grow into; -1 = none
    ("unk_0c", "H"),
    ("earnings", "I"),     # earnings-screen row when shipped: 0 Farming, 1 Fishing, 2 Mining, 3 Animals, 4 Other
]
FIELD_FMT = ">" + "".join(f for _, f in FIELDS)


def parse(buf):
    count, c1, c2, c3 = struct.unpack_from(">4I", buf, 0)
    ref_off = 0x10 + count * RECORD
    desc_off = ref_off + count * 4
    tail_size = TAIL_A * count + 8 * c1 + END_SIZE
    desc_slot = (len(buf) - desc_off - tail_size) // count
    if desc_slot not in DESC_SLOTS or desc_off + count * desc_slot + tail_size != len(buf):
        raise ValueError("unexpected item.dat size; is this an Animal Parade item.dat?")
    tail_off = desc_off + count * desc_slot
    refs = struct.unpack_from(f">{count}I", buf, ref_off)

    items = []
    for i in range(count):
        o = 0x10 + i * RECORD
        d = desc_off + i * desc_slot
        item = {"id": i, "name": read_text(buf, o, NAME), "description": read_text(buf, d, desc_slot)}
        item.update(zip((n for n, _ in FIELDS), struct.unpack_from(FIELD_FMT, buf, o + NAME)))
        item["model_ref"] = refs[i]
        # Preserve slots that hold stray bytes after the text, so unchanged items rebuild exactly.
        if not check_slot(buf, o, NAME, item["name"]):
            item["_name_slot"] = b64(buf[o:o + NAME])
        if not check_slot(buf, d, desc_slot, item["description"]):
            item["_description_slot"] = b64(buf[d:d + desc_slot])
        items.append(item)

    return {
        "format": "apmod/item.dat",
        "description_slot_bytes": desc_slot,
        "table_counts": [c1, c2, c3],
        "items": items,
        "_item_bytes": b64(buf[tail_off:tail_off + TAIL_A * count]),
        "models": [list(struct.unpack_from(MODEL_FMT, buf, tail_off + TAIL_A * count + 8 * k)) for k in range(c1)],
        "_tail": b64(buf[tail_off + TAIL_A * count + 8 * c1:]),
    }


def _slot(item, key, size):
    raw = item.get(f"_{key}_slot")
    if raw is not None:
        raw = unb64(raw)
        if read_text(raw, 0, size) == item[key]:
            return raw
    return write_text(item[key], size, f"item {item['id']} {key}")


def build(doc):
    items = doc["items"]
    count = len(items)
    for i, item in enumerate(items):
        if item["id"] != i:
            raise ValueError(f"items must stay in id order; entry {i} has id {item['id']}")
    desc_slot = doc["description_slot_bytes"]

    counts = list(doc["table_counts"])
    counts[0] = len(doc["models"])
    out = bytearray(struct.pack(">4I", count, *counts))
    for item in items:
        out += _slot(item, "name", NAME)
        out += struct.pack(FIELD_FMT, *(item[n] for n, _ in FIELDS))
    out += struct.pack(f">{count}I", *(item["model_ref"] for item in items))
    for item in items:
        out += _slot(item, "description", desc_slot)
    out += unb64(doc["_item_bytes"])
    for m in doc["models"]:
        out += struct.pack(MODEL_FMT, *m)
    out += unb64(doc["_tail"])
    return bytes(out)
