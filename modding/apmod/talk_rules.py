"""Your own talk rules: "talk_rules" in a mod.json make villagers say a talk line under the mod's own
conditions. The native port runs them (NWiiRecomp nWiiRuntime/src/core/talk_rules.cpp); Dolphin can't.

    "talk_rules": [
      {"who": 17, "line": 100, "chance": 50, "how_often": "day",
       "conditions": [{"world": "hour", ">=": 18}, {"world": "season", "is": ["spring", "summer"]},
                      {"talk": "hearts", ">=": 3}]}
    ]

- who: a talk number (17 = Hamilton, as in NPC_17Hrbl.tak), a list of them, or "any"
- line: the talk line (0-511) in that villager's talk file: its text is the file's message of that
  number ("messages", or the Dialogue tab; the free placeholder lines are good for new lines)
- slot: "main" (default) or "greeting"
- chance: 0-100 (default 100); how_often: "day" (default), "visit" (once per area visit), "any", or
  "once" (once ever, with "flag": "@name", a flag listed under the mod's "flags")
- conditions, all must hold:
    {"world": "hour", ">=": 18}   world variables by name (WORLD below) or number
    {"flag": 1500, "is": 1}       story flags (a "@name" from the mod's "flags" works too)
    {"chara": 17, "var": 1, ">=": 300}   a character variable ("talker" = who you're talking to)
    {"talk": "hearts", ">=": 3}   about the conversation: hearts, affection, spouse (1 when talking to
                                  your spouse), married (1 when you're married), held_item (-1 none)
  Comparisons: "is" (a value or a list: any of them), "not" (none of them), ">", "<", ">=", "<=". Seasons, weather,
  weather_type and weekday take names (NAMES below).

Rules are checked when the game picks the main line, after gifts and carried animals and before
festivals, story lines and everything else (README "When villagers say each line"); greeting rules
before the game's greetings. The first rule that passes (and wins its chance roll) is said."""

WORLD = {"year": 0, "season": 1, "day": 2, "hour": 3, "minute": 4, "weather": 6, "wind": 7, "weather_type": 9,
         "weekday": 13, "look": 32, "outfit": 34, "gender": 35, "money": 40, "map_category": 54, "map": 55,
         "spouse": 76, "engaged": 78, "partner": 190}
NAMES = {
    "season": {"spring": 0, "summer": 1, "autumn": 2, "fall": 2, "winter": 3},
    "weather": {"clear": 0, "sunny": 1, "cloudy": 2, "rain": 3, "thunderstorm": 4, "typhoon": 5, "snow": 6,
                "heavy_snow": 7},
    "weather_type": {"fine": 0, "rain": 1, "snow": 2},
    "weekday": {"sunday": 0, "monday": 1, "tuesday": 2, "wednesday": 3, "thursday": 4, "friday": 5,
                "saturday": 6},
}
TALK = {"hearts", "affection", "spouse", "married", "held_item"}
OPS = {"is", "not", ">", "<", ">=", "<="}
HOW_OFTEN = ("day", "visit", "any", "once")


def _value_ok(v, names):
    if isinstance(v, bool):
        return False
    if isinstance(v, int):
        return True
    if isinstance(v, str):
        return v.startswith("@") or (names is not None and v.lower() in names)
    return False


def check_condition(c):
    """A problem with one condition, or None."""
    if not isinstance(c, dict):
        return "a condition must be an object"
    names = None
    if "world" in c:
        w = c["world"]
        if not (isinstance(w, int) or w in WORLD):
            return f"no world variable {w!r} (names: {', '.join(WORLD)})"
        names = NAMES.get(w)
    elif "flag" in c:
        if not _value_ok(c["flag"], None):
            return "\"flag\" must be a number or \"@name\""
    elif "chara" in c:
        if not (isinstance(c["chara"], int) or c["chara"] == "talker"):
            return "\"chara\" must be a character number or \"talker\""
    elif "talk" in c:
        if c["talk"] not in TALK:
            return f"no talk value {c['talk']!r} (use {', '.join(sorted(TALK))})"
    else:
        return "use \"world\", \"flag\", \"chara\" or \"talk\""
    ops = [k for k in c if k in OPS]
    if not ops:
        return "no comparison (is, not, >, <, >=, <=)"
    for op in ops:
        vals = c[op] if op in ("is", "not") and isinstance(c[op], list) else [c[op]]
        for v in vals:
            if not _value_ok(v, names):
                return f"{op} {v!r}: not a number" + (f" or one of {', '.join(names)}" if names else "")
    return None


def check(rules, mod_flags=()):
    """Problems with a mod's talk_rules, as readable strings."""
    out = []
    if not isinstance(rules, list):
        return ["talk_rules must be a list"]
    for i, r in enumerate(rules, 1):
        where = f"talk rule {i}"
        if not isinstance(r, dict):
            out.append(f"{where}: must be an object")
            continue
        line = r.get("line")
        if not isinstance(line, int) or not 0 <= line <= 511:
            out.append(f"{where}: \"line\" must be 0-511")
        who = r.get("who", "any")
        if not (who == "any" or isinstance(who, int)
                or (isinstance(who, list) and who and all(isinstance(w, int) for w in who))):
            out.append(f"{where}: \"who\" must be a talk number, a list of them or \"any\"")
        if r.get("slot", "main") not in ("main", "greeting"):
            out.append(f"{where}: \"slot\" must be \"main\" or \"greeting\"")
        ch = r.get("chance", 100)
        if not isinstance(ch, int) or not 0 <= ch <= 100:
            out.append(f"{where}: \"chance\" must be 0-100")
        how = r.get("how_often", "day")
        if how not in HOW_OFTEN:
            out.append(f"{where}: \"how_often\" must be one of {', '.join(HOW_OFTEN)}")
        if how == "once":
            flag = r.get("flag")
            if not (isinstance(flag, int) or (isinstance(flag, str) and flag.startswith("@"))):
                out.append(f"{where}: \"once\" needs \"flag\": a flag number or \"@name\"")
            elif isinstance(flag, str) and flag[1:] not in mod_flags:
                out.append(f"{where}: list {flag[1:]!r} under the mod's \"flags\"")
        for k, c in enumerate(r.get("conditions", []), 1):
            p = check_condition(c)
            if p:
                out.append(f"{where}, condition {k}: {p}")
    return out


def describe(rule):
    """A rule in a few words, for lists."""
    who = rule.get("who", "any")
    bits = [("greeting" if rule.get("slot") == "greeting" else "main line"),
            f"{rule.get('chance', 100)}%",
            {"day": "once a day", "visit": "once per area visit", "any": "any time",
             "once": "once ever"}.get(rule.get("how_often", "day"), "?")]
    for c in rule.get("conditions", []):
        f = c.get("flag")
        if isinstance(f, int) and 1472 <= f < 2472 and (c.get("not") == 0 or c.get("is") == 0) and len(c) == 2:
            bits.append(f"{'from' if c.get('not') == 0 else 'before'} main event {f - 1472}")
            continue
        src = c.get("world") or c.get("talk") or (f"flag {c['flag']}" if "flag" in c else
                                                    f"character {c.get('chara')} var {c.get('var', 1)}")
        for op in OPS & set(c):
            v = c[op]
            bits.append(f"{src} {op} {', '.join(map(str, v)) if isinstance(v, list) else v}")
    return ("everyone" if who == "any" else f"villager {who}") + ": " + "; ".join(bits)
