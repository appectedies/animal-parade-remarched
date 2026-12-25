"""Writes mod.json for the same-sex romance mod. Run from the repo root with your extracted disc:
    python3 mods/same-sex-romance/make.py "../Animal Parade Files/DATA/files"
Reads event numbers, a few code words and the 5-heart visit's script from your own files. It also
writes visit.opal: that script with a third answer and new flags (staging only; its text is all new).

What it changes (USA RBIEE9):
  * love events of the 16 regular candidates (Renee-Luna 1-8, Gil-Calvin 9-16) and the four special
    ones (the Harvest Goddess 52, Witch Princess 59, Harvest King 60, Wizard 61) lose their player-gender
    gate (trig_love attr "man"/"woman"); their messages come from msgSet_loveM/W per candidate, not per
    player, so they work for either player.
  * their romance sub events (dates, invitations; 316, and the Witch Princess's and Wizard's 40) lose
    the gate too, and their 48 rival events
    (a candidate courting someone else) stop once you've seen that candidate's first love event; in the
    native port (romance.lua) they come back once you've married someone else.
  * the 5-heart visit (a candidate of your own gender asks your advice about someone they like) gets
    new lines that name nobody and a third answer; see "The 5-heart visit" below.
  * a married same-sex couple's "want kids?" talk becomes a wish at the Goddess Tree with Finn (the
    Harvest Goddess only shows herself once you've left; wish.opal, wish_tree.opal, wish_lines.json; see "The family wish" below); the
    Harvest Goddess's own "you choose" lines no longer say the child takes after a female player.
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
from apmod import evt_db, evtp, mpc, opal  # noqa: E402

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


# The 5-heart visit (rival events 654-669: a candidate of your own gender comes to your farm and asks for
# advice). All 16 run one shared script, SC_S001213 (character -10 is the visitor, message -320 + n is
# entry n of the visitor's message set S001213<x> in event/msgSet_sub.db: 8000 + 20 x (k - 1) + n).
# Here it gets new lines (visit_lines.json: the visitor names nobody) and a third answer:
#   1 "Go for it!"          +30 (as before); their love events and dates stop (flag GO), and their rival
#                           events may play again (their first-love flag is cleared)
#   2 "I don't think so..." -30 (as before); no rival marriage for them (flag STOP)
#   3 "I hope it's me..."   +50; no rival marriage for them (flag STOP)
# The visit itself no longer waits on the first-love block (that's who it's for now), but not once
# you're engaged or married. GO and STOP are fixed flags at the top of the free range 319-1215 (named
# flags are handed out from the bottom), so romance.lua can know STOP's numbers too.
VISITS = range(654, 670)
GO = {k: 1183 + k for k in range(1, 17)}       # 1184-1199
STOP = {k: 1199 + k for k in range(1, 17)}     # 1200-1215
SPOUSE, ENGAGED = 76, 78                      # world variables: spouse's villager (-1 = none), engaged
if sorted(e for e in rivals if e in VISITS) != list(VISITS):
    raise SystemExit("the 16 visits aren't among the rival events")
visitor = {e: rivals[e] for e in VISITS}
if sorted(visitor.values()) != list(range(1, 17)):
    raise SystemExit(f"unexpected visitors {visitor}")
WIDTH, LINES = 26, 3                           # the game's own visit lines stay within about this


def lines_of(text):
    out, line = [], ""
    for w in text.split():
        t = f"{line} {w}" if line else w
        if line and mpc._width(t) > WIDTH:
            out.append(line)
            line = w
        else:
            line = t
    return out + [line]


def wrap(text):
    """One box of text: lines of at most WIDTH (as the game measures them), pages of at most LINES
    lines, a new page only between sentences (or at a pause, if one sentence alone is too long)."""
    pages, cur = [], ""
    for sentence in re.split(r"(?<=[!?♪☆])\s+|(?<=[^.]\.)\s+", text.strip()):
        t = f"{cur} {sentence}" if cur else sentence
        if cur and len(lines_of(t)) > LINES:
            pages.append(cur)
            cur = sentence
        else:
            cur = t
    pages.append(cur)
    out = []
    for p in pages:
        ls = lines_of(p)
        if len(ls) > LINES:  # one long sentence: break it at the pause nearest its middle, if both halves fit
            cuts = [(p[:m.start()], p[m.end():]) for m in re.finditer(r"(?<=[,.;])\s+", p)]
            cuts = [c for c in cuts if max(len(lines_of(h)) for h in c) <= LINES]
            if cuts:
                out += [lines_of(h) for h in min(cuts, key=lambda c: abs(len(c[0]) - len(c[1])))]
                continue
        out += [ls[i:i + LINES] for i in range(0, len(ls), LINES)]
    return "%g%".join("\n".join(p) + "\n%k%" for p in out)


def message(boxes):
    return "%g%".join(wrap(b) for b in boxes)


spec = json.loads(Path(__file__).with_name("visit_lines.json").read_text())
visit_msgs = {"8002": "What do you say?\n", "8003": "Go for it!\nI don't think so...\nI hope it's me...\n"}
for k, name in enumerate(spec["order"], 1):
    d, base = spec["lines"][name], 8000 + 20 * (k - 1)
    if d["arrival"]:
        visit_msgs[str(base)] = message(d["arrival"])
    visit_msgs[str(base + 1)] = message(d["confession"])
    for key, n in (("go", 4), ("stop", 6), ("hope", 8)):
        visit_msgs[str(base + n)] = message(d[key][:1])
        visit_msgs[str(base + n + 1)] = message(d[key][1:])
# the message sets must be laid out as assumed (entries 8 and 9 exist in the sets, not in sub12.mpc)
sets = dict(re.findall(r'msgSet\s+"(S001213\w?)"\s*msg0\s+(\d+)', (files / "event/msgSet_sub.db").read_text("latin1")))
if {name: int(v) for name, v in sets.items()} != {"S001213" + ("" if k == 1 else chr(ord("a") + k - 2)): 8000 + 20 * (k - 1)
                                                 for k in range(1, 17)}:
    raise SystemExit(f"unexpected visit message sets {sets}")

JUMP_ARG = opal.JUMP_ARG


def disc(name, first, last, *labels):
    """A line the builder replaces with those statements of the player's own disc (opal.expand)."""
    return [f"game_script({', '.join([name, str(first), str(last), *labels])})"] if first < last else []


# the new script, from the disc's own: the choice gets a third answer (the first answer's scene, with
# its own lines and +50), and each answer ends in its own copy of the game's per-visitor chain, which
# sets the game's "visit seen" flag 4420 + k (read by nothing) and now GO or STOP
src = next(files.glob("script/**/SC_S001213.opb"))
st = opal.parse(src.read_bytes())["statements"]
text = [x.split("   //")[0] for x in opal.listing({"statements": st}, labels=True).split("\n")]
ch = next(i for i, x in enumerate(st) if x["cmd"] == 0xA7)
a1, a2 = st[ch + 2]["args"][0], st[ch + 3]["args"][0]
g = next(i for i in range(a1, a2) if st[i]["cmd"] == 0)                   # answer 1's goto(end)
end = st[g]["args"][0]
unload = next(i for i in range(end, len(st)) if st[i]["cmd"] == 0x83)
JUMPS = (0x000, 0x00B, 0x00C, 0x00D, 0x00E)
ok = (st[ch]["args"][:2] == [8002, 8003] and [x["cmd"] for x in st[ch + 1:ch + 4]] == [0x008, 0x00B, 0x00C]
      and a1 == ch + 4 and g == a2 - 1 and st[end]["cmd"] == 0xE3
      and not any(x["cmd"] in JUMPS for x in st[:ch] + st[a1:g] + st[a2:end] + st[unload:])
      and text[g - 1] == "add_chara_var(-10, 1, #30)" and text[end - 1] == "sub_chara_var(-10, 1, #30)"
      and sorted(x["args"][0] for x in st[end:unload] if x["cmd"] == 0x102) == list(range(4421, 4437)))
if not ok:
    raise SystemExit("SC_S001213 isn't laid out as expected (not the USA disc?)")
HOPE = {"msg(-316,": "msg(-312,", "msg(-315,": "msg(-311,"}                # the first answer's two lines
hope, i = [], a1
for n in range(a1, g - 1):
    if text[n][:9] in HOPE:
        hope += disc("SC_S001213", i, n) + [HOPE[text[n][:9]] + text[n][9:]]
        i = n + 1
hope += disc("SC_S001213", i, g - 1)
if sum(x.startswith("msg(-31") for x in hope) != 2 or not any(x.startswith("msg(-312,") for x in hope):
    raise SystemExit("SC_S001213's first answer isn't laid out as expected")


def chain(kind):
    out = [f"{kind}_end:", text[end], "cmd_347(0, -10)"]
    for k in range(1, 17):
        out += [f"{kind}_{k}:", f"cmd_347(1, {k})", "!cmd_008(0, 0, 0x04000000, 1)",
                f"!cmd_00b({kind}_{k}_set)", f"!cmd_00c({kind + '_' + str(k + 1) if k < 16 else 'unload'})",
                f"{kind}_{k}_set:", f"set_flag({4420 + k}, #1)"]
        out += ([f"set_flag({GO[k]}, #1)", f"set_flag({first_love[k]}, #0)"] if kind == "go"
                else [f"set_flag({STOP[k]}, #1)"])
        out.append("!goto(unload)")
    return out


script = (["// The 5-heart visit (SC_S001213), made by make.py from your disc's own script: see make.py"]
          + disc("SC_S001213", 0, ch + 1)
          + ["!switch(0)", "!case(0, answer_go)", "!goto(check_2)", "check_2:", "!case(1, answer_stop)",
             "!goto(answer_hope)", "answer_go:"] + disc("SC_S001213", a1, g) + ["!goto(go_end)", "answer_stop:"]
          + disc("SC_S001213", a2, end) + ["!goto(stop_end)", "answer_hope:"] + hope + ["add_chara_var(-10, 1, #50)",
                                                                          "!goto(stop_end)"]
          + chain("go") + chain("stop") + ["unload:"] + disc("SC_S001213", unload, len(st)))
Path(__file__).with_name("visit.opal").write_text("\n".join(script) + "\n")

# romance.lua knows the STOP flags (it lets rival events through once you're married to someone else)
lua_stop = dict((int(f), int(c)) for f, c in re.findall(r"\[(\d+)\] = (\d+),", lua.split("RIVAL_STOP = {")[1].split("}")[0]))
if lua_stop != {f: c for c, f in STOP.items()}:
    raise SystemExit(f"romance.lua's RIVAL_STOP doesn't match: {sorted(STOP.items())}")

conditions_sub = {}
for e, who in sorted(rivals.items()):
    if e in VISITS:
        conditions_sub[str(e)] = {"add": [{"world": SPOUSE, "is": -1}, {"world": ENGAGED, "is": 0}]}
    else:
        conditions_sub[str(e)] = {"add": [{"flag": first_love[who], "<=": 0}, {"flag": STOP[who], "<=": 0}]}
# "Go for it!": that candidate's love events and dates stop (only events that have conditions: one
# without a block never plays, and adding a block would make it playable)
conditions_love = {}
for e in events:
    k = (e - 766) // 128 + 1
    if 766 <= e < 766 + 128 * 16 and e in love_cond:
        conditions_love[str(e)] = {"add": [{"flag": GO[k], "is": 0}]}
for e in romance_sub:
    k = 1 if 419 <= e <= 452 else (e - 766) // 128 + 1
    if (419 <= e <= 452 or 766 <= e < 766 + 128 * 16) and e in sub_cond:
        if str(e) in conditions_sub:
            raise SystemExit(f"sub event {e} is both a rival and a romance event")
        conditions_sub[str(e)] = {"add": [{"flag": GO[k], "is": 0}]}

# The family wish (same-sex couples). The married couple's "want kids?" morning talk (LC_L000015, shared
# by the sixteen and the Witch Princess and Wizard; the Harvest Goddess and King have their own) is
# replaced by a script that asks the player's gender (world variable 35: 0 male, 1 female) and the
# spouse's side: an opposite-sex couple gets the game's own scene, untouched; a same-sex couple gets a
# new talk (wish_lines.json "home") that ends with Finn sending you both to the Goddess Tree (field map
# 5). There a new event per spouse (TREE: the last, unused slot of each one's block of 128 love events,
# with a varSet entry naming the spouse as -10) plays the wish ("tree"): the child's gender, the
# game's own "wish made" flag of that spouse and the baby day (cmd_319) are set there, as the game's
# own scene does, so the birth and everything after are the game's. Text all new; staging at home is
# the game's own scene's (from your disc), at the tree new.
wish = json.loads(Path(__file__).with_name("wish_lines.json").read_text())
# each spouse's own lines ("part.key" -> boxes, by villager number), said in place of the shared ones
OWN = wish["spouses"] if wish["use_spouse_lines"] or "--spouse-lines" in sys.argv else {}
if wish["use_second_spouse_lines"] or "--second-spouse-lines" in sys.argv:     # and for the second child
    OWN = {k: {**OWN.get(k, {}), **own} for k, own in wish["spouses2"].items()}
lc15 = opal.parse(next(files.glob("script/**/LC_L000015.opb")).read_bytes())["statements"]
# the game's per-spouse "wish made" flags, from its own scene's chain (cmd_347(1, k) ... set_flag(f, #1))
wish_flag, k = {}, None
for s in lc15:
    if s["cmd"] == 0x347 and s["args"][0] == 1:
        k = s["args"][1]
    elif s["cmd"] == 0x102 and k is not None and k not in wish_flag:
        wish_flag[k] = s["args"][0]
if sorted(wish_flag) != list(range(1, 17)) + [59, 61]:
    raise SystemExit(f"LC_L000015's wish flags aren't laid out as expected: {sorted(wish_flag)}")
SIDE0 = list(range(1, 9)) + [59]                     # the bachelorettes' side (and the Witch Princess)
TAGS = dict(zip(list(range(1, 17)) + [59, 61], regular + ["WICH", "WIZD"]))
BLOCK = {k: 766 + 128 * (k - 1) for k in range(1, 17)} | {59: 2940, 61: 3194}
TREE = {k: b + 127 for k, b in BLOCK.items()}
GO_ON = {k: b + 126 for k, b in BLOCK.items()}
vs = {}
for name in ("varSet_loveM.db", "varSet_loveW.db"):
    for blk in evt_db.parse((files / "event" / name).read_bytes())["blocks"]:
        vs[int(evt_db.get(blk, "evtNo"))] = (name, evt_db.get(blk, "chara0"), evt_db.get(blk, "msg0_0"))
for k, b in BLOCK.items():
    file, who, mset = vs.get(b + 21, (None, None, ""))
    if who != k or mset != f"{TAGS[k]}_L000015" or ("W" in file) != (k in SIDE0):
        raise SystemExit(f"love event {b + 21} isn't {TAGS[k]}'s wish talk")

def table_entry(no):
    a = 0x80485160 + 12 * no
    return tuple(w - (1 << 32) if w >> 31 else w for w in (word(a), word(a + 4), word(a + 8)))


for k, no in list(TREE.items()) + list(GO_ON.items()):
    if table_entry(no) != (2, -1, -1) or no in love_cond:
        raise SystemExit(f"love event {no} isn't free")
opening = lc15[:60]
ok = (not any(s["cmd"] in JUMP_ARG for s in opening) and lc15[18]["cmd"] == 0xA2 and lc15[19]["cmd"] == 0x23
      and lc15[60]["cmd"] == 0xA5 and lc15[60]["args"][0] == (-320) & 0xFFFFFFFF and lc15[-1]["cmd"] == 0xA3)
if not ok:
    raise SystemExit("LC_L000015 isn't laid out as expected (not the USA disc?)")
open_lines = (disc("LC_L000015", 0, 19) + ["actor_load(58)", "motion_load(58, 0)", "motion_load(58, 803)",
                                 "motion_load(0, 0)", "motion_load(0, 155)", "motion_load(0, 147)", "motion_load(-10, 0)",
                                 "msg_bank_load(40, 1)"] + disc("LC_L000015", 19, 20) + ["actor_show?(58)"]
              + disc("LC_L000015", 20, 60))                # Finn stays hidden until he pops up


PARTS = {"w": "home", "t": "tree", "a": "arrival", "h": "home2", "r": "tree2", "b": "arrival2"}   # message prefixes


def spoken(key):
    """The message a scene part says (like "t_promise"), or a spouse's own version of it: [(k, name)]."""
    part = PARTS[key[0]]
    return [(int(k), f"{key}_{k}") for k, own in OWN.items() if f"{part}.{key[2:]}" in own]


def say(key, who=-10, box=0):
    """Lines that say message key, or the spouse's own version if they have one (uses script slots 0, 1)."""
    own, end = spoken(key), f"said_{key}"
    if not own:
        return [f"msg(@{key}, {who}, {box}, 0, 1, 0)"]
    out = ["cmd_347(0, -10)"]
    for k, name in own:
        out += [f"cmd_347(1, {k})", "!cmd_008(0, 0, 0x04000000, 1)", f"!cmd_00b({name}_y)", f"!cmd_00c({name}_n)",
                f"{name}_y:", f"msg(@{name}, {who}, {box}, 0, 1, 0)", f"!goto({end})", f"{name}_n:"]
    return out + [f"msg(@{key}, {who}, {box}, 0, 1, 0)", f"{end}:"]


def spoken_lines(xs):
    """A list of script lines with each "say(key)" / "say(key, who, box)" spelled out."""
    out = []
    for x in xs:
        m = re.fullmatch(r"say\((\w+)(?:, (-?\d+), (\d+))?\)", x)
        out += say(m[1], *(int(v) for v in m.groups()[1:] if v is not None)) if m else [x]
    return out


def side_chain(prefix, side0, side1):
    """Jump to side0 if -10 is on the bachelorettes' side, else to side1."""
    out = ["cmd_347(0, -10)"]
    for k in SIDE0:
        out += [f"cmd_347(1, {k})", "!cmd_008(0, 0, 0x04000000, 1)", f"!cmd_00b({side0})", f"!cmd_00c({prefix}{k})",
                f"{prefix}{k}:"]
    return out + [f"!goto({side1})"]


home = (["// The married couple's wish talk (LC_L000015), made by make.py from your disc's own script: see make.py",
         "cmd_123(2, 35)"]
        + side_chain("side_", "side0", "side1")
        + ["side0:", "!cmd_008(0, 2, #0)", "!cmd_00b(vanilla)", "!cmd_00c(wish)",
           "side1:", "!cmd_008(0, 2, #0)", "!cmd_00b(wish)", "!cmd_00c(vanilla)",
           "vanilla:"] + disc("LC_L000015", 0, len(lc15), "v", "done") + ["!goto(done)", "wish:"] + open_lines + spoken_lines("""
say(w_ask)
actor_motion_wait?(-10)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
cam_pos(12.739f, 1.576f, 4.333f)
cam_dir(0.71f, 0.094f, 0.698f)
actor_hide?(0)
actor_face(-10, 2)
actor_motion(-10, 827, 1, 0, ~-1f, ~-1f)
choice(@w_question, @w_answers, 0, -1f)
!cmd_008(0, 0, #0)
!cmd_00b(w_yes)
!cmd_00c(w_no)
w_no:
actor_motion(0, 144, 1, 0, ~-1f, ~-1f)
wait(0.8f)
actor_motion_wait?(-10)
actor_face(-10, 0)
actor_motion(-10, 141, 1, 0, ~-1f, ~-1f)
msg(@w_not_yet, -10, 0, 0, 1, 0)
sub_chara_var(-10, 1, #50)
!goto(w_end)
w_yes:
cmd_28d(#0, 116, 1, -1, 0f, 0f, 0f)
actor_face(0, 1)
actor_motion(0, 141, 1, 0, ~-1f, ~-1f)
actor_motion_wait?(0)
actor_face(0, 0)
cmd_28d(#1, 97, 1, -1, 0f, 0f, 0f)
cam_pos(12.255f, 1.538f, 3.757f)
cam_dir(0.898f, 0.105f, 0.426f)
actor_show?(0)
actor_face(-10, 1)
actor_motion(-10, 830, 1, 817, ~-1f, ~0.3f)
say(w_yes)
actor_face(-10, 2)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
cam_pos(12.739f, 1.576f, 4.333f)
cam_dir(0.71f, 0.094f, 0.698f)
actor_hide?(0)
actor_pos(58, 12.8f, 2.85f)
actor_rot(58, 0f, 60f, 0f)
wait(0.4f)
cmd_28b(#0, 58, 0)
actor_hide?(58)
cmd_28d(#0, 116, 1, -1, 0f, 0f, 0f)
actor_motion(58, 803, 1, 0, ~-1f, ~-1f)
actor_turn_to(0, 58, ~0.6f, 0)
cam_move_dir(0.08f, 0.17f, 0.98f, ~0.9f, 1)
wait(1f)
msg(@w_finn, 58, 2, 0, 1, 0)
actor_motion(58, 0, 1, 0, ~0.3f, ~-1f)
cmd_28a(#0, 0, 0)
actor_face(0, 0)
actor_turn(0, 0f, 325f, 0f, ~0.6f)
cam_move_pos(13.05f, 1.6f, 4.85f, ~0.9f, 1)
cam_move_dir(0.52f, -0.03f, 0.85f, ~0.9f, 1)
wait(0.9f)
actor_motion(0, 155, 1, 155, ~0.3f, ~0.3f)
wait(0.5f)
cmd_28d(#0, 98, 1, -1, 0f, 0f, 0f)
wait(2.2f)
actor_show?(58)
actor_face(0, 1)
actor_motion(0, 0, 1, 0, ~0.3f, ~-1f)
wait(0.4f)
actor_turn_to(0, -10, ~0.6f, 0)
actor_turn_to(-10, 0, ~0.6f, 0)
cam_move_pos(11.2f, 1.55f, 5.5f, ~1.2f, 1)
cam_move_dir(0.02f, 0.01f, 1f, ~1.2f, 1)
wait(1.2f)
actor_motion(0, 147, 1, 0, ~0.3f, ~-1f)
actor_motion_wait?(0)
actor_motion(0, 141, 1, 0, ~0.3f, ~-1f)
wait(0.6f)
actor_face(-10, 4)
sound?(130)
cmd_28d(#1, 104, 1, -1, 0f, 0f, 0f)
actor_motion_wait?(0)
wait(0.5f)
cam_pos(12.255f, 1.538f, 3.757f)
cam_dir(0.898f, 0.105f, 0.426f)
actor_show?(0)
actor_face(-10, 1)
actor_motion(-10, 831, 1, 817, ~-1f, ~0.3f)
say(w_go)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
cmd_28d(#1, 96, 1, -1, 0f, 0f, 0f)
wait(1f)
set_flag(@wish_go, #1)
w_end:
cmd_2c3(-1, ~1f)
fade_out(~1f, 0)
cmd_3a2(6, #0)
actor_unload(0)
actor_unload(-10)
actor_unload(58)
prop_unload(#0)
prop_unload(#1)
msg_bank_unload(40, 1)
msg_bank_unload(-1, 0)
done:
wait(0f)
""".strip().split("\n")))
Path(__file__).with_name("wish.opal").write_text("\n".join(home) + "\n")

SPRITES = {53: (48.6, 48), 55: (48.7, 50.3), 54: (49.9, 47.6), 56: (50.1, 50.6), 57: (48.2, 48.9)}   # in the order they come
TREE_SHOT = ["cam_pos(43.423f, 28.727f, 48.875f)", "cam_dir(-0.995f, 0.104f, 0.001f)"]   # behind you, toward the tree
PAIR_SHOT = ["cam_pos(48.6f, 28.45f, 49.95f)", "cam_dir(0.955f, 0.13f, 0.27f)"]           # the two of you (and Finn)
AWAY_SHOT = ["cam_pos(48.9f, 28.75f, 49.05f)", "cam_dir(0.985f, 0.17f, 0f)"]              # from the tree, as you leave
GODDESS_SHOT = ["cam_pos(44.4f, 28.8f, 50f)", "cam_dir(-0.96f, 0.16f, 0.2f)"]                # the Goddess, once you have left


def lines(*xs):
    out = []
    for x in xs:
        for y in (x if isinstance(x, list) else [x]):
            out += y.strip().split("\n")
    return spoken_lines(out)


def flag_chain(flags):
    """Set the flag of your spouse (-10)."""
    out = ["cmd_347(0, -10)"]
    for k, f in flags.items():
        out += [f"cmd_347(1, {k})", "!cmd_008(0, 0, 0x04000000, 1)", f"!cmd_00b(flag_{k})", f"!cmd_00c(next_{k})",
                f"flag_{k}:", f"set_flag({f}, #1)", "!goto(wished)", f"next_{k}:"]
    return out + ["wished:"]


go = lines("// The wish, part 2: off to the Goddess Tree (same-sex couples), made by make.py: see make.py", """
fade_out(~0.8f, 0)
set_flag(@wish_go, #0)
set_flag(@wish_pending, #1)
cmd_302(5)
player_pos_after?(41f, 49f)
player_rot_after?(0f, 270f, 0f)
""")
Path(__file__).with_name("wish_go.opal").write_text("\n".join(go) + "\n")

tree = lines(
    "// The family wish at the Goddess Tree (same-sex couples), made by make.py: see make.py",
    ["actor_load(0)", "actor_load(-10)", "actor_load(58)", "actor_load(52)"]
    + [f"actor_load({s})" for s in SPRITES]
    + [f"motion_load(0, {n})" for n in (0, 21, 141, 156, 876)]
    + [f"motion_load(-10, {n})" for n in (0, 21, 141, 156, 817, 827, 830, 831)]
    + [f"motion_load(52, {n})" for n in (0, 157, 533)]
    + [f"motion_load(58, {n})" for n in (0, 803)]
    + [f"motion_load({s}, 0)" for s in SPRITES]
    + [f"prop_load(#{n})" for n in range(4 + len(SPRITES))]
    + ["cmd_282(24)", "cmd_2a2(32)", "msg_bank_load(40, 0)", "wait_loaded(0)"],
    """
cmd_2c2(57, ~-1f)
actor_pos(0, 41f, 49.45f)
actor_rot(0, 0f, 270f, 0f)
actor_pos(-10, 41f, 48.55f)
actor_rot(-10, 0f, 270f, 0f)
actor_pos(58, 46.1f, 50.3f)
actor_rot(58, 0f, 250f, 0f)
actor_show?(58)
actor_pos(52, 49.7f, 49f)
actor_rot(52, 0f, 90f, 0f)
actor_show?(52)
""",
    [f"actor_pos({s}, {x}f, {z}f)\nactor_rot({s}, 0f, 90f, 0f)\nactor_show?({s})" for s, (x, z) in SPRITES.items()],
    """
cmd_28a(#0, 0, -1)
cmd_28a(#1, -10, -1)
cmd_28a(#2, 52, -1)
cmd_28a(#3, 58, -1)
""", [f"cmd_28a(#{4 + i}, {s}, -1)" for i, s in enumerate(SPRITES)], """
cam_pos(38.2f, 28.9f, 48.9f)
cam_dir(-0.99f, 0.14f, 0f)
actor_hide?(0)
actor_hide?(-10)
cmd_26e(0, 46f, 49.45f, 21, ~1f)
cmd_26e(-10, 46f, 48.55f, 21, ~1f)
fade_in(~1f, 0)
cam_move_pos(43.2f, 28.75f, 48.9f, ~4.5f, 1)
actor_move_wait(0)
actor_move_wait(-10)
actor_motion(0, 0, 0, 0, ~0.3f, ~-1f)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
wait(0.6f)
actor_turn_to(-10, 0, ~0.5f, 0)
actor_turn_wait(-10)
actor_motion(-10, 141, 1, 0, ~-1f, ~-1f)
say(t_arrive)
actor_turn(-10, 0f, 270f, 0f, ~0.5f)
""", PAIR_SHOT, """
actor_hide?(58)
cmd_28d(#3, 116, 1, -1, 0f, 0f, 0f)
actor_motion(58, 803, 1, 0, ~-1f, ~-1f)
msg(@t_finn_call, 58, 2, 0, 1, 0)
actor_motion(58, 0, 1, 0, ~0.3f, ~-1f)
cmd_347(0, -10)
cmd_347(1, 9)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(gill)
!cmd_00c(not_gill)
gill:
actor_face(-10, 2)
cmd_28d(#1, 106, 1, -1, 0f, 0f, 0f)
msg(@t_gill, -10, 0, 0, 1, 0)
actor_face(-10, 0)
not_gill:
actor_turn_to(-10, 0, ~0.5f, 0)
actor_turn_to(0, -10, ~0.5f, 0)
actor_turn_wait(-10)
actor_face(-10, 1)
actor_motion(-10, 830, 1, 817, ~-1f, ~0.3f)
say(t_who)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
actor_motion(0, 876, 1, 0, ~-1f, ~-1f)
choice(@t_question, @t_answers, 1, -1f)
actor_motion_wait?(0)
!cmd_008(0, 1, #0)
!cmd_00b(boy)
!cmd_00c(not_boy)
boy:
cmd_382(62, 0, #0)
actor_motion(-10, 141, 1, 817, ~-1f, ~0.3f)
say(t_boy)
!goto(chosen)
not_boy:
!cmd_008(0, 1, #1)
!cmd_00b(girl)
!cmd_00c(you_choose)
girl:
cmd_382(62, 0, #1)
actor_motion(-10, 141, 1, 817, ~-1f, ~0.3f)
say(t_girl)
!goto(chosen)
you_choose:
actor_motion(-10, 831, 1, 817, ~-1f, ~0.3f)
say(t_you_choose)
cmd_123(2, 35)
!cmd_008(0, 2, #0)
!cmd_00b(like_you_boy)
!cmd_00c(like_you_girl)
like_you_boy:
cmd_382(62, 0, #0)
!goto(chosen)
like_you_girl:
cmd_382(62, 0, #1)
chosen:
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
actor_face(-10, 0)
actor_turn(0, 0f, 270f, 0f, ~0.6f)
actor_turn(-10, 0f, 270f, 0f, ~0.6f)
actor_turn_wait(-10)
actor_motion(-10, 141, 1, 0, ~-1f, ~-1f)
say(t_promise)
actor_face(0, 8)
actor_face(-10, 8)
actor_motion(0, 156, 1, 156, ~0.4f, ~0.3f)
actor_motion(-10, 156, 1, 156, ~0.4f, ~0.3f)
wait(1.5f)
""", TREE_SHOT, """
cam_move_dir(-0.97f, -0.12f, 0.001f, ~4f, 1)
wait(1f)
cmd_28d(#0, 116, 1, -1, 0f, 0f, 0f)
cmd_28d(#1, 116, 1, -1, 0f, 0f, 0f)
wait(3.2f)
""", flag_chain(wish_flag), """
cmd_319(0)
set_flag(@wish_pending, #0)
""", PAIR_SHOT, """
actor_motion(0, 0, 0, 0, ~0.4f, ~-1f)
actor_motion(-10, 0, 0, 0, ~0.4f, ~-1f)
actor_face(0, 0)
actor_face(-10, 0)
wait(0.6f)
actor_turn_to(-10, 0, ~0.5f, 0)
actor_turn_to(0, -10, ~0.5f, 0)
actor_turn_wait(-10)
actor_face(0, 1)
actor_motion(-10, 830, 1, 817, ~-1f, ~0.3f)
say(t_thanks)
actor_face(-10, 1)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
cmd_28d(#1, 96, 1, -1, 0f, 0f, 0f)
wait(0.8f)
""", AWAY_SHOT, """
actor_pos(58, 46.5f, 50.25f)
actor_rot(58, 0f, 90f, 0f)
cmd_26e(0, 36f, 49.35f, 21, ~1f)
cmd_26e(-10, 36f, 48.65f, 21, ~1f)
wait(4f)
actor_turn(58, 0f, 270f, 0f, ~0.5f)
wait(0.6f)
""", GODDESS_SHOT, """
actor_show?(0)
actor_show?(-10)
actor_pos(58, 47.7f, 50f)
actor_rot(58, 0f, 250f, 0f)
cmd_28d(#2, 116, 1, -1, 0f, 0f, 0f)
wait(0.6f)
cmd_103(2, 1574)
!cmd_008(0, 2, #1)
!cmd_00b(sprites)
!cmd_00c(no_sprites)
sprites:
""", [f"actor_hide?({s})\ncmd_28d(#{4 + i}, 116, 1, -1, 0f, 0f, 0f)\nwait(0.35f)" for i, s in enumerate(SPRITES)], """
no_sprites:
cmd_09b(52, ~0.1f)
actor_hide?(52)
cmd_28d(#2, 831, 1, -1, 0f, 0f, 0f)
sound?(637)
cmd_09a(52, ~1f)
actor_motion(52, 533, 1, 533, 0, ~-1f)
wait(1.8f)
actor_face(58, 1)
actor_motion(58, 803, 1, 0, ~-1f, ~-1f)
cam_move_pos(45f, 28.75f, 49.9f, ~5f, 1)
actor_motion(52, 157, 1, 533, ~0.4f, ~0.5f)
wait(1f)
cmd_28d(#2, 98, 1, -1, 0f, 0f, 0f)
wait(3f)
actor_face(52, 1)
wait(1.4f)
cmd_2c3(57, ~2f)
fade_out(~1.5f, 0)
actor_unload(0)
actor_unload(-10)
actor_unload(58)
actor_unload(52)
""", [f"actor_unload({s})" for s in SPRITES], [f"prop_unload(#{n})" for n in range(4 + len(SPRITES))], """
cmd_283(0)
cmd_2a3(32)
msg_bank_unload(40, 0)
""")
Path(__file__).with_name("wish_tree.opal").write_text("\n".join(tree) + "\n")


# The baby arrives (same-sex couples). The birth on the baby day (a 6 o'clock event, so on waking) runs
# one of two shared scripts: LG_L000016 for a wife (the bachelorettes and the Witch Princess) and
# LB_L000016 for a husband (the bachelors and the Wizard). Each is replaced by a script that asks your
# gender: an opposite-sex couple gets the game's own scene, untouched; a same-sex couple gets the
# Harvest Goddess bringing the baby home ("arrival" lines), with the game's own naming screen, its
# "how will you raise them" choice and its effects (the child, the crib, the affection, the evening).
# As in the game's scene the day then skips to 8 in the evening; a new event per spouse (EVE, slot 125
# of each block, "any" at home) plays the evening by the crib and gives the book. Staging in the house
# is the Goddess's own birth scene's (from your disc).
EVE = {k: b + 125 for k, b in BLOCK.items()}
for k, no in EVE.items():
    if table_entry(no) != (2, -1, -1) or no in love_cond:
        raise SystemExit(f"love event {no} isn't free")
births = {}
for name, own_flag in (("LG_L000016", 2014), ("LB_L000016", 2013)):
    st = opal.parse(next(files.glob(f"script/**/{name}.opb")).read_bytes())["statements"]
    sets = [s["args"][0] for s in st if s["cmd"] == 0x102]
    need = {0x3C2, 0x30B, 0x30C, 0x3A2, 0x31A, 0x303}
    if sets != [own_flag] or not need <= {s["cmd"] for s in st}:
        raise SystemExit(f"{name} isn't laid out as expected (not the USA disc?)")
    births[name] = (st, own_flag)

A1 = ["cam_pos(14.988f, 2.154f, 6.031f)", "cam_dir(0.58f, 0.219f, 0.784f)"]       # from the side, everyone
A2 = ["cam_pos(15.535f, 1.687f, 3.77f)", "cam_dir(0.991f, 0.127f, 0.048f)"]       # past you, the Goddess
A3 = ["cam_pos(11.9f, 1.8f, 5f)", "cam_dir(-0.72f, 0.2f, 0.7f)", "actor_show?(52)"]  # the two of you (no Goddess)
A1G = A1 + ["actor_hide?(52)"]                                                    # A1, the Goddess back
SHOW = ["actor_hide?(0)", "actor_hide?(-10)", "actor_hide?(52)", "actor_hide?(58)", "actor_hide?(62)"]


def arrival(own_flag):
    return lines(
        ["actor_load(0)", "actor_load(-10)", "actor_load(52)", "actor_load(58)", "actor_load(62)"]
        + [f"motion_load(0, {n})" for n in (0, 141, 161, 182, 184)]
        + [f"motion_load(-10, {n})" for n in (0, 141, 817, 830, 831)]
        + [f"motion_load(52, {n})" for n in (0, 141, 533, 725, 726, 759, 760, 765)]
        + [f"motion_load(58, {n})" for n in (0, 803)]
        + [f"motion_load(62, {n})" for n in (165, 623)]
        + ["prop_load(#0)", "prop_load(#1)", "prop_load(#2)", "cmd_282(24)", "cmd_2a2(32)",
           "msg_bank_load(-1, 0)", "msg_bank_load(40, 1)", "wait_loaded(0)"], """
cmd_2c2(57, ~-1f)
actor_pos(0, 13.835f, 3.383f)
actor_rot(0, 0f, 90.064f, 0f)
actor_pos(-10, 14.3f, 2.5f)
actor_rot(-10, 0f, 90f, 0f)
actor_pos(52, 12.516f, 3.65f)
actor_rot(52, 0f, 272.834f, 0f)
actor_pos(62, 12.5f, 3.7f)
actor_rot(62, 0f, 272.834f, 0f)
cmd_26b(62, 52, 50)
actor_motion(62, 623, 1, 623, 0, ~-1f)
actor_pos(58, 12.7f, 2.6f)
actor_rot(58, 0f, 290f, 0f)
actor_show?(52)
actor_show?(62)
actor_show?(58)
cmd_28a(#0, 0, -1)
cmd_28a(#1, 52, -1)
cmd_28a(#2, -10, -1)
""", A1, ["actor_hide?(0)", "actor_hide?(-10)"], """
fade_in(~1f, 0)
wait(0.6f)
actor_turn_to(-10, 0, ~0.5f, 0)
actor_turn_wait(-10)
actor_face(-10, 2)
actor_motion(-10, 141, 1, 817, ~-1f, ~0.3f)
say(a_wake)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
actor_turn(-10, 0f, 90f, 0f, ~0.5f)
actor_face(-10, 0)
cmd_09b(52, ~0.1f)
cmd_09b(62, ~0.1f)
cmd_09b(58, ~0.1f)
""", SHOW, """
cmd_28d(#1, 831, 1, -1, 0f, 0f, 0f)
sound?(637)
cmd_09a(52, ~1f)
cmd_09a(62, ~1f)
cmd_09a(58, ~1f)
actor_motion(52, 726, 1, 726, 0, ~-1f)
wait(1.2f)
sound?(384)
actor_motion(0, 161, 1, 0, ~-1f, ~-1f)
cmd_28d(#0, 104, 1, -1, 0f, 0f, 0f)
cmd_28d(#2, 104, 1, -1, 0f, 0f, 0f)
wait(1.2f)
cmd_2a5(384)
""", A2, ["actor_show?(0)", "actor_show?(-10)"], """
actor_face(52, 24)
msg(@a_hello, 52, 0, 0, 1, 0)
actor_motion(52, 759, 1, 0, ~-1f, ~-1f)
actor_motion_wait?(52)
actor_motion(52, 760, 1, 0, ~-1f, ~-1f)
fade_out(~1f, 0)
""", A1, SHOW, """
actor_face(52, 24)
actor_motion(0, 184, 0, 0, 0, ~-1f)
cmd_26b(62, 0, 50)
actor_pos(-10, 13.7f, 2.35f)
actor_rot(-10, 0f, 10f, 0f)
fade_in(~1f, 0)
actor_face(0, 4)
actor_motion(62, 165, 1, 623, ~-1f, ~-1f)
wait(0.8f)
actor_motion(0, 182, 1, 184, ~0.2f, ~0.2f)
actor_face(0, 1)
actor_motion(52, 141, 1, 0, ~-1f, ~-1f)
msg(@a_yours, 52, 0, 0, 1, 0)
actor_motion(52, 0, 1, 0, ~0.3f, ~-1f)
""", A3, """
actor_face(-10, 1)
actor_motion(-10, 830, 1, 817, ~-1f, ~0.3f)
say(a_hands)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
""", A1G, """
actor_face(52, 0)
actor_motion(52, 533, 1, 0, ~1f, ~-1f)
msg(@a_name, 52, 0, 0, 1, 0)
actor_motion(52, 0, 1, 0, ~1f, ~-1f)
cmd_3c2(2, -16)
set_chara_var(62, 7, #1)
""", A3, """
actor_face(-10, 1)
actor_motion(-10, 141, 1, 817, ~-1f, ~0.3f)
say(a_named)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
""", A1G, """
actor_motion(52, 141, 1, 533, ~-1f, ~1f)
msg(@a_raise, 52, 0, 0, 1, 0)
actor_motion(52, 0, 1, 0, ~1f, ~-1f)
choice(@a_question, @a_answers, 0, -1f)
!cmd_008(0, 0, #0)
!cmd_00b(energy)
!cmd_00c(gentle)
energy:
cmd_30b(62, 0, 1)
""", A3, """
actor_face(-10, 1)
actor_motion(-10, 831, 1, 817, ~-1f, ~0.3f)
say(a_energy)
!goto(raised)
gentle:
cmd_30b(62, 3, 1)
""", A3, """
actor_face(-10, 1)
actor_motion(-10, 830, 1, 817, ~-1f, ~0.3f)
say(a_gentle)
raised:
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
""", A1G, """
actor_face(0, 1)
actor_motion(0, 182, 1, 184, ~0.2f, ~0.2f)
actor_motion(52, 765, 1, 533, ~-1f, ~1f)
msg(@a_crib, 52, 0, 0, 1, 0)
actor_motion(52, 725, 1, 0, ~1f, ~-1f)
cmd_28d(#1, 831, 1, -1, 0f, 0f, 0f)
sound?(637)
cmd_09b(52, ~3f)
wait(2f)
actor_show?(52)
actor_face(58, 1)
actor_motion(58, 803, 1, 0, ~-1f, ~-1f)
msg(@a_finn, 58, 2, 0, 1, 0)
actor_motion(58, 0, 1, 0, ~0.3f, ~-1f)
""", A3, """
actor_face(-10, 2)
actor_motion(-10, 831, 1, 817, ~-1f, ~0.3f)
say(a_to_do)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
wait(0.6f)
fade_out(~1f, 0)
""", f"""
add_chara_var(-10, 1, #100)
set_chara_var(62, 0, #1)
cmd_3a2(7, #0)
cmd_31a(0)
cmd_307(20, 0, 0)
set_flag({own_flag}, #1)
set_flag(@arrival_eve, #1)
cmd_2c3(57, ~2f)
actor_unload(0)
actor_unload(-10)
actor_unload(52)
actor_unload(58)
actor_unload(62)
prop_unload(#0)
prop_unload(#1)
prop_unload(#2)
cmd_283(0)
cmd_2a3(32)
msg_bank_unload(40, 1)
msg_bank_unload(-1, 0)
cmd_303(0)
player_pos_after?(14.5f, 3f)
player_rot_after?(0f, 0f, 0f)
""")


for name, (st, own_flag) in births.items():
    girl = name.startswith("LG")       # a wife: same-sex if you're female
    script = (["// The birth (LG/LB_L000016), made by make.py from your disc's own script: see make.py",
               "cmd_123(2, 35)", "!cmd_008(0, 2, #0)",
               f"!cmd_00b({'vanilla' if girl else 'arrival'})", f"!cmd_00c({'arrival' if girl else 'vanilla'})",
               "vanilla:"] + disc(name, 0, len(st), "v", "done") + ["!goto(done)", "arrival:"] + arrival(own_flag)
              + ["done:", "wait(0f)"])
    Path(__file__).with_name(f"birth_{name[1].lower()}.opal").write_text("\n".join(script) + "\n")

eve = lines("// The baby's first evening (same-sex couples), made by make.py: see make.py",
            ["actor_load(0)", "actor_load(-10)", "actor_load(62)"]
            + [f"motion_load(0, {n})" for n in (0, 141)]
            + [f"motion_load(-10, {n})" for n in (0, 182, 184)]
            + ["motion_load(62, 609)"]
            + ["prop_load(#0)", "msg_bank_load(-1, 0)", "msg_bank_load(40, 1)", "wait_loaded(0)"], """
set_flag(@arrival_eve, #0)
actor_pos(0, 14.75f, 2.8f)
actor_rot(0, 0f, 65f, 0f)
actor_pos(-10, 13.6f, 3f)
actor_rot(-10, 0f, 325f, 0f)
actor_motion(-10, 184, 0, 0, 0, ~-1f)
actor_pos(62, 13.6f, 3f)
actor_motion(62, 609, 0, 0, 0, ~-1f)
cmd_26b(62, -10, 50)
cmd_28a(#0, -10, -1)
cam_pos(14.05f, 1.75f, 5.3f)
cam_dir(0f, 0.2f, 0.98f)
actor_hide?(0)
actor_hide?(-10)
actor_hide?(62)
actor_face(0, 1)
fade_in(~1f, 0)
cam_move_pos(13.95f, 1.6f, 4.7f, ~6f, 1)
wait(0.6f)
actor_face(-10, 1)
say(a_evening)
cmd_28d(#0, 97, 1, -1, 0f, 0f, 0f)
wait(1.5f)
cmd_0e4(~1f, 0, 255)
wait(1f)
sys_msg(-303)
fade_out(~0.3f, 0)
cmd_0e5(~-1f, 0, 255)
cmd_30c(27)
actor_unload(0)
actor_unload(-10)
actor_unload(62)
prop_unload(#0)
msg_bank_unload(40, 1)
msg_bank_unload(-1, 0)
""")
Path(__file__).with_name("arrival_eve.opal").write_text("\n".join(eve) + "\n")


# The second child (same-sex couples), once the first has grown up: the game's second "want kids?" talk
# (LC_L000029) and second birth (LG/LB_L000030) are replaced the same way. Your first child comes along to the
# tree, where the Goddess shows herself this time, and is there when the baby (character 63) comes home. The
# way to the tree, the tree and the evening reuse the first child's events (the mod can't add more event_vars
# entries): their scripts look at the flag second_child and play the second version.
SECOND = wish["use_second_child"] or "--second-child" in sys.argv
if SECOND:
    lc29 = opal.parse(next(files.glob("script/**/LC_L000029.opb")).read_bytes())["statements"]
    second_flag, k = {}, None
    for s in lc29:
        if s["cmd"] == 0x347 and s["args"][0] == 1:
            k = s["args"][1]
        elif s["cmd"] == 0x102 and k is not None and k not in second_flag:
            second_flag[k] = s["args"][0]
    opening = lc29[:60]
    ok = (sorted(second_flag) == sorted(wish_flag) and not any(s["cmd"] in JUMP_ARG for s in opening)
          and lc29[18]["cmd"] == 0xA2 and lc29[19]["cmd"] == 0x23 and lc29[60]["cmd"] == 0xA5)
    if not ok:
        raise SystemExit("LC_L000029 isn't laid out as expected (not the USA disc?)")
    births2 = {}
    for name in ("LG_L000030", "LB_L000030"):
        st = opal.parse(next(files.glob(f"script/**/{name}.opb")).read_bytes())["statements"]
        if [s["args"][0] for s in st if s["cmd"] == 0x102] != [2031]:
            raise SystemExit(f"{name} isn't laid out as expected (not the USA disc?)")
        births2[name] = st
    o2 = (disc("LC_L000029", 0, 19) + ["actor_load(58)", "actor_load(62)", "motion_load(58, 0)", "motion_load(58, 803)",
                     "motion_load(0, 0)", "motion_load(-10, 0)"]
          + [f"motion_load(62, {n})" for n in (0, 141, 166, 979)] + ["prop_load(#2)", "msg_bank_load(40, 1)"]
          + disc("LC_L000029", 19, 20) + ["actor_show?(58)", "actor_show?(62)"] + disc("LC_L000029", 20, 60))   # Finn and your child come in later
    home2 = (["// The second wish talk (LC_L000029), made by make.py from your disc's own script: see make.py",
              "cmd_383(2, 62, 5)", "!cmd_008(0, 2, #4)", "!cmd_00b(grown)", "!cmd_00c(vanilla)",   # a grown first child
              "grown:", "cmd_123(2, 35)"]
             + side_chain("side_", "side0", "side1")
             + ["side0:", "!cmd_008(0, 2, #0)", "!cmd_00b(vanilla)", "!cmd_00c(wish)",
                "side1:", "!cmd_008(0, 2, #0)", "!cmd_00b(wish)", "!cmd_00c(vanilla)",
                "vanilla:"] + disc("LC_L000029", 0, len(lc29), "v", "done") + ["!goto(done)", "wish:"] + o2 + lines("""
say(h_ask)
actor_motion_wait?(-10)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
cam_pos(12.739f, 1.576f, 4.333f)
cam_dir(0.71f, 0.094f, 0.698f)
actor_hide?(0)
actor_face(-10, 1)
actor_motion(-10, 827, 1, 0, ~-1f, ~-1f)
choice(@h_question, @h_answers, 0, -1f)
!cmd_008(0, 0, #0)
!cmd_00b(w_yes)
!cmd_00c(w_no)
w_no:
actor_motion(0, 144, 1, 0, ~-1f, ~-1f)
wait(0.8f)
actor_motion_wait?(-10)
actor_face(-10, 0)
actor_motion(-10, 141, 1, 0, ~-1f, ~-1f)
say(h_not_yet)
sub_chara_var(-10, 1, #50)
!goto(w_end)
w_yes:
cmd_28d(#0, 116, 1, -1, 0f, 0f, 0f)
actor_face(0, 1)
actor_motion(0, 141, 1, 0, ~-1f, ~-1f)
actor_motion_wait?(0)
actor_face(0, 0)
cmd_28d(#1, 97, 1, -1, 0f, 0f, 0f)
cam_pos(12.255f, 1.538f, 3.757f)
cam_dir(0.898f, 0.105f, 0.426f)
actor_show?(0)
actor_face(-10, 1)
actor_motion(-10, 830, 1, 817, ~-1f, ~0.3f)
say(h_yes)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
cam_pos(12.739f, 1.576f, 4.333f)
cam_dir(0.71f, 0.094f, 0.698f)
actor_hide?(0)
actor_pos(58, 12.8f, 2.85f)
actor_rot(58, 0f, 60f, 0f)
wait(0.3f)
cmd_28b(#0, 58, 0)
actor_hide?(58)
cmd_28d(#0, 116, 1, -1, 0f, 0f, 0f)
actor_motion(58, 803, 1, 0, ~-1f, ~-1f)
actor_turn_to(0, 58, ~0.6f, 0)
cam_move_dir(0.08f, 0.17f, 0.98f, ~0.9f, 1)
wait(1f)
msg(@h_finn, 58, 2, 0, 1, 0)
actor_motion(58, 0, 1, 0, ~0.3f, ~-1f)
actor_face(0, 1)
actor_motion(0, 141, 1, 0, ~0.3f, ~-1f)
wait(0.8f)
""", """
actor_pos(62, 7.6f, 4.3f)
actor_rot(62, 0f, 270f, 0f)
cmd_28a(#2, 62, -1)
cam_pos(11.05f, 1.5f, 6.4f)
cam_dir(0.02f, 0.09f, 1f)
actor_hide?(62)
cmd_26e(62, 11.05f, 3.5f, 979, ~1f)
sound?(130)
cmd_28d(#1, 104, 1, -1, 0f, 0f, 0f)
actor_turn_to(0, -10, ~0.6f, 0)
actor_turn_to(-10, 62, ~0.6f, 0)
actor_move_wait(62)
actor_motion(62, 0, 1, 0, ~0.2f, ~-1f)
actor_turn(62, 0f, 325f, 0f, ~0.3f)
actor_turn_to(0, 62, ~0.5f, 0)
actor_face(62, 1)
actor_motion(62, 166, 1, 0, ~0.2f, ~-1f)
msg(@h_child, 62, 0, 0, 1, 0)
actor_motion(62, 0, 1, 0, ~0.3f, ~-1f)
actor_turn(62, 0f, 40f, 0f, ~0.4f)
actor_face(-10, 1)
actor_motion(-10, 830, 1, 817, ~-1f, ~0.3f)
say(h_go)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
cmd_28d(#1, 96, 1, -1, 0f, 0f, 0f)
actor_motion(62, 166, 1, 0, ~0.2f, ~-1f)
wait(1.2f)
set_flag(@second_child, #1)
set_flag(@wish_go, #1)
w_end:
cmd_2c3(-1, ~1f)
fade_out(~1f, 0)
cmd_3a2(6, #0)
actor_unload(0)
actor_unload(-10)
actor_unload(58)
actor_unload(62)
prop_unload(#0)
prop_unload(#1)
prop_unload(#2)
msg_bank_unload(40, 1)
msg_bank_unload(-1, 0)
done:
wait(0f)
"""))
    Path(__file__).with_name("wish2.opal").write_text("\n".join(home2) + "\n")

    TRIO_SHOT = ["cam_pos(49.2f, 28.5f, 49.9f)", "cam_dir(0.965f, 0.14f, 0.2f)"]        # the three of you
    tree2 = lines(
        [f"actor_load({a})" for a in (0, -10, 62, 58, 52, *SPRITES)]
        + [f"motion_load(0, {n})" for n in (0, 21, 141, 156, 161, 876)]
        + [f"motion_load(-10, {n})" for n in (0, 21, 141, 156, 161, 817, 827, 830, 831)]
        + [f"motion_load(62, {n})" for n in (0, 141, 156, 161, 166, 400, 979)]
        + [f"motion_load(52, {n})" for n in (0, 141, 533, 765, 725)]
        + [f"motion_load(58, {n})" for n in (0, 803)]
        + [f"motion_load({s}, 0)" for s in SPRITES]
        + [f"prop_load(#{n})" for n in range(5 + len(SPRITES))]
        + ["cmd_282(24)", "cmd_2a2(32)", "msg_bank_load(40, 0)", "wait_loaded(0)"], """
cmd_2c2(57, ~-1f)
actor_pos(0, 41f, 49.9f)
actor_rot(0, 0f, 270f, 0f)
actor_pos(62, 41.2f, 49.05f)
actor_rot(62, 0f, 270f, 0f)
actor_pos(-10, 41f, 48.2f)
actor_rot(-10, 0f, 270f, 0f)
actor_pos(58, 46.1f, 50.75f)
actor_rot(58, 0f, 250f, 0f)
actor_show?(58)
actor_pos(52, 49.7f, 49f)
actor_rot(52, 0f, 90f, 0f)
actor_show?(52)
""",
        [f"actor_pos({s}, {x}f, {z}f)\nactor_rot({s}, 0f, 90f, 0f)\nactor_show?({s})" for s, (x, z) in SPRITES.items()],
        ["cmd_28a(#0, 0, -1)", "cmd_28a(#1, -10, -1)", "cmd_28a(#2, 52, -1)", "cmd_28a(#3, 58, -1)", "cmd_28a(#4, 62, -1)"]
        + [f"cmd_28a(#{5 + i}, {s}, -1)" for i, s in enumerate(SPRITES)], """
cam_pos(38.2f, 28.9f, 48.95f)
cam_dir(-0.99f, 0.14f, 0f)
actor_hide?(0)
actor_hide?(-10)
actor_hide?(62)
cmd_26e(0, 46f, 49.8f, 21, ~1f)
cmd_26e(62, 46.2f, 49.05f, 979, ~1f)
cmd_26e(-10, 46f, 48.3f, 21, ~1f)
fade_in(~1f, 0)
cam_move_pos(43f, 28.75f, 48.95f, ~4.5f, 1)
actor_move_wait(0)
actor_move_wait(-10)
actor_move_wait(62)
actor_motion(0, 0, 0, 0, ~0.3f, ~-1f)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
actor_motion(62, 0, 0, 0, ~0.3f, ~-1f)
wait(0.4f)
actor_turn_to(-10, 62, ~0.5f, 0)
actor_turn_wait(-10)
actor_motion(-10, 141, 1, 0, ~-1f, ~-1f)
say(r_arrive)
""", TRIO_SHOT, """
actor_rot(62, 0f, 228f, 0f)
actor_face(62, 4)
cmd_28d(#4, 104, 1, -1, 0f, 0f, 0f)
actor_motion(62, 161, 1, 0, ~0.2f, ~-1f)
msg(@r_child, 62, 0, 0, 1, 0)
actor_motion(62, 0, 1, 0, ~0.3f, ~-1f)
actor_face(62, 1)
actor_turn(62, 0f, 270f, 0f, ~0.6f)
actor_turn_to(-10, 0, ~0.5f, 0)
actor_turn_to(0, -10, ~0.5f, 0)
actor_turn_wait(-10)
actor_face(-10, 1)
actor_motion(-10, 830, 1, 817, ~-1f, ~0.3f)
say(r_who)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
actor_motion(0, 876, 1, 0, ~-1f, ~-1f)
choice(@r_question, @r_answers, 1, -1f)
actor_motion_wait?(0)
!cmd_008(0, 1, #0)
!cmd_00b(r_is_boy)
!cmd_00c(r_not_boy)
r_is_boy:
cmd_382(63, 0, #0)
actor_motion(-10, 141, 1, 817, ~-1f, ~0.3f)
say(r_boy)
!goto(r_chosen)
r_not_boy:
!cmd_008(0, 1, #1)
!cmd_00b(r_is_girl)
!cmd_00c(r_either)
r_is_girl:
cmd_382(63, 0, #1)
actor_motion(-10, 141, 1, 817, ~-1f, ~0.3f)
say(r_girl)
!goto(r_chosen)
r_either:
actor_motion(-10, 831, 1, 817, ~-1f, ~0.3f)
say(r_you_choose)
cmd_383(2, 62, 0)
!cmd_008(0, 2, #0)
!cmd_00b(r_then_girl)
!cmd_00c(r_then_boy)
r_then_girl:
cmd_382(63, 0, #1)
!goto(r_chosen)
r_then_boy:
cmd_382(63, 0, #0)
r_chosen:
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
actor_face(-10, 0)
actor_turn(0, 0f, 270f, 0f, ~0.6f)
actor_turn(-10, 0f, 270f, 0f, ~0.6f)
actor_turn(62, 0f, 270f, 0f, ~0.6f)
actor_turn_wait(-10)
actor_motion(-10, 141, 1, 0, ~-1f, ~-1f)
say(r_promise)
actor_face(0, 8)
actor_face(-10, 8)
actor_face(62, 8)
actor_motion(0, 156, 1, 156, ~0.4f, ~0.3f)
actor_motion(-10, 156, 1, 156, ~0.4f, ~0.3f)
actor_motion(62, 156, 1, 156, ~0.4f, ~0.3f)
wait(1.8f)
""", TREE_SHOT, """
cam_move_dir(-0.97f, -0.12f, 0.001f, ~3f, 1)
wait(0.8f)
cmd_28d(#0, 116, 1, -1, 0f, 0f, 0f)
cmd_28d(#1, 116, 1, -1, 0f, 0f, 0f)
cmd_28d(#4, 116, 1, -1, 0f, 0f, 0f)
wait(2.4f)
""", [x.replace("flag_", "r_flag_").replace("next_", "r_next_").replace("wished", "r_wished").replace("set_r_flag", "set_flag")
      for x in flag_chain(second_flag)], """
cmd_319(0)
set_flag(@wish_pending, #0)
set_flag(@second_child, #0)
""", GODDESS_SHOT, """
actor_show?(0)
actor_show?(-10)
actor_show?(62)
cmd_09b(52, ~0.1f)
actor_hide?(52)
cmd_28d(#2, 831, 1, -1, 0f, 0f, 0f)
sound?(637)
cmd_09a(52, ~1f)
actor_motion(52, 533, 1, 533, 0, ~-1f)
wait(1.6f)
cmd_103(2, 1574)
!cmd_008(0, 2, #1)
!cmd_00b(r_sprites)
!cmd_00c(r_no_sprites)
r_sprites:
""", [f"actor_hide?({s})\ncmd_28d(#{5 + i}, 116, 1, -1, 0f, 0f, 0f)\nwait(0.25f)" for i, s in enumerate(SPRITES)], """
r_no_sprites:
wait(0.5f)
""", TRIO_SHOT, """
actor_show?(52)
actor_hide?(0)
actor_hide?(-10)
actor_hide?(62)
actor_motion(0, 0, 0, 0, ~0.3f, ~-1f)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
actor_face(0, 4)
actor_face(-10, 4)
actor_face(62, 4)
sound?(130)
cmd_28d(#0, 104, 1, -1, 0f, 0f, 0f)
cmd_28d(#1, 104, 1, -1, 0f, 0f, 0f)
cmd_28d(#4, 104, 1, -1, 0f, 0f, 0f)
actor_motion(62, 166, 1, 0, ~0.2f, ~-1f)
actor_hide?(58)
cmd_28d(#3, 116, 1, -1, 0f, 0f, 0f)
wait(1.4f)
actor_face(0, 1)
actor_face(-10, 1)
actor_face(62, 1)
""", GODDESS_SHOT, """
actor_hide?(52)
actor_show?(0)
actor_show?(-10)
actor_show?(62)
actor_show?(58)
actor_motion(52, 141, 1, 533, ~0.4f, ~0.5f)
msg(@r_goddess, 52, 0, 0, 1, 0)
actor_face(52, 1)
actor_motion(52, 765, 1, 533, ~0.4f, ~0.5f)
msg(@r_grown, 52, 0, 0, 1, 0)
""", TRIO_SHOT, """
actor_show?(52)
actor_hide?(0)
actor_hide?(-10)
actor_hide?(62)
actor_hide?(58)
actor_motion(62, 400, 1, 0, ~0.2f, ~-1f)
msg(@r_wave, 62, 0, 0, 1, 0)
actor_motion(62, 0, 1, 0, ~0.3f, ~-1f)
""", GODDESS_SHOT, """
actor_hide?(52)
actor_show?(0)
actor_show?(-10)
actor_show?(62)
actor_show?(58)
actor_motion(52, 141, 1, 533, ~0.4f, ~0.5f)
msg(@r_answer, 52, 0, 0, 1, 0)
actor_motion(52, 533, 1, 533, ~0.4f, ~-1f)
""", TRIO_SHOT, """
actor_show?(52)
actor_hide?(0)
actor_hide?(-10)
actor_hide?(62)
actor_hide?(58)
actor_face(-10, 1)
actor_motion(-10, 141, 1, 0, ~-1f, ~-1f)
say(r_thanks)
cmd_28d(#1, 96, 1, -1, 0f, 0f, 0f)
wait(0.8f)
""", GODDESS_SHOT, """
actor_hide?(52)
actor_show?(0)
actor_show?(-10)
actor_show?(62)
actor_show?(58)
actor_motion(52, 725, 1, 0, ~0.6f, ~-1f)
cmd_28d(#2, 831, 1, -1, 0f, 0f, 0f)
sound?(637)
cmd_09b(52, ~2f)
wait(1.8f)
actor_show?(52)
""", AWAY_SHOT, """
actor_hide?(0)
actor_hide?(-10)
actor_hide?(62)
actor_hide?(58)
actor_rot(58, 0f, 90f, 0f)
actor_pos(58, 45.6f, 50.6f)
cmd_26e(0, 36f, 49.75f, 21, ~1f)
cmd_26e(62, 36f, 49f, 979, ~1f)
cmd_26e(-10, 36f, 48.25f, 21, ~1f)
cmd_28d(#4, 97, 1, -1, 0f, 0f, 0f)
wait(4f)
cmd_2c3(57, ~2f)
fade_out(~1.5f, 0)
""", [f"actor_unload({a})" for a in (0, -10, 62, 58, 52, *SPRITES)],
        [f"prop_unload(#{n})" for n in range(5 + len(SPRITES))],
        ["cmd_283(0)", "cmd_2a3(32)", "msg_bank_unload(40, 0)"])

    H1 = ["cam_pos(14.988f, 2.154f, 6.031f)", "cam_dir(0.58f, 0.219f, 0.784f)"]         # everyone, from the side
    H2 = ["cam_pos(15.535f, 1.687f, 3.77f)", "cam_dir(0.991f, 0.127f, 0.048f)",         # the Goddess
          "actor_show?(0)", "actor_show?(-10)", "actor_show?(62)"]
    H3 = ["cam_pos(11.7f, 1.75f, 5.3f)", "cam_dir(-0.72f, 0.2f, 0.7f)", "actor_show?(52)",   # the family
          "actor_pos(62, 14.05f, 4.15f)", "actor_rot(62, 0f, 95f, 0f)"]
    ALL = [f"actor_hide?({a})" for a in (0, -10, 52, 58, 62, 63)]
    H1G = H1 + ["actor_hide?(52)", "actor_pos(62, 14.5f, 3f)", "actor_rot(62, 0f, 75f, 0f)"]

    arrival2 = lines(
        [f"actor_load({a})" for a in (0, -10, 52, 58, 62, 63)]
        + [f"motion_load(0, {n})" for n in (0, 141, 161, 182, 184)]
        + [f"motion_load(-10, {n})" for n in (0, 141, 817, 830, 831)]
        + [f"motion_load(52, {n})" for n in (0, 141, 533, 725, 726, 759, 760, 765)]
        + [f"motion_load(58, {n})" for n in (0, 803)]
        + [f"motion_load(62, {n})" for n in (0, 141, 166, 979)]
        + [f"motion_load(63, {n})" for n in (165, 623)]
        + ["prop_load(#0)", "prop_load(#1)", "prop_load(#2)", "prop_load(#3)", "cmd_282(24)", "cmd_2a2(32)",
           "msg_bank_load(-1, 0)", "msg_bank_load(40, 1)", "wait_loaded(0)"], """
cmd_2c2(57, ~-1f)
actor_pos(0, 13.835f, 3.383f)
actor_rot(0, 0f, 90.064f, 0f)
actor_pos(-10, 14.3f, 2.5f)
actor_rot(-10, 0f, 90f, 0f)
actor_pos(62, 12.9f, 4.05f)
actor_rot(62, 0f, 90f, 0f)
actor_pos(52, 12.516f, 3.65f)
actor_rot(52, 0f, 272.834f, 0f)
actor_pos(63, 12.5f, 3.7f)
actor_rot(63, 0f, 272.834f, 0f)
cmd_26b(63, 52, 50)
actor_motion(63, 623, 1, 623, 0, ~-1f)
actor_pos(58, 12.7f, 2.6f)
actor_rot(58, 0f, 290f, 0f)
actor_show?(52)
actor_show?(63)
actor_show?(58)
cmd_28a(#0, 0, -1)
cmd_28a(#1, 52, -1)
cmd_28a(#2, -10, -1)
cmd_28a(#3, 62, -1)
""", H1, """
actor_hide?(0)
actor_hide?(-10)
actor_hide?(62)
fade_in(~1f, 0)
wait(0.6f)
actor_turn_to(-10, 0, ~0.5f, 0)
actor_turn_wait(-10)
actor_face(-10, 1)
actor_motion(-10, 141, 1, 817, ~-1f, ~0.3f)
say(b_wake)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
actor_turn(-10, 0f, 90f, 0f, ~0.5f)
actor_face(62, 4)
cmd_28d(#3, 104, 1, -1, 0f, 0f, 0f)
actor_turn(62, 0f, 315f, 0f, ~0.3f)
actor_turn_wait(62)
actor_motion(62, 166, 1, 0, ~0.2f, ~-1f)
msg(@b_look, 62, 0, 0, 1, 0)
cmd_26e(62, 14.55f, 3.95f, 979, ~1f)
actor_move_wait(62)
cmd_26e(62, 14.6f, 3f, 979, ~1f)
actor_move_wait(62)
actor_motion(62, 0, 1, 0, ~0.2f, ~-1f)
actor_turn(62, 0f, 75f, 0f, ~0.3f)
cmd_09b(52, ~0.1f)
cmd_09b(63, ~0.1f)
cmd_09b(58, ~0.1f)
""", ALL, """
cmd_28d(#1, 831, 1, -1, 0f, 0f, 0f)
sound?(637)
cmd_09a(52, ~1f)
cmd_09a(63, ~1f)
cmd_09a(58, ~1f)
actor_motion(52, 726, 1, 726, 0, ~-1f)
wait(1.2f)
actor_face(62, 1)
actor_motion(62, 166, 1, 0, ~0.2f, ~-1f)
cmd_28d(#0, 116, 1, -1, 0f, 0f, 0f)
cmd_28d(#2, 116, 1, -1, 0f, 0f, 0f)
cmd_28d(#3, 116, 1, -1, 0f, 0f, 0f)
wait(1.2f)
""", H2, """
actor_face(52, 24)
msg(@b_hello, 52, 0, 0, 1, 0)
actor_motion(52, 759, 1, 0, ~-1f, ~-1f)
actor_motion_wait?(52)
actor_motion(52, 760, 1, 0, ~-1f, ~-1f)
fade_out(~1f, 0)
""", H1, ALL, """
actor_face(52, 24)
actor_motion(0, 184, 0, 0, 0, ~-1f)
cmd_26b(63, 0, 50)
actor_pos(-10, 13.7f, 2.35f)
actor_rot(-10, 0f, 10f, 0f)
actor_motion(62, 0, 1, 0, 0, ~-1f)
actor_pos(62, 14.5f, 3f)
actor_rot(62, 0f, 75f, 0f)
fade_in(~1f, 0)
actor_face(0, 4)
actor_motion(63, 165, 1, 623, ~-1f, ~-1f)
wait(0.8f)
actor_motion(0, 182, 1, 184, ~0.2f, ~0.2f)
actor_face(0, 1)
actor_motion(52, 141, 1, 0, ~-1f, ~-1f)
msg(@b_yours, 52, 0, 0, 1, 0)
actor_motion(52, 0, 1, 0, ~0.3f, ~-1f)
""", H3, """
actor_face(-10, 1)
actor_motion(-10, 830, 1, 817, ~-1f, ~0.3f)
say(b_hands)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
actor_motion(62, 141, 1, 0, ~0.2f, ~-1f)
msg(@b_child, 62, 0, 0, 1, 0)
actor_motion(62, 0, 1, 0, ~0.3f, ~-1f)
""", H1G, """
actor_face(52, 0)
actor_motion(52, 533, 1, 0, ~1f, ~-1f)
msg(@b_name, 52, 0, 0, 1, 0)
actor_motion(52, 0, 1, 0, ~1f, ~-1f)
cmd_3c2(2, -16)
set_chara_var(63, 7, #1)
""", H3, """
actor_face(-10, 1)
actor_motion(-10, 141, 1, 817, ~-1f, ~0.3f)
say(b_named)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
""", H1G, """
actor_motion(52, 141, 1, 533, ~-1f, ~1f)
msg(@b_raise, 52, 0, 0, 1, 0)
actor_motion(52, 0, 1, 0, ~1f, ~-1f)
choice(@b_question, @b_answers, 0, -1f)
!cmd_008(0, 0, #0)
!cmd_00b(b_is_energy)
!cmd_00c(b_is_gentle)
b_is_energy:
cmd_30b(63, 0, 1)
""", H3, """
actor_face(-10, 1)
actor_motion(-10, 831, 1, 817, ~-1f, ~0.3f)
say(b_energy)
!goto(b_raised)
b_is_gentle:
cmd_30b(63, 3, 1)
""", H3, """
actor_face(-10, 1)
actor_motion(-10, 830, 1, 817, ~-1f, ~0.3f)
say(b_gentle)
b_raised:
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
""", H1G, """
actor_face(0, 1)
actor_motion(0, 182, 1, 184, ~0.2f, ~0.2f)
actor_motion(52, 765, 1, 533, ~-1f, ~1f)
msg(@b_crib, 52, 0, 0, 1, 0)
actor_motion(62, 166, 1, 0, ~0.2f, ~-1f)
msg(@b_promise, 62, 0, 0, 1, 0)
actor_motion(62, 0, 1, 0, ~0.3f, ~-1f)
actor_motion(52, 725, 1, 0, ~1f, ~-1f)
cmd_28d(#1, 831, 1, -1, 0f, 0f, 0f)
sound?(637)
cmd_09b(52, ~3f)
wait(2f)
actor_show?(52)
actor_face(58, 1)
actor_motion(58, 803, 1, 0, ~-1f, ~-1f)
msg(@b_finn, 58, 2, 0, 1, 0)
actor_motion(58, 0, 1, 0, ~0.3f, ~-1f)
cmd_28e(#1)
""", H3, """
actor_face(-10, 1)
actor_motion(-10, 831, 1, 817, ~-1f, ~0.3f)
say(b_to_do)
actor_motion(-10, 0, 0, 0, ~0.3f, ~-1f)
wait(0.6f)
fade_out(~1f, 0)
add_chara_var(-10, 1, #100)
set_chara_var(63, 0, #1)
cmd_3a2(7, #0)
cmd_31a(0)
cmd_307(20, 0, 0)
set_flag(2031, #1)
set_flag(@second_child, #1)
set_flag(@arrival_eve, #1)
cmd_2c3(57, ~2f)
""", [f"actor_unload({a})" for a in (0, -10, 52, 58, 62, 63)], [f"prop_unload(#{n})" for n in range(4)], """
cmd_283(0)
cmd_2a3(32)
msg_bank_unload(40, 1)
msg_bank_unload(-1, 0)
cmd_303(0)
player_pos_after?(14.5f, 3f)
player_rot_after?(0f, 0f, 0f)
""")
    for name, st in births2.items():
        girl = name.startswith("LG")
        script = (["// The second birth (LG/LB_L000030), made by make.py from your disc's own script: see make.py",
                   "cmd_123(2, 35)", "!cmd_008(0, 2, #0)",
                   f"!cmd_00b({'vanilla' if girl else 'arrival'})", f"!cmd_00c({'arrival' if girl else 'vanilla'})",
                   "vanilla:"] + disc(name, 0, len(st), "v", "done") + ["!goto(done)", "arrival:"] + arrival2
                  + ["done:", "wait(0f)"])
        Path(__file__).with_name(f"birth2_{name[1].lower()}.opal").write_text("\n".join(script) + "\n")

    eve2 = lines([f"actor_load({a})" for a in (0, -10, 62, 63)]
                 + [f"motion_load(0, {n})" for n in (0, 141)] + [f"motion_load(-10, {n})" for n in (0, 182, 184)]
                 + [f"motion_load(62, {n})" for n in (0, 141, 147)] + ["motion_load(63, 609)"]
                 + ["prop_load(#0)", "prop_load(#1)", "msg_bank_load(40, 1)", "wait_loaded(0)"], """
set_flag(@arrival_eve, #0)
set_flag(@second_child, #0)
actor_pos(0, 14.85f, 2.8f)
actor_rot(0, 0f, 60f, 0f)
actor_pos(-10, 13.5f, 2.9f)
actor_rot(-10, 0f, 325f, 0f)
actor_motion(-10, 184, 0, 0, 0, ~-1f)
actor_pos(63, 13.5f, 2.9f)
actor_motion(63, 609, 0, 0, 0, ~-1f)
cmd_26b(63, -10, 50)
actor_pos(62, 14.3f, 3.35f)
actor_rot(62, 0f, 60f, 0f)
cmd_28a(#0, -10, -1)
cmd_28a(#1, 62, -1)
cam_pos(14.1f, 1.7f, 5.9f)
cam_dir(0f, 0.17f, 0.98f)
actor_hide?(0)
actor_hide?(-10)
actor_hide?(62)
actor_hide?(63)
actor_face(0, 1)
actor_face(62, 1)
fade_in(~1f, 0)
cam_move_pos(14.1f, 1.55f, 5.2f, ~7f, 1)
wait(0.6f)
actor_motion(62, 141, 1, 0, ~0.2f, ~-1f)
msg(@b_song, 62, 0, 0, 1, 0)
actor_motion(62, 0, 1, 0, ~0.3f, ~-1f)
actor_face(-10, 1)
say(b_evening)
cmd_28d(#0, 97, 1, -1, 0f, 0f, 0f)
cmd_28d(#1, 96, 1, -1, 0f, 0f, 0f)
wait(1.8f)
fade_out(~1.2f, 0)
""", [f"actor_unload({a})" for a in (0, -10, 62, 63)], ["prop_unload(#0)", "prop_unload(#1)", "msg_bank_unload(40, 1)"])

    def either(first, second):
        """One event's script for both children: the second version while the flag second_child is set."""
        return ([first[0], "cmd_103(2, @second_child)", "!cmd_008(0, 2, #1)", "!cmd_00b(second_time)",
                 "!cmd_00c(first_time)", "first_time:"] + first[1:]
                + ["!goto(both_end)", "second_time:"] + second + ["both_end:", "wait(0f)"])

    Path(__file__).with_name("wish_tree.opal").write_text("\n".join(either(tree, tree2)) + "\n")
    Path(__file__).with_name("arrival_eve.opal").write_text("\n".join(either(eve, eve2)) + "\n")


def choice_text(question, answers):
    return f"{question}\n", "".join(f"{a}\n" for a in answers)


wish_msgs = {}
for prefix, part in PARTS.items():
    if part.endswith("2") and not SECOND:
        continue
    prefix += "_"
    for key, boxes in wish[part].items():
        if key == "question":
            q, a = choice_text(boxes, wish[part]["answers"])
            wish_msgs[prefix + "question"], wish_msgs[prefix + "answers"] = q, a
        elif key != "answers":
            wish_msgs[prefix + key] = message(boxes)
for k, own in OWN.items():
    for key, boxes in own.items():
        part, name = key.split(".")
        if name not in wish[part] or int(k) not in BLOCK:
            raise SystemExit(f"wish_lines.json: spouse {k} has a line {key} no scene says")
        prefix = next(p for p, x in PARTS.items() if x == part)
        if SECOND or not part.endswith("2"):
            wish_msgs[f"{prefix}_{name}_{k}"] = message(boxes)
goddess_female = {k: {"female": message(v)} for k, v in wish["goddess_female"].items()}
gdss = {m["id"]: m["text"] for m in mpc.parse((files / "msglang/eng/male/loveGdss.mpc").read_bytes())["messages"]}
if not all(int(k) in gdss and "like you" in gdss[int(k)] for k in ("18388", "18396")):
    raise SystemExit("loveGdss.mpc isn't laid out as expected")
tree_events = {str(no): {"script": "wish_tree.opal",
                         "trigger": {"type": "map", "nowMapCtg": 0, "nowMapId": 5},
                         "conditions": [{"flag": "@wish_pending", "is": 1}, {"world": SPOUSE, "is": k}]}
               for k, no in TREE.items()}
# Part 2 at home, the way to the tree: a separate event, as soon as you're back in control after
# the morning talk ("any" trigger at home), because a 6 o'clock event that moves you outdoors leaves the
# map unlit (the game's own 6 o'clock events only ever move you home)
tree_events |= {str(no): {"script": "wish_go.opal",
                          "trigger": {"type": "any", "mapCtg": 1, "mapId": 0},
                          "conditions": [{"flag": "@wish_go", "is": 1}, {"world": SPOUSE, "is": k}]}
                for k, no in GO_ON.items()}
tree_events |= {str(no): {"script": "arrival_eve.opal",
                          "trigger": {"type": "any", "mapCtg": 1, "mapId": 0},
                          "conditions": [{"flag": "@arrival_eve", "is": 1}, {"world": SPOUSE, "is": k}]}
                for k, no in EVE.items()}
tree_vars = {"loveW": {}, "loveM": {}}
for k in TREE:
    for no in (TREE[k], GO_ON[k]):
        tree_vars["loveW" if k in SIDE0 else "loveM"][str(no)] = {"chara0": k, "msgPack": 40,
                                                                 "msg0_0": f"{TAGS[k]}_L000015"}
for name in ("varSet_loveM.db", "varSet_loveW.db"):           # the evening: the birth's own messages
    for blk in evt_db.parse((files / "event" / name).read_bytes())["blocks"]:
        for k, b in BLOCK.items():
            if int(evt_db.get(blk, "evtNo")) == b + 22:
                tree_vars[name[7:-3]][str(EVE[k])] = {"chara0": k, "msgPack": int(evt_db.get(blk, "msgPack")),
                                                     "msg0_0": evt_db.get(blk, "msg0_0")}
if len(tree_vars["loveW"]) + len(tree_vars["loveM"]) != 3 * len(BLOCK):
    raise SystemExit("the birth events' varSet entries aren't laid out as expected")

mod = {
    "name": "Same-sex romance",
    "priority": 50,
    "description": "Every bachelor and bachelorette, the Harvest Goddess, Witch Princess, Harvest King and "
                   "Wizard included, can be romanced by either player: their love events and romantic talk "
                   "(and for the regular sixteen, the menu listing and calendar marker) no longer depend on "
                   "your gender. "
                   "Proposing and the wedding work (tried with Renee); in the native port romance.lua also gives you "
                   "the moves of your part at the wedding (the groom's or the bride's) and places the two of "
                   "you side by side for the photo. At 5 hearts a candidate of your own "
                   "gender visits to say they like someone (they don't say who) and asks for advice: "
                   "'Go for it!' ends their love events and lets their rival marriage go ahead; 'I don't "
                   "think so...' and 'I hope it's me...' keep your romance open and stop the rival "
                   "marriage (the last one with a little extra affection). A same-sex couple's "
                   "'want kids?' morning talk leads to a wish "
                   "the two of you make at the Goddess Tree, on Finn's suggestion; the Harvest Goddess hears it, "
                   "and on the baby day she brings the baby home. Later the three of you can wish for a second child. Made by make.py.",
    "event_triggers": {"love": {"edit": [{"match": {"evtNo": events}, "remove": ["attr"]}]},
                       "sub": {"edit": [{"match": {"evtNo": romance_sub}, "remove": ["attr"]}]}},
    "event_conditions": {"sub": conditions_sub, "love": conditions_love},
    "flags": ["wish_pending", "wish_go", "arrival_eve"] + ["second_child"] * SECOND,
    "scripts": {"SC_S001213": "visit.opal", "LC_L000015": "wish.opal",
                "LG_L000016": "birth_g.opal", "LB_L000016": "birth_b.opal"}
               | ({"LC_L000029": "wish2.opal", "LG_L000030": "birth2_g.opal", "LB_L000030": "birth2_b.opal"} if SECOND else {}),
    "events": tree_events,
    "event_vars": tree_vars,
    "messages": {"sub12.mpc": visit_msgs, "loveChild.mpc": wish_msgs, "loveGdss.mpc": goddess_female},
    "code": code,
    "script": "romance.lua",
}
out = Path(__file__).with_name("mod.json")
if out.exists() and "enabled" in json.loads(out.read_text()):   # keep it switched on or off as it was
    mod = {"enabled": json.loads(out.read_text())["enabled"], **mod}
out.write_text(json.dumps(mod, indent=1) + "\n")
print(f"wrote {out}: {len(events)} love events, {len(romance_sub)} romance sub events, "
      f"{len(rivals)} rival events, {len(code)} code patches")
