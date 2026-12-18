"""Writes mod.json for the same-sex romance mod. Run from the repo root with your extracted disc:
    python3 mods/same-sex-romance/make.py "../Animal Parade Files/DATA/files"
Reads only event numbers and a few code words from your own files; ships no game data.

What it changes (USA RBIEE9):
  * love events of the 16 regular candidates (Renee-Luna 1-8, Gil-Calvin 9-16) and the four special
    ones (the Harvest Goddess 52, Witch Princess 59, Harvest King 60, Wizard 61) lose their player-gender
    gate (trig_love attr "man"/"woman"); their messages come from msgSet_loveM/W per candidate, not per
    player, so they work for either player.
  * their romance sub events (dates, invitations; 316, and the Witch Princess's and Wizard's 40) lose
    the gate too, and their 48 rival events
    (a candidate courting someone else) stop once you've seen that candidate's first love event; in the
    native port (romance.lua) they come back once you've married someone else.
  * three game functions that ask for the player's gender (0x801071A8 / the world variable reader
    0x80110148) get the candidate's side instead - 0 for Renee-Luna 1-8, the Goddess and the Witch,
    1 for Gil-Calvin 9-16, the King and the Wizard, the player's real gender for anyone else (the
    calendar marker is only ever for 1-16). In the native port that's romance.lua (hooks, no code patch); in Dolphin the same answer
    came from a 44-byte helper at 0x80005020, which the port no longer needs:
      0x801DA5BC  can this villager say romantic lines (talk lines 233-237 at 5+ hearts)
      0x801DA2EC  per-candidate "jilted" flag lines (238, 302)
      0x8010F0B0  calendar marker for candidates
    Both are written: the helper's code patches are marked "[dolphin]", which the port skips.
  * the romance candidate list in the menu (0x804A7F20: 16 x (villager, gender)) lists everyone you've
    met: the gender words become 2, which never equals the player's 0 or 1.
"""
import json
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tools"))
from apmod import evt_db, evtp  # noqa: E402

args = [a for a in sys.argv[1:] if not a.startswith("--")]
files = Path(args[0] if args else ROOT.parent / "Animal Parade Files/DATA/files")
dolb = (files.parent / "sys/main.dol").read_bytes()
offs, addrs, sizes = (struct.unpack_from(">18I", dolb, o) for o in (0, 0x48, 0x90))


def word(a):
    for o, s, n in zip(offs, addrs, sizes):
        if s <= a < s + n:
            return struct.unpack_from(">I", dolb, o + a - s)[0]
    raise ValueError(hex(a))


def b(frm, to, link=True):
    return 0x48000000 | ((to - frm) & 0x3FFFFFC) | int(link)


GENDER = 0x801071A8
HELPER = 0x80005020
helper = [0x381FFFFF,           # addi r0,r31,-1
          0x28000007,           # cmplwi r0,7
          0x40810030,           # ble side0           (Renee-Luna 1-8)
          0x2C1F0034,           # cmpwi r31,52
          0x41820028,           # beq side0           (the Harvest Goddess)
          0x2C1F003B,           # cmpwi r31,59
          0x41820020,           # beq side0           (the Witch Princess)
          0x381FFFF7,           # addi r0,r31,-9
          0x28000007,           # cmplwi r0,7
          0x4081001C,           # ble side1           (Gil-Calvin 9-16)
          0x381FFFC4,           # addi r0,r31,-60
          0x28000001,           # cmplwi r0,1
          0x40810010,           # ble side1           (the Harvest King 60, the Wizard 61)
          b(HELPER + 0x34, GENDER, link=False),   # anyone else: the player's gender (tail call)
          0x38600000, 0x4E800020,               # side0: li r3,0; blr
          0x38600001, 0x4E800020]               # side1: li r3,1; blr

code = []


def patch(addr, new, why, expect=None):
    words = new if isinstance(new, list) else [new]
    orig = [word(addr + 4 * i) for i in range(len(words))]
    if expect is not None and orig != expect:
        raise SystemExit(f"0x{addr:08X}: unexpected code {orig} (not the USA disc?)")
    code.append({"address": f"{addr:08X}", "original": "".join(f"{w:08X}" for w in orig),
                 "value": "".join(f"{w:08X}" for w in words), "comment": why})


# the three call sites the script hooks: checked here, so a different disc version is caught early
for site, target in ((0x801DA300, GENDER), (0x801DA5F0, GENDER), (0x8010F0CC, 0x80110148)):
    if word(site) != b(site, target):
        raise SystemExit(f"0x{site:08X}: unexpected code (not the USA disc?)")
# Dolphin can't run romance.lua: there the same answer comes from code patches, marked "[dolphin]"
# so the native port (which runs the script) skips them
patch(HELPER, helper, "[dolphin] helper: which side of the romance list villager r31 is on", [0] * len(helper))
patch(0x801DA300, b(0x801DA300, HELPER), "[dolphin] jilted lines: by villager, not player gender",
      [b(0x801DA300, GENDER)])
patch(0x801DA5F0, b(0x801DA5F0, HELPER), "[dolphin] romantic talk lines: by villager, not player gender",
      [b(0x801DA5F0, GENDER)])
patch(0x8010F0CC, b(0x8010F0CC, HELPER), "[dolphin] calendar candidate marker: by villager, not player gender")
table = [word(0x804A7F20 + 8 * i) for i in range(16)]
if sorted(table) != list(range(1, 17)):
    raise SystemExit("unexpected candidate table")
for i in range(16):
    patch(0x804A7F24 + 8 * i, 2, f"menu candidate list: villager {table[i]} for both players")

# love events of the regular candidates, found by their message sets
own = {}
for name in ("varSet_loveM.db", "varSet_loveW.db"):
    for blk in re.findall(r"\{([^}]*)\}", (files / "event" / name).read_text("latin1")):
        e = re.search(r'evtNo\s+"(\d+)"', blk)
        c = re.search(r'msg0_0\s+"([A-Z]+)_', blk)
        if e and c:
            own[int(e.group(1))] = c.group(1)
regular = "RENA KATY MAI SELR PUTT KTMI ANIS LUMI GIL WONG TAO OSE LUKE JULI CHYA CLVN".split()
trig = evt_db.parse((files / "event/trig_love.db").read_bytes())
events = sorted(evt_db.get(x, "evtNo") for x in trig["blocks"]
                if own.get(evt_db.get(x, "evtNo")) in regular and evt_db.get(x, "attr"))
# ...and the four special ones: every other gated love event is the Harvest Goddess's or the Harvest
# King's (most have no message-set entry), the Witch Princess's or the Wizard's (WICH / WIZD), or a
# married-life event with children (CLD) in one of those blocks; checked to ask about none of the 16
SPECIAL = {52: 0, 59: 0, 60: 1, 61: 1}   # villager -> side (0 the bachelorettes', 1 the bachelors')
love_epc = {e["event"]: e["conditions"] for e in evtp.parse((files / "event/prm_love.epc").read_bytes())["events"]}
special = sorted(evt_db.get(x, "evtNo") for x in trig["blocks"]
                 if evt_db.get(x, "attr") and evt_db.get(x, "evtNo") not in events)
for e in special:
    asks = {c[2] for c in love_epc.get(e, []) if c[0] == 2} & set(range(1, 17))
    if own.get(e, "") in regular or asks:
        raise SystemExit(f"love event {e} looks like a regular candidate's")
if len(events) != 672 or len(special) != 124:
    raise SystemExit(f"expected 672 + 124 gated love events, found {len(events)} + {len(special)}")
events = sorted(events + special)

# romance sub events (dates, invitations...): each candidate's block of event numbers 766 + 128 x k
# holds them at offsets 49-71, locked to the opposite-sex player; Renee's sit at 419-452 instead
sub = evt_db.parse((files / "event/trig_sub.db").read_bytes())
gated = {evt_db.get(x, "evtNo"): evt_db.get(x, "attr") for x in sub["blocks"] if evt_db.get(x, "attr")}
romance_sub = sorted(e for e in gated if 766 <= e < 766 + 128 * 16 or (419 <= e <= 452 and gated[e] == "man"))
# the Witch Princess's and the Wizard's own sub events (found by who speaks in them)
speaker = {}
for blk in re.findall(r"\{([^}]*)\}", (files / "event" / "varSet_sub.db").read_text("latin1")):
    e = re.search(r'evtNo\s+"(\d+)"', blk)
    c = re.search(r'chara0\s+(\d+)', blk)
    if e and c:
        speaker[int(e.group(1))] = int(c.group(1))
special_sub = sorted(e for e in gated if speaker.get(e) in SPECIAL and e not in romance_sub)
if len(special_sub) != 40:
    raise SystemExit(f"expected 40 special sub events, found {len(special_sub)}")
romance_sub = sorted(romance_sub + special_sub)

# rival events: a candidate courting someone of the opposite sex (3 per candidate, the ones checking that
# candidate's partner variable 21 and locked to the player of the candidate's own gender). They stop once
# you've seen that candidate's first love event, so courting them doesn't also marry them off - until you
# marry someone else. The block is written "first-love flag <= 0": the game reads that exactly like "== 0"
# (flags are never negative), so in Dolphin it's a lasting block; in the native port romance.lua knows it
# by the "<=" and lets the event through again once your spouse is someone other than that candidate.
love_cond = {e["event"]: e["conditions"] for e in evtp.parse((files / "event/prm_love.epc").read_bytes())["events"]}
first_love = {k + 1: next(c[1] for c in love_cond[766 + 128 * k] if c[0] == 0 and c[5] == 0) for k in range(16)}
sub_cond = {e["event"]: e["conditions"] for e in evtp.parse((files / "event/prm_sub.epc").read_bytes())["events"]}
rivals = {}
for e, attr in gated.items():
    if e in romance_sub:
        continue
    for c in sub_cond.get(e, []):
        if c[0] == 2 and c[1] == 21 and 1 <= c[2] <= 16 and (c[2] <= 8) == (attr == "woman"):
            rivals[e] = c[2]
if len(rivals) != 48:
    raise SystemExit(f"expected 48 rival events, found {len(rivals)}")
# romance.lua has the same first-love flags (it can't read this script's results)
lua = Path(__file__).with_name("romance.lua").read_text()
lua_flags = dict((int(f), int(c)) for f, c in re.findall(r"\[(\d+)\] = (\d+),", lua.split("FIRST_LOVE = {")[1].split("}")[0]))
if lua_flags != {f: c for c, f in first_love.items()}:
    raise SystemExit(f"romance.lua's FIRST_LOVE doesn't match this disc: {sorted(first_love.items())}")

mod = {
    "name": "Same-sex romance",
    "priority": 50,
    "description": "Every bachelor and bachelorette, the Harvest Goddess, Witch Princess, Harvest King and "
                   "Wizard included, can be romanced by either player: their love events and romantic talk "
                   "(and for the regular sixteen, the menu listing and calendar marker) no longer depend on "
                   "your gender. "
                   "Proposing and the wedding work (tried with Renee); the wedding photo needs the native port, where "
                   "romance.lua places the two of you side by side. Married life and children aren't "
                   "tried yet. Made by make.py.",
    "event_triggers": {"love": {"edit": [{"match": {"evtNo": events}, "remove": ["attr"]}]},
                       "sub": {"edit": [{"match": {"evtNo": romance_sub}, "remove": ["attr"]}]}},
    "event_conditions": {"sub": {str(e): {"add": [{"flag": first_love[who], "<=": 0}]}
                                 for e, who in sorted(rivals.items())}},
    "code": code,
    "script": "romance.lua",
}
out = Path(__file__).with_name("mod.json")
if out.exists() and "enabled" in json.loads(out.read_text()):   # keep it switched on or off as it was
    mod = {"enabled": json.loads(out.read_text())["enabled"], **mod}
out.write_text(json.dumps(mod, indent=1) + "\n")
print(f"wrote {out}: {len(events)} love events, {len(romance_sub)} romance sub events, "
      f"{len(rivals)} rival events, {len(code)} code patches")
