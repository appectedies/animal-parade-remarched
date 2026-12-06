"""param[_la/<lang>/<gender>]/menu/item_judgment.dat — what ores and Wonderfuls turn into.

The jeweler identifies Wonderfuls into gemstones (or Glass), and ores turn into metal (or
Scrap Metal), by these odds.

  "JDG2", u32 count (12), then 20 bytes per input item:
  u16 input item, u16 result count (1-4), u16 result item x4, u16 percent chance x4
"""

import struct

MAX = 4


def parse(buf):
    magic, n = struct.unpack_from(">4sI", buf, 0)
    if magic != b"JDG2" or 8 + n * 20 != len(buf):
        raise ValueError("not an item_judgment.dat")
    rows = []
    for k in range(n):
        item, count, *rest = struct.unpack_from(">10H", buf, 8 + 20 * k)
        results, chances = rest[:MAX], rest[MAX:]
        rows.append({"item": item, "results": [[results[j], chances[j]] for j in range(count)]})
        if any(results[count:]) or any(chances[count:]):
            raise ValueError(f"item_judgment row {k} has data past its result count")
    return {"format": "apmod/item_judgment.dat", "rows": rows}


def build(doc):
    out = bytearray(struct.pack(">4sI", b"JDG2", len(doc["rows"])))
    for r in doc["rows"]:
        res = r["results"]
        if not 1 <= len(res) <= MAX:
            raise ValueError(f"item {r['item']}: 1-{MAX} results, each [item, percent]")
        items = [x[0] for x in res] + [0] * (MAX - len(res))
        chances = [x[1] for x in res] + [0] * (MAX - len(res))
        out += struct.pack(">10H", r["item"], len(res), *items, *chances)
    return bytes(out)
