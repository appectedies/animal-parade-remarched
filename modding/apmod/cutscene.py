"""Cutscenes made in the mod manager: a cutscene (cutscenes/<id>.json in a mod's folder) becomes an
event script (cutscenes/<id>.opal) and named entries in the mod.json - the event, its flags and its
messages - which the build numbers itself (README: "Named events, flags and messages").

A cutscene:
  id          letters, digits and _ (names the event, its flags "<id>_done" / "<id>_answer" and its
              messages "<id>_m<n>")
  title       for the list
  villager    talk-file number (17 = Hamilton)
  staging     "talk": talk to the villager, wherever you are (the talk camera)
              "house": as you step out of your house; the villager is waiting at the door
  hours       [from, to): only between these hours
  hearts      at least this many hearts with the villager (100 affection each)
  season      "spring" / "summer" / "fall" / "winter", or none
  after       another cutscene's id: only once that one has played
  after_answer   ... and its choice was answered with this answer (1, 2, 3)
  once        plays only once
  steps       a list of {"type": ...}:
    say       {"text", "who": "villager" | "narration"}
    motion    {"who": "villager" | "player", "motion": n}       (apmod/motions.py)
    face      {"who", "face": n}
    effect    {"who", "effect": n}
    turn      {"who"}: turn to face the other one
    wait      {"seconds"}
    give      {"item", "count", "handover": true}   handover: the game's jingle, sparkle and receive motion
    affection {"points"}                             100 = one heart; negative lowers it
    choice    {"question", "answers": [{"text", "steps": [...]}, ...]} (2 or 3 answers)
"""
import copy
import re

# Outside the player's house (the farm), from the game's own scenes there: the player at the door,
# the villager beside them, and a camera that shows both from head to toe above the message window.
HOUSE = {"player": (69.317, 31.946, 30.247), "villager": (67.98, 32.687, 245.836),
         "cam_pos": (70.618, 10.68, 34.741), "cam_dir": (0.586, 0.142, 0.798)}
SLOT = {"villager": 0, "player": 1}          # effect slots
BANK = 9                                     # sub5.mpc, where new messages go
ID = re.compile(r"[A-Za-z_][A-Za-z0-9_]*$")


def new(cid, villager=17, staging="talk"):
    return {"id": cid, "title": cid.replace("_", " ").capitalize(), "villager": villager, "staging": staging,
            "hours": [6, 18], "hearts": 0, "season": None, "after": None, "after_answer": None, "once": True,
            "steps": [{"type": "say", "who": "villager", "text": "Hello, %A%!"}]}


def walk(steps):
    """Every step, choices' answers included."""
    for s in steps:
        yield s
        if s.get("type") == "choice":
            for a in s.get("answers", []):
                yield from walk(a.get("steps", []))


def _f(x):
    return f"{x:g}f"


def _with_wait(text):
    t = text.rstrip("\n")
    return t if t.endswith("%k%") else t + "\n%k%"


def generate(c):
    """(script text, {message name: text}, uses_answer_flag)"""
    cid, v = c["id"], int(c["villager"])
    actor = {"villager": v, "player": 0}
    msgs, lines = {}, []
    counter = {"m": 0, "l": 0}

    def msg(text):
        counter["m"] += 1
        name = f"{cid}_m{counter['m']}"
        msgs[name] = text
        return name

    def label(kind):
        counter["l"] += 1
        return f"{kind}{counter['l']}"

    used_answer = False
    loads = set()
    for s in walk(c["steps"]):
        if s["type"] == "motion":
            loads.add((actor[s.get("who", "villager")], int(s["motion"])))
        if s["type"] == "give" and s.get("handover", True):
            loads.add((0, 166))
    loads.add((v, 0))
    loads.add((0, 0))
    effects = any(s["type"] == "effect" or (s["type"] == "give" and s.get("handover", True))
                  for s in walk(c["steps"]))

    head = [f"// Made with the mod manager's cutscene editor from cutscenes/{cid}.json:",
            "// edit it there (changes made here are replaced the next time it is saved).",
            "actor_load(0)", f"actor_load({v})"]
    head += [f"motion_load({a}, {m})" for a, m in sorted(loads)]
    head += [f"msg_bank_load({BANK}, 0)"]
    if effects:
        head += ["prop_load(#0)", "prop_load(#1)"]
    head += ["wait_loaded(0)"]
    if c.get("staging") == "house":
        px, pz, pr = HOUSE["player"]
        vx, vz, vr = HOUSE["villager"]
        head += [f"actor_pos(0, {_f(px)}, {_f(pz)})", f"actor_rot(0, 0f, {_f(pr)}, 0f)",
                 f"actor_pos({v}, {_f(vx)}, {_f(vz)})", f"actor_rot({v}, 0f, {_f(vr)}, 0f)",
                 "cam_pos(" + ", ".join(_f(x) for x in HOUSE["cam_pos"]) + ")",
                 "cam_dir(" + ", ".join(_f(x) for x in HOUSE["cam_dir"]) + ")",
                 "cmd_2e5(0)", "cmd_2e6(0)", "fade_in(~1f, 0)"]
    else:
        head += [f"cam_talk(0, {v})", "fade_in(~1f, 0)",
                 f"actor_turn_to({v}, 0, ~0.5f, 0)", f"actor_turn_to(0, {v}, ~0.5f, 0)",
                 f"actor_turn_wait({v})", "actor_turn_wait(0)"]
    if effects:
        head += [f"cmd_28b(#0, {v}, 0)", "cmd_28b(#1, 0, 0)"]

    def emit(steps, out):
        nonlocal used_answer
        for s in steps:
            t = s["type"]
            who = s.get("who", "villager")
            if t == "say":
                name = msg(_with_wait(s.get("text", "")))
                out.append(f"sys_msg(@{name})" if who == "narration" else f"msg(@{name}, {v}, 0, 0, 1, 0)")
            elif t == "motion":
                out.append(f"actor_motion({actor[who]}, {int(s['motion'])}, 1, 0, ~-1f, ~-1f)")
            elif t == "face":
                out.append(f"actor_face({actor[who]}, {int(s['face'])})")
            elif t == "effect":
                out.append(f"cmd_28d(#{SLOT[who]}, {int(s['effect'])}, 1, -1, 0f, 0f, 0f)")
            elif t == "turn":
                other = 0 if who == "villager" else v
                out += [f"actor_turn_to({actor[who]}, {other}, ~0.5f, 0)", f"actor_turn_wait({actor[who]})"]
            elif t == "wait":
                out.append(f"wait({float(s.get('seconds', 1)):g}f)")
            elif t == "give":
                item, count = int(s["item"]), int(s.get("count", 1))
                if s.get("handover", True):
                    out += ["sound?(211)", "cmd_28d(#1, 19, 1, -1, 0f, 0f, 0f)",
                            "actor_motion(0, 166, 1, 0, ~-1f, ~-1f)"]
                out.append(f"give_item({item}, {count})")
                got = f"You got {count} %3c%%{item}It%%0c%!" if count > 1 else f"You got %3c%%{item}It%%0c%!"
                out.append(f"sys_msg(@{msg(got + chr(10) + '%k%')})")
                if s.get("handover", True):
                    out.append("actor_motion(0, 0, 1, 0, ~-1f, ~-1f)")
            elif t == "affection":
                p = int(s.get("points", 0))
                if p:
                    out.append(f"{'add' if p > 0 else 'sub'}_chara_var({v}, 1, #{abs(p)})")
            elif t == "choice":
                answers = s.get("answers", [])[:3]
                # (the game's choice questions all end with a line break; without one the choice
                # window crashed the game - seen in a test run, 2026-11-22)
                q = msg(s.get("question", "").rstrip("\n").replace("%k%", "") + "\n")
                a = msg("\n".join(x.get("text", "").replace("\n", " ") for x in answers) + "\n")
                out.append(f"choice(@{q}, @{a}, 0, -1f)")
                out.append("!switch(0)")
                end = label("after_choice")
                arms = [label("answer") for _ in answers]
                for k, arm in enumerate(arms):
                    nxt = label("next")
                    out += [f"!case({k}, {arm})", f"!goto({nxt})", f"{nxt}:"]
                out.append(f"!goto({end})")
                for k, (arm, ans) in enumerate(zip(arms, answers)):
                    out.append(f"{arm}:")
                    used_answer = True
                    out.append(f"set_flag(@{cid}_answer, #{k + 1})")
                    emit(ans.get("steps", []), out)
                    out.append(f"!goto({end})")
                out.append(f"{end}:")
    body = []
    emit(c["steps"], body)
    tail = [f"set_flag(@{cid}_done, #1)", "fade_out(~1f, 0)", "actor_unload(0)", f"actor_unload({v})"]
    if effects:
        tail += ["prop_unload(#0)", "prop_unload(#1)"]
    tail += [f"msg_bank_unload({BANK}, 0)"]
    return "\n".join(head + body + tail) + "\n", msgs, used_answer


def event_entry(c, all_ids=()):
    v = int(c["villager"])
    h0, h1 = (list(c.get("hours") or [0, 24]) + [0, 24])[:2]
    conds = []
    if c.get("staging") == "house":
        trig = {"type": "map", "nowMapCtg": 0, "nowMapId": 0, "preMapCtg": 1, "preMapId": 0}
        if h0 > 0:
            conds.append({"world": "hour", ">=": int(h0)})
        if h1 < 24:
            conds.append({"world": "hour", "<": int(h1)})
    else:
        trig = {"type": "talk", "charaId": v}
        if h0 > 0 or h1 < 24:
            trig.update(timeS=int(h0), timeE=int(h1))
    if c.get("once", True):
        trig["oneShot"] = 1
    if c.get("hearts"):
        conds.append({"chara": v, ">=": int(round(float(c["hearts"]) * 100))})
    if c.get("season"):
        conds.append({"world": "season", "is": c["season"]})
    if c.get("after"):
        conds.append({"flag": f"@{c['after']}_done", "is": 1})
        if c.get("after_answer"):
            conds.append({"flag": f"@{c['after']}_answer", "is": int(c["after_answer"])})
    return {"script": f"cutscenes/{c['id']}.opal", "trigger": trig, "conditions": conds}


def apply(mod_doc, c, script_used_answer, msgs):
    """Put a cutscene's event, flags and messages into a mod.json (replacing its earlier ones)."""
    cid = c["id"]
    remove(mod_doc, cid)
    mod_doc.setdefault("events", {})[cid] = event_entry(c)
    flags = mod_doc.setdefault("flags", [])
    for f in [f"{cid}_done"] + ([f"{cid}_answer"] if script_used_answer else []):
        if f not in flags:
            flags.append(f)
    mod_doc.setdefault("messages", {}).setdefault("sub5.mpc", {}).update(msgs)


def remove(mod_doc, cid):
    (mod_doc.get("events") or {}).pop(cid, None)
    if isinstance(mod_doc.get("flags"), list):
        mod_doc["flags"] = [f for f in mod_doc["flags"] if f not in (f"{cid}_done", f"{cid}_answer")]
    sub5 = (mod_doc.get("messages") or {}).get("sub5.mpc")
    if sub5:
        for k in [k for k in sub5 if re.fullmatch(re.escape(cid) + r"_m\d+", k)]:
            del sub5[k]
    for key in ("events", "flags"):
        if key in mod_doc and not mod_doc[key]:
            del mod_doc[key]
    if "messages" in mod_doc:
        if not mod_doc["messages"].get("sub5.mpc"):
            mod_doc["messages"].pop("sub5.mpc", None)
        if not mod_doc["messages"]:
            del mod_doc["messages"]


def problems(c, known=None):
    """Things that would stop it working: checked like the build checks scripts."""
    out = []
    if not ID.match(c.get("id", "")):
        out.append("The name may only use letters, digits and _ (and not start with a digit).")
    if not c.get("steps"):
        out.append("The cutscene has no steps.")
    for s in walk(c.get("steps", [])):
        if s["type"] == "choice":
            n = len(s.get("answers", []))
            if not 2 <= n <= 3:
                out.append("A choice needs 2 or 3 answers.")
            if not s.get("question", "").strip():
                out.append("A choice has no question.")
        if s["type"] == "say" and not s.get("text", "").strip():
            out.append("A line has no text.")
        if s["type"] == "give" and int(s.get("item", -1)) < 0:
            out.append("A gift has no item.")
    if known is not None and not out:
        from . import opal
        script, _, _ = generate(c)
        text = re.sub(r"@\w+", "1", script)
        try:
            out += opal.check(opal.assemble(text), known)
        except (ValueError, KeyError) as e:
            out.append(f"script: {e}")
    return out
