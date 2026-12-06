"""Seed mixes: which crops a seed mix grows, and how likely each is. "seed_mixes" in a mod.json; the
native port runs them (NWiiRecomp nWiiRuntime/src/core/seed_mixes.cpp); Dolphin can't.

    "seed_mixes": {
      "114": {"crops": {"76": 3, "125": 0}},        Spring Seed Mix: turnips 3x as likely, no radishes
      "126": {"season": "winter"}                   a new mix (item 126, a spare seed slot): winter crops
    }

- keys: the mix's seed item (114 Spring, 115 Summer, 116 Fall Seed Mix, or a new seed item; a new one
  must be a seed the game lets you plant: 70-143, see README "Crops")
- season: spring, summer, fall or winter: every crop of that season, each as likely, as the game does
  (crop-type rows among the first 136). The game's three mixes keep their own season when it's left out.
- crops: {seed item: weight}: how likely that crop is next to the others (each season crop counts 1;
  0 = never). A crop outside the season is added.
- only: true = just the crops listed, no season crops.
- log: true = a line in the game's log for every tile planted.

How the game does it (main.dol 0x8023EE18): planting a mix seed picks, with equal odds, any crop-type row
among the first 136 rows whose season matches (row types 4/5/6 = spring/summer/fall mixes; there is no
winter one). A new crop in a free row therefore joins its season's mix with no rules at all."""

GAME_MIXES = {114: "spring", 115: "summer", 116: "fall"}
SEASONS = ("spring", "summer", "fall", "winter")
GAME_ROWS = 136


def _int(v):
    try:
        return int(v)
    except (TypeError, ValueError):
        return None


def seed_rows(crops):
    """{seed item: crop row} for crop and flower rows (a parsed crp.dat's "crops")."""
    out = {}
    for c in crops:
        if c["type"] in ("crop", "flower") and c["seed"] not in out:
            out[c["seed"]] = c["row"]
    return out


def members(rule, item, crops):
    """[(crop row, weight)] a mix picks from, as the port works it out (weight 0 left out)."""
    season = rule.get("season", GAME_MIXES.get(item))
    weights, order = {}, []
    if not rule.get("only") and season in SEASONS:
        for c in crops:
            if c["row"] < GAME_ROWS and c["type"] == "crop" and c["season"] == season:
                weights[c["row"]] = 1
                order.append(c["row"])
    rows = seed_rows(crops)
    for seed, w in (rule.get("crops") or {}).items():
        r = rows.get(_int(seed))
        if r is None:
            continue
        if r not in weights:
            order.append(r)
        weights[r] = w
    return [(r, weights[r]) for r in order if weights[r] > 0]


def check(mixes, crops=None):
    """Problems with a mod's seed_mixes, as readable strings (crops: a parsed crp.dat's "crops", with
    the mods applied, to check the seeds)."""
    if not isinstance(mixes, dict):
        return ["seed_mixes must be an object keyed by the mix's seed item"]
    out = []
    rows = seed_rows(crops) if crops is not None else None
    for key, rule in mixes.items():
        item = _int(key)
        where = f"seed mix {key}"
        if item is None or not 0 <= item < 0xFFFF:
            out.append(f"{where}: the key must be a seed item number")
            continue
        if not isinstance(rule, dict):
            out.append(f"{where}: must be an object")
            continue
        before = len(out)
        unknown = set(rule) - {"season", "crops", "only", "log"}
        if unknown:
            out.append(f"{where}: unknown {', '.join(sorted(unknown))} (season, crops, only, log)")
        season = rule.get("season")
        if season is not None and season not in SEASONS + ("autumn",):
            out.append(f"{where}: season must be one of {', '.join(SEASONS)}")
        if not 70 <= item < 144:
            out.append(f"{where}: item {item} isn't a seed the game lets you plant (70-143)")
        crops_rule = rule.get("crops", {})
        if not isinstance(crops_rule, dict):
            out.append(f"{where}: crops must be {{seed item: weight}}")
            crops_rule = {}
        for seed, w in crops_rule.items():
            if _int(seed) is None:
                out.append(f"{where}: crop {seed!r} must be a seed item number")
            elif rows is not None and _int(seed) not in rows:
                out.append(f"{where}: no crop grows from seed {seed}")
            if isinstance(w, bool) or not isinstance(w, (int, float)) or w < 0:
                out.append(f"{where}: crop {seed}: the weight must be a number, 0 or more")
        if season is None and item not in GAME_MIXES and not crops_rule:
            out.append(f"{where}: give a season or crops (only the game's three mixes have a season already)")
        if rule.get("only") and not crops_rule:
            out.append(f"{where}: \"only\" needs crops")
        if crops is not None and len(out) == before and not members(rule, item, crops):
            out.append(f"{where}: no crop left to pick (every weight is 0)")
    return out
