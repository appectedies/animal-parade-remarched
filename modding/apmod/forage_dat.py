"""param/etc/find_item.pBin — foraging: what each forage spot gives, by season. Shared by all languages.

A pBin archive with two tables (sizes are fixed; edits happen in place):
  FNUM  30 forage spots, 8 bytes each: u16 table, u16 a, u16 b, u16 0
        (a/b look like the min/max number of finds; unconfirmed)
  FITM  10 forage tables, 4 seasons x 6 slots of u32 item ids (-1 = empty). An item listed twice
        is twice as likely: e.g. table 8 is forest mushrooms, all Common Mushroom in spring.
"""

import struct

FNUM_OFF, FITM_OFF = 0x40, 0x140
SLOTS = 6
SEASONS = ("spring", "summer", "fall", "winter")


def parse(buf):
    if buf[:4] != b"pBin" or buf[FNUM_OFF:FNUM_OFF + 4] != b"FNUM" or buf[FITM_OFF:FITM_OFF + 4] != b"FITM":
        raise ValueError("not a find_item.pBin")
    (n_spots,) = struct.unpack_from(">I", buf, FNUM_OFF + 4)
    spots = []
    for k in range(n_spots):
        table, a, b, z = struct.unpack_from(">4H", buf, FNUM_OFF + 8 + 8 * k)
        spot = {"spot": k, "table": table, "min": a, "max": b}
        if z:
            spot["_extra"] = z
        spots.append(spot)
    (n_tables,) = struct.unpack_from(">I", buf, FITM_OFF + 4)
    tables = []
    for t in range(n_tables):
        ids = struct.unpack_from(f">{4 * SLOTS}i", buf, FITM_OFF + 8 + t * 4 * SLOTS * 4)
        tables.append({"table": t, **{s: [i for i in ids[n * SLOTS:(n + 1) * SLOTS] if i >= 0]
                                       for n, s in enumerate(SEASONS)}})
        # The game's lists are packed at the front of each season, which is how they're rebuilt.
        for n in range(4):
            row = ids[n * SLOTS:(n + 1) * SLOTS]
            if any(row[j] < 0 <= row[j + 1] for j in range(SLOTS - 1)):
                raise ValueError(f"forage table {t} has a gap in its {SEASONS[n]} list")
    return {"format": "apmod/find_item.pBin", "spots": spots, "tables": tables, "_raw": buf.hex()}


def build(doc):
    out = bytearray.fromhex(doc["_raw"])
    (n_spots,) = struct.unpack_from(">I", out, FNUM_OFF + 4)
    (n_tables,) = struct.unpack_from(">I", out, FITM_OFF + 4)
    if len(doc["spots"]) != n_spots or len(doc["tables"]) != n_tables:
        raise ValueError(f"foraging has exactly {n_spots} spots and {n_tables} tables")
    for k, s in enumerate(doc["spots"]):
        if not 0 <= s["table"] < n_tables:
            raise ValueError(f"forage spot {k} uses table {s['table']}, which doesn't exist")
        struct.pack_into(">4H", out, FNUM_OFF + 8 + 8 * k, s["table"], s["min"], s["max"], s.get("_extra", 0))
    for t, table in enumerate(doc["tables"]):
        for n, season in enumerate(SEASONS):
            items = table[season]
            if len(items) > SLOTS:
                raise ValueError(f"forage table {t} {season}: at most {SLOTS} entries")
            row = list(items) + [-1] * (SLOTS - len(items))
            struct.pack_into(f">{SLOTS}i", out, FITM_OFF + 8 + (t * 4 + n) * SLOTS * 4, *row)
    return bytes(out)
