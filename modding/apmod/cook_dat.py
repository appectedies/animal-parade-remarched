"""param[_la/<lang>/<gender>]/menu/cook.dat — cooking recipes.

Layout (all big-endian):
  0x00  "COOK", u16 utensil_count (8), u16 recipe_count (371), u16 slot_count (841),
        u16 group_count (620), u16 group_item_count (964), u16 0
  0x10  recipes, 16 bytes each: u16 dish item, u16 first slot, u16 slot count,
        u16 utensil (0xFFFF = unused recipe), u16 min_ingredients, u16 unk (always 1),
        u32 quality_value (minimum ingredient value for this quality tier)
  ....  groups, 4 bytes each: u16 first item, u16 item count   ("any fish", "any rice"...)
  ....  utensil_count x u16   dish you get when cooking fails, per utensil
  ....  slot_count x u16      group number for each ingredient slot
  ....  group_item_count x u16 item ids, the groups' members back to back

A recipe lists up to N ingredient slots; at least min_ingredients must be filled.
Slots and group members are stored back to back in order, so they're rebuilt from the lists.
Recipes without ingredients (the 57 unused slots) store 0 as their first slot.
"""

import struct

UNUSED = 0xFFFF
# Names from the dishes each makes; 5 (aging pot) and 6 (bonfire) named by a player.
UTENSILS = {"cutting_board": 0, "frying_pan": 1, "pot": 2, "oven": 3, "mixer": 4,
            "aging_pot": 5, "bonfire": 6, "ice_cream_maker": 7}
UTENSIL_NAMES = {v: k for k, v in UTENSILS.items()}


def utensil_code(value):
    if isinstance(value, int):
        return value
    if value == "unused":
        return UNUSED
    try:
        return UTENSILS[value]
    except KeyError:
        raise ValueError(f"unknown utensil {value!r}; use a number or one of {', '.join(UTENSILS)}")


def parse(buf):
    magic, n_ut, n_rec, n_slot, n_grp, n_item, pad = struct.unpack_from(">4s6H", buf, 0)
    if magic != b"COOK":
        raise ValueError("not a COOK file")
    o = 0x10
    recs = [struct.unpack_from(">6HI", buf, o + i * 16) for i in range(n_rec)]
    o += n_rec * 16
    grp = [struct.unpack_from(">HH", buf, o + i * 4) for i in range(n_grp)]
    o += n_grp * 4
    failed = list(struct.unpack_from(f">{n_ut}H", buf, o))
    o += n_ut * 2
    slots = struct.unpack_from(f">{n_slot}H", buf, o)
    o += n_slot * 2
    members = struct.unpack_from(f">{n_item}H", buf, o)
    o += n_item * 2
    if o != len(buf):
        raise ValueError("unexpected cook.dat size")

    # Check the back-to-back layout the builder relies on.
    nxt = 0
    for start, count in grp:
        if start != nxt:
            raise ValueError("cook.dat groups aren't stored back to back")
        nxt += count
    nxt = 0
    for r in recs:
        if r[2] == 0:  # recipes without ingredients (the unused ones) store 0 here
            continue
        if r[1] != nxt:
            raise ValueError("cook.dat ingredient slots aren't stored back to back")
        nxt += r[2]

    recipes = []
    for i, (dish, first, count, ut, need, unk, value) in enumerate(recs):
        recipes.append({
            "index": i,
            "dish": dish,
            "utensil": UTENSIL_NAMES.get(ut, "unused" if ut == UNUSED else ut),
            "min_ingredients": need,
            "quality_value": value,
            "ingredients": list(slots[first:first + count]),
            "unk": unk,
        })
    return {
        "format": "apmod/cook.dat",
        "header_pad": pad,
        "failed_dish_by_utensil": failed,
        "recipes": recipes,
        "groups": [list(members[s:s + c]) for s, c in grp],
    }


def build(doc):
    recipes, groups, failed = doc["recipes"], doc["groups"], doc["failed_dish_by_utensil"]
    for i, r in enumerate(recipes):
        if r["index"] != i:
            raise ValueError(f"recipes must stay in index order; entry {i} has index {r['index']}")
        for g in r["ingredients"]:
            if not 0 <= g < len(groups):
                raise ValueError(f"recipe {i} uses ingredient group {g}, which doesn't exist")
    n_slot = sum(len(r["ingredients"]) for r in recipes)
    n_item = sum(len(g) for g in groups)
    out = bytearray(struct.pack(">4s6H", b"COOK", len(failed), len(recipes), n_slot,
                                len(groups), n_item, doc.get("header_pad", 0)))
    first = 0
    for r in recipes:
        count = len(r["ingredients"])
        out += struct.pack(">6HI", r["dish"], first if count else 0, count, utensil_code(r["utensil"]),
                           r["min_ingredients"], r.get("unk", 1), r["quality_value"])
        first += count
    start = 0
    for g in groups:
        out += struct.pack(">HH", start, len(g))
        start += len(g)
    out += struct.pack(f">{len(failed)}H", *failed)
    for r in recipes:
        out += struct.pack(f">{len(r['ingredients'])}H", *r["ingredients"])
    for g in groups:
        out += struct.pack(f">{len(g)}H", *g)
    return bytes(out)
