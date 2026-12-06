"""param/sche/ — villager schedules.

SchA0000-0182.sca, one per character (the character list order of param/chara/ChDL_Ppl.cd1, not the
talk numbers; see TALK_TO_FILE) plus alternative schedules the game swaps in later (married etc.):
  "SCA ", u32 day types (17), then per day type: u32 steps, then steps of 40 bytes:
    s32 hour, s32 map category, s32 map id, char[16] target point, s32 x 3 (behaviour at the point:
    usually 0, 1, 2; 11, 11, 11 at home; -1 x 3)
  A villager walks to the step's point when its hour comes and stays until the next step.
ScheCnd.scd picks today's day type (183 x 17 rows of s32 x 4: ?, weekday rule, weather rule, festival):
  day types 0-3 by weekday and weather, 4-16 = festivals 1-13 (evt_db.FESTIVALS order):
    weekday rule 1-7 = Monday-Sunday: on that weekday (the villager's day off), 7 + d: not on that
    weekday; weather rule 17 fine, 18 rain. Days off by area: Harmonica Town Sunday (7, 130 files),
    Flute Fields Wednesday (3, 13 files), Garmon Mine district Thursday (4, 27 files). A season's 1st,
    8th, 15th and 22nd are Sundays. (Confirmed in-game with Hamilton; areas from the player, 2026-10-17.)
conditional.dat ("SHTB", u32 count, u32 4, then per villager: u32 talk number, 4 x (u16 file, u16 0,
u16 flag, u16 0)) swaps whole schedule files when story flags are set: e.g. Hamilton (17) uses SchA0020
until flag 1486 (main event 14 seen), then SchA0141 for the rest of the game. See alternatives().
Target points are defined per map in param/field/info/fld_info{4N}.pBin (field map N) and
param/ins/info/ins_infoNNN.pBin: the PPL chunk lists routes (Path waypoints ending in a TG_ point).
"""
import struct

DAY_TYPES = ["normal", "normal_rain", "day_off", "day_off_rain",
             "flower", "animal", "summer", "firefly", "moon", "harvest", "harmony_day", "starry_night",
             "new_years", "circus_spring", "circus_summer", "circus_autumn", "circus_winter"]


def talk_to_file(n):
    """Talk-file number (NPC_17Hrbl = 17) -> schedule file number (SchA0020)."""
    special = {16: 15, 52: 17, 59: 19, 60: 16, 61: 18}
    if n in special:
        return special[n]
    if 1 <= n <= 15:
        return n - 1
    if 17 <= n <= 40:
        return n + 3
    if 43 <= n <= 51:
        return n + 1
    if 53 <= n <= 58:
        return n
    raise ValueError(f"no schedule for villager {n}")


def parse(buf):
    if buf[:4] != b"SCA ":
        raise ValueError("not a schedule (.sca) file")
    (count,) = struct.unpack_from(">I", buf, 4)
    o, days = 8, []
    for _ in range(count):
        (n,) = struct.unpack_from(">I", buf, o)
        o += 4
        steps = []
        for _ in range(n):
            hour, ctg, mid = struct.unpack_from(">3i", buf, o)
            point = buf[o + 12:o + 28].split(b"\0")[0].decode("ascii")
            steps.append({"hour": hour, "map": [ctg, mid], "point": point,
                          "behaviour": list(struct.unpack_from(">3i", buf, o + 28))})
            o += 40
        days.append(steps)
    if o != len(buf):
        raise ValueError("unexpected schedule file size")
    return {"format": "apmod/schedule", "days": days}


def build(doc):
    out = bytearray(b"SCA " + struct.pack(">I", len(doc["days"])))
    for steps in doc["days"]:
        out += struct.pack(">I", len(steps))
        for s in steps:
            name = s["point"].encode("ascii")
            if len(name) > 15:
                raise ValueError(f"point name {s['point']!r} is longer than 15 characters")
            out += struct.pack(">3i", s["hour"], *s["map"]) + name.ljust(16, b"\0")
            out += struct.pack(">3i", *s.get("behaviour", [0, 1, 2]))
    return bytes(out)


def points(ppl):
    """Routes in a map info file's PPL chunk: [[(name, (x, y, z)), ...], ...]; the last is the target."""
    (n,) = struct.unpack_from(">I", ppl, 12)
    base, routes = 16 + 12 * n, []
    for g in range(n):
        _, off, cnt = struct.unpack_from(">3I", ppl, 16 + 12 * g)
        routes.append([(ppl[base + off + 28 * k:base + off + 28 * k + 16].split(b"\0")[0].decode("ascii", "replace"),
                        struct.unpack_from(">3f", ppl, base + off + 28 * k + 16)) for k in range(cnt)])
    return routes


def field_routes(info):
    """A fld_info pBin -> ({door point: building id}, {point: points a route links it to}).

    The first chunk (EAD) lists the map's warps: u32 0x14, 1, 0, count, then 68-byte records (name[16],
    u32 kind, 0, destination, u32, float x, y, z, ...). RMJMP_* (and INS_* for the mine) are doors into
    buildings. A route's JP_ point stands at its door; JP_ names don't always match (JP_SCHOOL is
    RMJMP_SCHL), so each JP_ point is paired with the door record within 3 units of it. Routes are stored
    in either direction (door -> spot or spot -> door) and are used both ways."""
    from . import pbin
    chunks = pbin.parse(info)["chunks"]
    ead = chunks[0][1]
    (n,) = struct.unpack_from(">I", ead, 0x10)
    recs = []
    for k in range(n):
        o = 0x14 + 68 * k
        name = ead[o:o + 16].split(b"\0")[0].decode("ascii", "replace")
        if name.startswith(("RMJMP_", "INS_")):
            recs.append((struct.unpack_from(">I", ead, o + 24)[0], struct.unpack_from(">3f", ead, o + 32)))
    links, doors = {}, {}
    for tag, data in chunks:
        if not tag.startswith("PPL") or len(data) <= 16:
            continue
        for route in points(data):
            a, b = route[0][0], route[-1][0]
            links.setdefault(a, set()).add(b)
            links.setdefault(b, set()).add(a)
            for name, pos in (route[0], route[-1]):
                if name.startswith("JP_") and recs:
                    dist, dest = min((sum((p - q) ** 2 for p, q in zip(pos, rp)), d) for d, rp in recs)
                    if dist <= 9:
                        doors[name] = dest
            for name, _ in route:
                links.setdefault(name, set())
    return doors, links


def check(steps, field, festival=False):
    """Problems in one day's steps that make a villager silently not show up. field(n) returns
    field_routes() for field map n. The game's own schedules follow these rules (1442 of their 1444 outdoor
    steps; the two exceptions are a farm step and an unreachable one):
      - going outdoors: the previous step must be inside a building whose door a route links to the point;
      - moving outdoors on one field: a route must link the two points;
      - no step goes straight from one field to another, or onto the farm (field 0, family only).
    Festival days use points from the festival's own layout, so their names aren't checked; field -1 is
    "not on any map" (used for the bear cub)."""
    out = []
    for i, s in enumerate(steps):
        ctg, n = s["map"]
        if ctg != 0 or n < 0:
            continue
        where = f"{s['hour']}:00 {s['point']} (field {n})"
        if n == 0:
            out.append(f"{where}: only the player's family (spouse, children) shows up on the farm")
            continue
        doors, links = field(n)
        if s["point"] not in links:
            if not festival:
                out.append(f"{where}: field {n} has no point of that name")
            continue
        if i == 0:
            continue
        prev = steps[i - 1]
        if prev["map"][0] == 1:
            ok = [d for d, b in doors.items() if b == prev["map"][1]]
            if not any(d in links[s["point"]] for d in ok):
                via = sorted({b for d, b in doors.items() if d in links[s["point"]]})
                out.append(f"{where}: can't be reached from building {prev['map'][1]}; "
                           + (f"step into building {', '.join(map(str, via))} first, whose door leads there"
                              if via else "no door on this field leads there"))
        elif prev["map"] == s["map"]:
            if prev["point"] != s["point"] and prev["point"] not in links[s["point"]]:
                out.append(f"{where}: no route from {prev['point']}; go through a building in between")
        else:
            out.append(f"{where}: villagers can't walk from one field to another; go through a building")
    return out


def alternatives(buf):
    """conditional.dat -> {talk number: [(file, flag), ...]} (flag 0xFFFF = no condition)."""
    (count,) = struct.unpack_from(">I", buf, 4)
    out, o = {}, 12
    for _ in range(count):
        (who,) = struct.unpack_from(">I", buf, o)
        out[who] = [(struct.unpack_from(">H", buf, o + 4 + 8 * k)[0], struct.unpack_from(">H", buf, o + 8 + 8 * k)[0])
                    for k in range(4)]
        o += 36
    return out


# ---- for editors: map names, the spots on each map, and who uses which schedule file

CATEGORIES = {0: "Outdoors", 1: "Indoors", 2: "Dungeon"}
DAY_LABELS = {"normal": "Normal day", "normal_rain": "Normal day, rain", "day_off": "Day off",
              "day_off_rain": "Day off, rain", "flower": "Flower Festival", "animal": "Animal Festival",
              "summer": "Summer Festival", "firefly": "Firefly Festival", "moon": "Moon Festival",
              "harvest": "Harvest Festival", "harmony_day": "Harmony Day", "starry_night": "Starry Night",
              "new_years": "New Year's", "circus_spring": "Circus (spring)", "circus_summer": "Circus (summer)",
              "circus_autumn": "Circus (fall)", "circus_winter": "Circus (winter)"}
# behaviour values the game's own schedules use most (the three numbers of a step)
COMMON_BEHAVIOURS = [[0, 1, 2], [-1, -1, -1], [11, 11, 11], [0, 0, 0]]


def info_path(files, ctg, n):
    """The map info file holding a map's routes (None for an unknown category)."""
    from pathlib import Path
    files = Path(files)
    return {0: files / f"param/field/info/fld_info{4 * n:02d}.pBin",
            1: files / f"param/ins/info/ins_info{n:03d}.pBin",
            2: files / f"param/dungeon/info/drm_info{n:03d}.pBin"}.get(ctg)


def map_names(files, lang="param_la/eng/female"):
    """{(category, map): name}: outdoor fields (field.dat: 0x9C-byte records, the UTF-16 name at
    0x9C * (map + 1)), interiors (ins.pBin: count at 0x40, 0x78-byte records from 0x44, name first)
    and the dungeon maps (named by number)."""
    from pathlib import Path
    files, out = Path(files), {}
    try:
        b = (files / lang / "field/field.dat").read_bytes()
        for n in range(len(b) // 0x9C - 1):
            o = 0x9C * (n + 1)
            name = b[o:o + 0x40].decode("utf-16-be", "replace").split("\0")[0]
            if name.isascii() and name.isprintable() and name.strip() and name != "dummy Area":
                out[(0, n)] = name
    except OSError:
        pass
    try:
        b = (files / lang / "ins/ins.pBin").read_bytes()
        for n in range(struct.unpack_from(">I", b, 0x40)[0]):
            o = 0x44 + 0x78 * n
            name = b[o:o + 0x40].decode("utf-16-be", "replace").split("\0")[0]
            out[(1, n)] = name if name.isascii() and name.isprintable() else f"Interior {n}"
    except (OSError, struct.error):
        pass
    for p in sorted((files / "param/dungeon/info").glob("drm_info*.pBin")):
        out[(2, int(p.stem[8:]))] = f"Dungeon map {int(p.stem[8:])}"
    return out


def route_points(info):
    """Every point named in a map info file's routes."""
    from . import pbin
    out = set()
    for tag, data in pbin.parse(info)["chunks"]:
        if tag.startswith("PPL") and len(data) > 16:
            for route in points(data):
                out.update(name for name, _ in route)
    return out


def game_spots(files):
    """{(category, map): {point: steps using it}} over the game's own schedules (indoor spots mostly
    aren't in any route list: the game just places the villager)."""
    from pathlib import Path
    out = {}
    for p in sorted((Path(files) / "param/sche").glob("SchA*.sca")):
        for steps in parse(p.read_bytes())["days"]:
            for s in steps:
                d = out.setdefault(tuple(s["map"]), {})
                d[s["point"]] = d.get(s["point"], 0) + 1
    return out


def schedule_users(files, villagers=range(1, 62)):
    """{file number: [(talk number, flag or None)]}: who uses each schedule file, from the start (None)
    or once a story flag is set (conditional.dat)."""
    from pathlib import Path
    out = {}
    for v in villagers:
        try:
            out.setdefault(talk_to_file(v), []).append((v, None))
        except ValueError:
            pass
    alts = alternatives((Path(files) / "param/sche/conditional.dat").read_bytes())
    for v, rows in alts.items():
        for f, flag in rows:
            if flag != 0xFFFF and (v, None) not in out.get(f, []) and (v, flag) not in out.get(f, []):
                out.setdefault(f, []).append((v, flag))
    return out
