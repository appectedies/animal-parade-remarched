"""Named events, flags and message ids for mods, so mods don't have to pick numbers (and can't collide).

In a mod.json:
    "events":   {"heart_2": {...}}                  a name instead of an event number
    "flags":    ["answer", "met_hamilton"]          story flags the mod uses
    "messages": {"sub5.mpc": {"greeting": "text"}}  a name instead of a message id (.mpc files only)
and "@name" anywhere else in the mod (a condition {"flag": "@answer"}, an event script's
msg(@greeting, ...) or set_flag(@answer, #1)) stands for the number the build picked.

Numbers are kept in mods/allocations.json, keyed by the mod's folder and the name, so a mod gets the
same numbers on every build (saves remember events and flags by number). Entries are never reused,
even after a mod is removed. Numbers come from:
  events    event-table entries with no script, trigger, conditions or message set (USA disc: 1373;
            sub events first, then love (the unused tail of each candidate's block of 128 first), then
            main; the category only decides which prm_*.epc holds the conditions, see EVENT_GROUPS)
  flags     319-1215, which the game never uses
  messages  28000 upward, above every id on the disc (each .mpc otherwise has its own ranges)
Numbers a mod uses directly (event keys, flags in conditions or scripts, message ids) are left out.
"""
import json
import re
import struct

from . import opal

FLAG_POOL = range(319, 1216)
MESSAGE_BASE = 28000
SYMBOL = re.compile(r"@([A-Za-z_]\w*)")
NAME = re.compile(r"[A-Za-z_]\w*$")


def _numeric(key):
    return isinstance(key, int) or (isinstance(key, str) and key.lstrip("-").isdigit())


def game_event_users(files):
    """Event numbers the game itself refers to (triggers, conditions, message/variable sets)."""
    from apmod import evt_db, evtp
    used = set()
    ev = files / "event"
    for g in ("main", "sub", "love"):
        used |= {evt_db.get(b, "evtNo") for b in evt_db.parse((ev / f"trig_{g}.db").read_bytes())["blocks"]}
        used |= {e["event"] for e in evtp.parse((ev / f"prm_{g}.epc").read_bytes())["events"]}
    for name in ("varSet_main", "varSet_sub", "varSet_loveM", "varSet_loveW"):
        used |= {int(n) for n in re.findall(r'evtNo\s+"?(\d+)', (ev / f"{name}.db").read_text("latin1"))}
    return used


def free_events(files, table):
    """Unused event numbers, best first: sub events, then love, then main."""
    used = game_event_users(files)
    free = [i for i, (ctg, fileno, variant) in enumerate(table) if fileno == -1 and variant == -1 and i not in used]
    def rank(i):
        # love numbers come in blocks of 128 per candidate (766 + 128 x k); the game's love and romance
        # events sit at offsets 0-71, so gaps there go last
        gap = table[i][0] == 2 and 766 <= i < 766 + 128 * 20 and (i - 766) % 128 < 72
        return {1: 0, 2: 1, 0: 3}[table[i][0]] + gap, i
    return sorted(free, key=rank)


def _flags_in(m, files):
    """Flag numbers a mod uses directly (conditions and scripts)."""
    out = set()

    def walk(x):
        if isinstance(x, dict):
            if _numeric(x.get("flag")):
                out.add(int(x["flag"]))
            for v in x.values():
                walk(v)
        elif isinstance(x, list):
            if len(x) == 6 and x[0] == 0 and _numeric(x[1]):
                out.add(int(x[1]))
            for v in x:
                walk(v)
    walk({k: v for k, v in m.items() if k != "dir"})
    for path in m["dir"].glob("*.opal"):
        out |= {int(n) for n in re.findall(r"\bset_flag\(\s*(\d+)",
                                                opal.expand(path.read_text(encoding="utf-8"), files / "script"))}
    return out


def resolve(files, mods, mods_dir, table):
    """Give every named event, flag and message a number (stable via allocations.json), rewrite the mods to
    use numbers, and record each mod's names in m["_symbols"] for substitute()."""
    path = mods_dir / "allocations.json"
    book = json.loads(path.read_text(encoding="utf-8")) if path.exists() else {}
    book = {k: dict(book.get(k, {})) for k in ("events", "flags", "messages")}
    taken = {k: set(v.values()) for k, v in book.items()}
    # numbers used directly by any mod in the folder, disabled ones too (they may be turned back on)
    everyone = list(mods)
    for f in sorted(mods_dir.glob("*/mod.json")):
        if f.parent not in {m["dir"] for m in mods}:
            other = json.loads(f.read_text(encoding="utf-8"))
            other["dir"] = f.parent
            everyone.append(other)
    taken["events"] |= {int(k) for m in everyone for k in m.get("events", {}) if _numeric(k)}
    taken["flags"] |= {f for m in everyone for f in _flags_in(m, files)}
    taken["messages"] |= {int(k) for m in everyone for msgs in m.get("messages", {}).values() for k in msgs
                          if _numeric(k)}
    pools = {"events": None, "flags": iter(FLAG_POOL), "messages": None}

    def take(kind, key):
        if key in book[kind]:
            return book[kind][key]
        if kind == "events":
            if pools["events"] is None:
                pools["events"] = iter(free_events(files, table))
            src = pools["events"]
        elif kind == "messages":
            if pools["messages"] is None:
                pools["messages"] = iter(range(MESSAGE_BASE, 1 << 31))
            src = pools["messages"]
        else:
            src = pools["flags"]
        for n in src:
            if n not in taken[kind]:
                taken[kind].add(n)
                book[kind][key] = n
                return n
        raise ValueError(f"out of free {kind}")

    changed = False
    for m in mods:
        folder, symbols = m["dir"].name, {}

        def name(kind, n):
            if not NAME.match(n):
                raise ValueError(f"{m['name']}: {kind} name {n!r}: use letters, digits and _")
            if n in symbols:
                raise ValueError(f"{m['name']}: the name {n!r} is used twice")
            return n
        for n in m.get("flags", []):
            symbols[name("flag", n)] = take("flags", f"{folder}/{n}")
        events = {}
        for key, spec in m.get("events", {}).items():
            if _numeric(key):
                events[key] = spec
            else:
                symbols[name("event", key)] = no = take("events", f"{folder}/{key}")
                events[str(no)] = spec
        if "events" in m:
            m["events"] = events
        for fname, msgs in m.get("messages", {}).items():
            out = {}
            for key, text in msgs.items():
                if _numeric(key):
                    out[key] = text
                elif fname.endswith(".mpc"):
                    symbols[name("message", key)] = no = take("messages", f"{folder}/{key}")
                    out[str(no)] = text
                else:
                    raise ValueError(f"{m['name']}: {fname}: talk lines (.tak) are numbered 0-511; names "
                                     "only work for .mpc event messages")
            m["messages"][fname] = out
        m["_symbols"] = symbols
        for k, v in list(m.items()):
            if k not in ("dir", "_symbols", "name", "description"):
                m[k] = _replace(v, symbols, m["name"])
        changed |= bool(symbols)
    if changed or path.exists():
        path.write_text(json.dumps(book, indent=1, sort_keys=True) + "\n")


def _replace(x, symbols, who):
    if isinstance(x, dict):
        return {_replace(k, symbols, who) if isinstance(k, str) and k.startswith("@") else k:
                _replace(v, symbols, who) for k, v in x.items()}
    if isinstance(x, list):
        return [_replace(v, symbols, who) for v in x]
    if isinstance(x, str) and x.startswith("@") and NAME.match(x[1:]):
        if x[1:] not in symbols:
            raise ValueError(f"{who}: {x} is not a name this mod declares (events, flags, messages)")
        return symbols[x[1:]]
    return x


def substitute(text, m):
    """Replace @name in a script with its number."""
    def sub(match):
        if match.group(1) not in m.get("_symbols", {}):
            raise ValueError(f"{m['name']}: @{match.group(1)} is not a name this mod declares")
        return str(m["_symbols"][match.group(1)])
    lines = []
    for line in text.split("\n"):
        code, sep, comment = line.partition("//")
        lines.append(SYMBOL.sub(sub, code) + sep + comment)
    return "\n".join(lines)


def check_conflicts(mods):
    """Warnings for things two mods both change: the same message, or the same code address."""
    warnings, seen = [], {}
    for m in mods:
        for fname, msgs in m.get("messages", {}).items():
            for key in msgs:
                other = seen.setdefault(("message", fname, int(key)), m["name"])
                if other != m["name"]:
                    warnings.append(f"{other} and {m['name']} both set message {key} in {fname} "
                                    f"({m['name']} wins: higher priority)")
    for m in mods:
        for key, v in m.get("talk_how_often", {}).items():
            other = seen.setdefault(("how_often", int(key)), (m["name"], v))
            if other[0] != m["name"] and other[1] != v:
                warnings.append(f"{other[0]} and {m['name']} both set how often talk line {key} is said "
                                f"({m['name']} wins: higher priority)")
    for m in mods:
        for key in m.get("seed_mixes", {}) if isinstance(m.get("seed_mixes"), dict) else {}:
            other = seen.setdefault(("seed_mix", str(key)), m["name"])
            if other != m["name"]:
                warnings.append(f"{other} and {m['name']} both change seed mix {key} (only one of them applies)")
    code = {}
    for m in mods:
        for c in m.get("code", []):
            addr = int(str(c["address"]), 16) if isinstance(c["address"], str) else c["address"]
            size = len(c["value"]) // 2
            for a, (who, end, val) in code.items():
                if who != m["name"] and addr < end and a < addr + size:
                    raise ValueError(f"{who} and {m['name']} both patch code at 0x{max(a, addr):08X}")
            code[addr] = (m["name"], addr + size, c["value"])
    return warnings
