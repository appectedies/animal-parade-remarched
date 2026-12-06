"""param/dungeon/DungeonTable_{A,B,C,D}.dat — mine floors. Shared by all languages.

  A = Watery Cave (50 floors), B = Garmon Upper Mines (45), C = Garmon Lower Mine (30), D = the Fugue
  Forest (confirmed in-game; 15 floors: two kinds of Hali tree, stones, Fugue Mushrooms, no ore). Records are
  stored 1F first, except B, which is stored top-down (record 0 = 45F). `floor` below is the in-game
  floor number; mods use these numbers too. Fixed, hand-made floors are all zero apart from the item
  lists; DungeonInfo.dat lists them per mine (A: 1, 10, 20, 50F; B: 1, 5, 30, 45F; C: 1, 10, 20, 30F).

  u32 floor_count, then 212 bytes per floor. Meanings come from the floor code in main.dol (USA):
  the object placer at 0x80118E98, the rock rolls at 0x80116E6C-0x801172F4, pitfall/water-jet
  landing at 0x8011733C/0x801174D0, and the per-visit roll at 0x80117658.
  0x00  u16 map_size: map generator size (8-14; confirmed in-game: 14 gives a larger floor)
  0x02  u16 visit_chance: % rolled for each floor when you enter the mine (what it decides: unknown)
  0x04  f32 darkness: how dark the floor is (0.04-0.10, darker deeper down; confirmed in-game: 0.5 leaves
        only a small circle of light around the player)
  0x0D  mole (1 = a mole appears; matches every listed mole floor in A and B, and C 7F)
  0x14  how many of each object the floor gets: pitfalls, water_jets, ore_rocks, crystal_rocks,
        unknown_18 (1-3 on every floor; no model), 3 unused
  0x1C  field objects: hali_trees_a, hali_trees_b (D only), stones, small_rocks, large_rocks, 3 unused
  0x24  pickups: common_mushrooms, mushrooms, toadstools, fugue_mushrooms, pearl, black_pearl, bananas
        (the last two bytes both place Bananas)
  0x2C  ordinary rocks:  u8 nothing, u8 trap, 16 x u8 weight   0x3E  16 x u16 item (0xFFFF = empty)
  0x5E  crystal rocks:   u8 nothing, u8 trap, 16 x u8 weight   0x80  16 x u16 item
        (0x70-0x7F and 0xA0-0xBF: 16 more crystal slots that nothing reads and no floor uses)
        nothing: % chance a broken rock gives nothing (0x80117004 ordinary: nothing unless
        rand(0..100) > it; 0x801170D4 crystal: nothing when rand(0..99) < it); otherwise the item
        is picked by weight. trap: % chance it's a trap (rand(0..100) <= it, so 0 still traps about
        1 time in 101). Older mods' "rock_rate"/"crystal_rate" are the same byte (once misread as
        the chance of an item).
  0xC0  travel_distance [short, long]: weights for how far a pitfall drops you or a water jet sends you
        back: 1-2 or 3-5 floors, skipping fixed floors (both read these; confirmed in-game)
  0xC2  unknown_c2: two weights that add up to 100; neither function reads them
  0xC4  16 x u8 trap_weights: which trap a trapped rock is (both rock kinds share them); all twelve
        used slots confirmed in-game, see TRAPS_BY_SLOT (slots 12-15 are never used by the game)
"""

import struct

FLOOR = 212
TOP_DOWN = {"B"}  # mines stored with their top floor first
U8 = {"mole": 0x0D,
      "pitfalls": 0x14, "water_jets": 0x15, "ore_rocks": 0x16, "crystal_rocks": 0x17, "unknown_18": 0x18,
      "hali_trees_a": 0x1C, "hali_trees_b": 0x1D, "stones": 0x1E, "small_rocks": 0x1F, "large_rocks": 0x20,
      "common_mushrooms": 0x24, "mushrooms": 0x25, "toadstools": 0x26, "fugue_mushrooms": 0x27,
      "pearl": 0x28, "black_pearl": 0x29, "bananas": 0x2A, "bananas_b": 0x2B}
U16 = {"map_size": 0x00, "visit_chance": 0x02}
PAIRS = {"travel_distance": 0xC0, "unknown_c2": 0xC2}
LISTS = {"rock": (0x2C, 0x3E, 16), "crystal": (0x5E, 0x80, 16)}
OLD_NAMES = {"rock_rate": "rock_nothing", "crystal_rate": "crystal_nothing"}  # (same byte)
TRAPS = 0xC4
TRAPS_BY_SLOT = ["orange darkness gas", "white speed-up gas", "white slow-down gas", "purple confusion gas",
                 "purple confusion gas", "blue power-up gas (no stamina loss)", "yellow sickness gas (sick)",
                 "yellow sleeping gas (tired)", "red poison gas (small stamina loss)",
                 "red poison gas (large stamina loss)", "green healing gas (spreads)",
                 "green healing gas (one tile, heals more)"]
EDITABLE = set(U8) | set(U16) | set(PAIRS) | {"darkness", "trap_weights"} | \
    {f"{l}_{k}" for l in LISTS for k in ("nothing", "trap", "weights", "items")} | set(OLD_NAMES)


def parse(buf, mine=None):
    (n,) = struct.unpack_from(">I", buf, 0)
    if 4 + n * FLOOR != len(buf):
        raise ValueError("unexpected mine table size")
    floors = []
    for f in range(n):
        o = 4 + f * FLOOR
        floor = {"floor": n - f if mine in TOP_DOWN else f + 1, "fixed": not any(buf[o:o + 0x2C]),
                 "_raw": buf[o:o + FLOOR].hex()}
        floor.update({k: struct.unpack_from(">H", buf, o + off)[0] for k, off in U16.items()})
        floor["darkness"] = round(struct.unpack_from(">f", buf, o + 4)[0], 6)
        floor.update({k: buf[o + off] for k, off in U8.items()})
        floor.update({k: list(buf[o + off:o + off + 2]) for k, off in PAIRS.items()})
        for name, (w_off, i_off, count) in LISTS.items():
            floor[f"{name}_nothing"] = buf[o + w_off]
            floor[f"{name}_trap"] = buf[o + w_off + 1]
            floor[f"{name}_weights"] = list(buf[o + w_off + 2:o + w_off + 2 + count])
            floor[f"{name}_items"] = list(struct.unpack_from(f">{count}H", buf, o + i_off))
        floor["trap_weights"] = list(buf[o + TRAPS:o + TRAPS + 16])
        floors.append(floor)
    return {"format": "apmod/DungeonTable", "mine": mine, "floors": floors}


def _byte(floor, k, v, hi=255):
    if isinstance(v, bool):
        v = int(v)
    if not isinstance(v, int) or not 0 <= v <= hi:
        raise ValueError(f"floor {floor['floor']}: {k} must be a number from 0 to {hi}")
    return v


def build(doc):
    out = bytearray(struct.pack(">I", len(doc["floors"])))
    for floor in doc["floors"]:
        rec = bytearray.fromhex(floor["_raw"])
        for k, off in U16.items():
            struct.pack_into(">H", rec, off, _byte(floor, k, floor[k], 0xFFFF))
        old = struct.unpack_from(">f", rec, 4)[0]
        if round(old, 6) != floor["darkness"]:
            struct.pack_into(">f", rec, 4, float(floor["darkness"]))
        for k, off in U8.items():
            rec[off] = _byte(floor, k, floor[k])
        for k, off in PAIRS.items():
            if len(floor[k]) != 2:
                raise ValueError(f"floor {floor['floor']}: {k} needs 2 weights")
            rec[off:off + 2] = bytes(_byte(floor, k, v) for v in floor[k])
        for name, (w_off, i_off, count) in LISTS.items():
            weights, items = list(floor[f"{name}_weights"]), list(floor[f"{name}_items"])
            # (lists of 32 from before: fine while the unread half is empty)
            if len(weights) == 32 and len(items) == 32 and not any(weights[count:]) \
                    and all(i == 0xFFFF for i in items[count:]):
                weights, items = weights[:count], items[:count]
            if len(weights) != count or len(items) != count:
                raise ValueError(f"floor {floor['floor']}: list {name} needs exactly {count} weights and {count} items")
            rec[w_off] = _byte(floor, f"{name}_nothing", floor[f"{name}_nothing"])
            rec[w_off + 1] = _byte(floor, f"{name}_trap", floor[f"{name}_trap"])
            rec[w_off + 2:w_off + 2 + count] = bytes(weights)
            struct.pack_into(f">{count}H", rec, i_off, *items)
        traps = list(floor["trap_weights"])
        if len(traps) == 12:
            traps += [0] * 4
        if len(traps) != 16:
            raise ValueError(f"floor {floor['floor']}: trap_weights needs 16 numbers")
        rec[TRAPS:TRAPS + 16] = bytes(_byte(floor, "trap_weights", v) for v in traps)
        out += rec
    return bytes(out)
