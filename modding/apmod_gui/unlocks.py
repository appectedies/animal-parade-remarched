"""When a shop starts to sell something. A stock entry's 12 "conditions" are four (item, count) pairs
(materials you hand over, as at the blacksmith's) and four story flags: with flags, it is sold once any
of them is set. The shops' levels are such flags; the game sets them at the end of a day, when the
conditions in event/evtFlgDayEnd.epc hold. No Qt, no game data: the amounts are read from the disc."""

from apmod import evtp

MATERIALS, FLAGS = 8, 4             # conditions[:8] and conditions[8:12]
NO_FLAGS = (-1,) * FLAGS
START = "From the start"

# flag: the shop's level it stands for, as players' guides count them (the carpenter's furniture
# starts at 1 and has nothing at 2)
LEVELS = {f: 2 + k for first in (66, 69, 72, 75, 78, 81, 84, 86, 90, 99, 125) for k, f in
          enumerate(range(first, first + {84: 2, 90: 2, 99: 2, 125: 2}.get(first, 3)))}
LEVELS.update({93: 2, 94: 2, 96: 2})
# world variables: G shipped so far, by kind
SHIPPED = {111: "crops", 113: "mine items", 114: "animal products", 115: "\"other\" items", 116: "anything"}
BUILDINGS = {85: "House", 86: "Barn", 87: "Coop"}      # world variable: its level - 1
# story flags the levels wait for
STORY = {1515: "the Red Bell rung", 1516: "Phoebe back", 1535: "Luke back", 1550: "Pascal met (after the Blue Bell)",
         1573: "the Purple Bell rung", 1576: "the Harvest King summoned", 4206: "Anissa back", 4207: "Luna back",
         4208: "Jin back (after the Blue Bell)", 4236: "the Green Bell rung", 4238: "the Red Bell rung",
         4239: "the Red Bell rung"}
SOME_EVENT = "a story event"


def read_rules(path):
    """{flag: [condition, ...]} of evtFlgDayEnd.epc ({} when it can't be read)."""
    try:
        return {e["event"]: e["conditions"] for e in evtp.parse(path.read_bytes())["events"]}
    except (OSError, ValueError, KeyError):
        return {}


def flags_of(entry):
    return tuple(f for f in entry["conditions"][MATERIALS:] if f != -1)


def with_flags(conditions, flags):
    return list(conditions[:MATERIALS]) + (list(flags) + list(NO_FLAGS))[:FLAGS]


def materials_of(entry):
    c = entry["conditions"]
    return [(c[k], c[k + 1]) for k in range(0, MATERIALS, 2) if c[k] != -1]


def _building(rules, flag):
    for kind, a, _b, op, _z, value in rules.get(flag, []):
        if kind == 1 and a in BUILDINGS and op == 0:
            return f"{BUILDINGS[a]} Lv. {value + 1}"
    return None


def short(flags, rules):
    """For a table's cell: "From the start", "Level 3", "Barn Lv. 2", "Story event"."""
    if not flags:
        return START
    out = []
    for f in flags:
        name = f"Level {LEVELS[f]}" if f in LEVELS else _building(rules, f) or "Story event"
        if name not in out:
            out.append(name)
    return " or ".join(out)


def needs(flag, rules):
    """What sets a flag, in words ("" when there's nothing to say)."""
    out = []
    for kind, a, _b, op, _z, value in rules.get(flag, []):
        if kind == 1 and a in SHIPPED and op == 4:
            out.append(f"{value:,} G of {SHIPPED[a]} shipped")
        elif kind == 0 and a in LEVELS:
            continue                                    # (the level before)
        elif kind == 0:
            out.append(STORY.get(a, SOME_EVENT))
        elif kind == 1 and a in BUILDINGS:
            continue                                    # (its name says it)
        else:
            out.append(SOME_EVENT)
    out = list(dict.fromkeys(out))
    return " and ".join([", ".join(out[:-1])] * (len(out) > 1) + out[-1:])


def full(flags, rules):
    """One line for a menu: "Level 2: 100,000 G of anything shipped and Luna back"."""
    parts = []
    for f in flags:
        why = needs(f, rules)
        parts.append(short((f,), rules) + (f": {why}" if why else ""))
    return " or ".join(parts) or START


def rank(flags):
    """Sorts by level: from the start, then the levels, then the rest."""
    if not flags:
        return (0, 0)
    first = min(flags, key=lambda f: (f not in LEVELS, LEVELS.get(f, 0), f))
    return (1, LEVELS[first]) if first in LEVELS else (2, first)


def choices(stock):
    """The unlocks a shop's entries use, in order, always with "from the start"."""
    return sorted({flags_of(e) for e in stock} | {()}, key=lambda f: (rank(f), len(f), f))
