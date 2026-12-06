"""param[_la/<lang>/<gender>]/menu/ecp_rgst.dat — what unlocks bookshelf entries.

When the player obtains an item, cooks a dish or meets an animal, the game looks it up here
to decide which bookshelf entry to unlock.

Layout (all big-endian):
  0x00  "ECP\\0", u16 item_rows (337), u16 animal_rows_a (24), u16 animal_rows_b (15), u16 recipe_rows (313)
  0x0C  item rows, 8 bytes each: u16 page, u16 item, u16 0, u16 book     (crop list, fish list...)
  ....  animal rows (a + b), same shape, with an animal id instead of an item
  ....  recipe rows, 4 bytes each: u16 recipe number, u16 dish item     (every quality tier listed)
  ....  leftover rows from an older table, ignored by the game; kept as-is

A dish that isn't in the recipe rows can still be cooked, but cooking it doesn't teach its recipe.
"""

import struct

from .binutil import b64, unb64


def parse(buf):
    magic, n_item, n_a, n_b, n_rec = struct.unpack_from(">4s4H", buf, 0)
    if magic != b"ECP\0":
        raise ValueError("not an ECP file")
    o = 12
    rows = lambda n: [list(struct.unpack_from(">4H", buf, o + 8 * k)) for k in range(n)]
    items = rows(n_item); o += 8 * n_item
    animals = rows(n_a + n_b); o += 8 * (n_a + n_b)
    recipes = [list(struct.unpack_from(">2H", buf, o + 4 * k)) for k in range(n_rec)]
    o += 4 * n_rec
    return {
        "format": "apmod/ecp_rgst.dat",
        "animal_rows_split": n_a,
        "item_rows": items,        # [page, item, 0, book]
        "animal_rows": animals,    # [page, animal, 0, book]
        "recipe_rows": recipes,    # [recipe number, dish item]
        "_original_recipe_rows": n_rec,
        "_original_item_rows": n_item + n_a + n_b,
        "_leftover": b64(buf[o:]),
    }


def build(doc):
    items, animals, recipes = doc["item_rows"], doc["animal_rows"], doc["recipe_rows"]
    n_a = doc["animal_rows_split"]
    out = bytearray(struct.pack(">4s4H", b"ECP\0", len(items), n_a, len(animals) - n_a, len(recipes)))
    for r in items + animals:
        out += struct.pack(">4H", *r)
    out += b"".join(struct.pack(">2H", *r) for r in recipes)
    # Added rows take the place of leftover rows, so the file keeps its size while there's room;
    # removed rows leave zeros, so the leftover data stays where it was.
    leftover = unb64(doc["_leftover"])
    grown = 4 * (len(recipes) - doc["_original_recipe_rows"]) + \
        8 * (len(items) + len(animals) - doc.get("_original_item_rows", len(items) + len(animals)))
    out += leftover[grown:] if grown >= 0 else b"\0" * -grown + leftover
    return bytes(out)
