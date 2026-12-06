"""event/prm_{main,sub,love}.epc and evtFlg*.epc — compiled event preconditions (EVTP files).

  0x00  "EVTP", u32 0x01000001, u32 count, u32 table offset (0x14), u32 data base
  0x14  count x (u32 event number, u32 offset from base, u32 length)
  each block: "EVCD", u32 0x01000001, u32 condition count, u32 0, u32 0x14, then 24-byte conditions
              (6 x s32; e.g. [0, 0x5C1, -1, 0, 0, 0] = a story flag)
After an event's trigger matches, the game also requires these (main.dol 0x8012E384 -> 0x80130DA8).
An event with no conditions (like 259) is allowed whenever its trigger matches; an event with no block
at all never plays. All of a block's conditions must hold.

A condition is [type, a, b, op, 0, value] (0x80130B68); op: 0 ==, 1 !=, 2 >, 3 <, 4 >=, 5 <=.
  type 0   story flag a (a byte, save offset 280 + a; flags 0-4735)            (0x80130414)
  type 1-9 a variable from one of param/init/val*DataBase.dat (type, min, max per variable):
           1 world variable a (WORLD below; b = -1), 2 character b's variable a (People; variable 1 =
           affection: Renee's heart events need 200, 400, ... 1600; b = -2 means the event's own
           characters), 7 ... (Partner, child and pet variables; not mapped yet)       (0x801304F0)
  type 10  item a: b = 0 held in your hands (count 1 or 0; e.g. holding the Blue Feather to propose),
           1 count in the rucksack, 2 held or in the rucksack; a = -3..-14 are item categories
           (0x801309C0)
`condition()` turns the readable forms mods use into this.
"""
import struct

OPS = {"==": 0, "!=": 1, ">": 2, "<": 3, ">=": 4, "<=": 5}
# world variables (param/init/valWorldDataBase.dat), from the day-advance code at 0x8010B9E8
WORLD = {"year": 0, "season": 1, "day": 2, "hour": 3, "minute": 4, "weather": 6, "wind": 7, "weather_type": 9,
         "weekday": 13, "money": 40}
# today's weather (world variable 6), set each morning from the save's forecast table (0x8012C290 ->
# 0x80106EF4), grouped by the code into weather_type (world variable 9): 0-2 fine, 3-5 rain, 6-7 snow.
# Confirmed in-game (2026-10-17): 1 on ordinary sunny days, 2 cloudy, 3 rain, 4 thunderstorm; 0 (the TV's
# "not a cloud in the sky"), 5 typhoon, 6-7 snow follow the forecast lines but weren't seen yet
WEATHER = {"clear": 0, "sunny": 1, "cloudy": 2, "rain": 3, "thunderstorm": 4, "typhoon": 5, "snow": 6,
           "heavy_snow": 7}
WEATHER_TYPES = {"fine": 0, "rain": 1, "snow": 2}
# wind strength (world variable 7, the other half of the day's forecast entry; the HUD windmill's speed).
# Confirmed in-game (2026-10-17): 0 calm (sunny festival day), 2 medium (rain), 3 strong (thunderstorm);
# 1 assumed light. The variable allows up to 15, but only these were seen
WIND = {"calm": 0, "light": 1, "medium": 2, "strong": 3}
SEASONS = {"spring": 0, "summer": 1, "autumn": 2, "fall": 2, "winter": 3}
WHERE = {"held": 0, "rucksack": 1, "either": 2}   # 0x8012F97C / 0x8012FA7C


def condition(spec):
    """A condition from a raw list or a readable dict:
        {"flag": 1000, "is": 1}                       story flag 1000 == 1
        {"world": "season", "is": "spring"}           or 0 (0 spring, 1 summer, 2 autumn, 3 winter)
        {"world": "weather_type", "is": "rain"}       "fine", "rain" (rain, storms) or "snow"
        {"world": "weather", "is": "cloudy"}          clear, sunny, cloudy, rain, thunderstorm, typhoon,
                                                      snow, heavy_snow (or 0-7)
        {"world": "wind", ">=": "medium"}             calm 0, light 1, medium 2, strong 3
        {"world": "hour", "<": 12}                    before noon ("year", "day", "weekday", "money", or a number)
        {"chara": 17, "var": 1, ">=": 400}            Hamilton's affection at least 400 (var defaults to 1)
        {"item": 125, "count": 1}                     at least 1 Radish Seeds in the rucksack
        {"item": 1269, "where": "held"}               holding the Blue Feather ("either": held or rucksack)
    Comparisons: "is" (==), "not" (!=), ">", "<", ">=", "<="."""
    if isinstance(spec, list):
        if len(spec) != 6:
            raise ValueError(f"condition {spec}: a raw condition has 6 numbers")
        return [int(x) for x in spec]
    spec = dict(spec)
    if "item" in spec:
        where = spec.get("where", "rucksack")
        if where not in WHERE:
            raise ValueError(f"condition {spec}: where is held, rucksack or either")
        return [10, int(spec["item"]), WHERE[where], 4, 0, int(spec.get("count", 1))]
    cmp = [(k, v) for k, v in spec.items() if k in OPS or k in ("is", "not")]
    if len(cmp) != 1:
        raise ValueError(f"condition {spec}: give exactly one comparison (is, not, >, <, >=, <=)")
    op, value = cmp[0]
    op = OPS.get({"is": "==", "not": "!="}.get(op, op))
    if "flag" in spec:
        return [0, int(spec["flag"]), -1, op, 0, int(value)]
    if "world" in spec:
        var = spec["world"]
        if isinstance(var, str):
            if var not in WORLD:
                raise ValueError(f"condition {spec}: world variables are {', '.join(WORLD)} (or a number)")
            var = WORLD[var]
        names = {1: SEASONS, 6: WEATHER, 7: WIND, 9: WEATHER_TYPES}.get(int(var), {})
        if isinstance(value, str):
            if value not in names:
                raise ValueError(f"condition {spec}: {value!r} is not one of {', '.join(names) or 'no names'}")
            value = names[value]
        return [1, int(var), -1, op, 0, int(value)]
    if "chara" in spec:
        return [2, int(spec.get("var", 1)), int(spec["chara"]), op, 0, int(value)]
    raise ValueError(f"condition {spec}: needs flag, world, chara or item")


def parse(buf):
    if buf[:4] != b"EVTP":
        raise ValueError("not an EVTP file")
    ver, n, tab, base = struct.unpack_from(">4I", buf, 4)
    events = []
    for k in range(n):
        num, off, length = struct.unpack_from(">3I", buf, tab + 12 * k)
        blk = buf[base + off:base + off + length]
        if blk[:4] != b"EVCD":
            raise ValueError(f"event {num}: not an EVCD block")
        _, count, zero, hs = struct.unpack_from(">4I", blk, 4)
        if hs + 24 * count != length:
            raise ValueError(f"event {num}: unexpected block size")
        conds = [list(struct.unpack_from(">6i", blk, hs + 24 * i)) for i in range(count)]
        events.append({"event": num, "conditions": conds, "_zero": zero})
    return {"format": "apmod/evtp", "_ver": ver, "events": events}


def build(doc):
    blocks = []
    for e in doc["events"]:
        blk = b"EVCD" + struct.pack(">4I", 0x01000001, len(e["conditions"]), e.get("_zero", 0), 0x14)
        blk += b"".join(struct.pack(">6i", *c) for c in e["conditions"])
        blocks.append(blk)
    tab = 0x14
    base = tab + 12 * len(blocks)
    out = bytearray(b"EVTP" + struct.pack(">4I", doc["_ver"], len(blocks), tab, base))
    off = 0
    for e, blk in zip(doc["events"], blocks):
        out += struct.pack(">3I", e["event"], off, len(blk))
        off += len(blk)
    return bytes(out + b"".join(blocks))
