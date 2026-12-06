"""event/*.db, script/*.db, viewer/*.db — the game's plain-text tables (Shift-JIS, CRLF), parsed at runtime.

    {
        class  "trig"
        evtNo  1
        type  "map"
        ...
    }
    .end

Each { } block is a list of `key  value` lines; strings are quoted. Unchanged blocks are written back
byte-for-byte; edited and added blocks are written in the same style.

Triggers (event/trig_main.db, trig_sub.db, trig_love.db; keys from main.dol 0x803DEEC0):
  evtNo       the event (scriptViewer.db names its script, e.g. 1 = M010201, Cain's introduction)
  oneShot     1 = happens once
  attr        "main1"/"main2"/"main3" (story chapter) or "man"/"woman" (player's gender)
  type        "map" (entering nowMapCtg/nowMapId, optionally from preMapCtg/preMapId), "talk" (talking
              to charaId, optionally on mapCtg/mapId), "panel" (panelName), "6clock" (clkType "SLEEP"...),
              "any", "midnight", "dayEnd", "special"
  timeS/timeE hours (-1 = any time); fes festival (0x8012E15C): -2 (default) any day, 0 no festival
              today, a festival number (FESTIVALS) that festival today, -5 one of festivals 1-14,
              -3 none of 1-14, -4 a circus day; fesOfs 0 (the game uses only 0 or nothing) appears to
              keep counting a late festival after midnight; cndExId (+cndExId1/2) extra condition,
              e.g. "itemCollect"; fdOut/fdIn fades; bgm
  Map categories: 0 = outdoor field (param_la/.../field/field.dat, after its dummy first record:
  0 Farmland (your farm), 1 Harmonica Town, 2 Church Grounds, 3 Flute Fields, 4 Garmon Mines,
  5 Goddess Spring, 6 Toucan Island, 8 Mountaintop, 9 Flute Racetrack, 10 Fugue Forest), 1 = interior (param_la/.../ins/ins.pBin: 0 Home, 1 Barn,
  2 Coop, 3 Watermill, 4 Horn Ranch, ... 27 Witch's House). Character ids are the talk-file numbers
  (talk_la/.../NPC_01Rina.tak = 1, Renee).
"""
import re

# param_la/<lang>/<gender>/festival/festival.dat: 284-byte records (season, day, start, end, name,
# time and place texts); the record number is the festival number used by triggers' "fes"
FESTIVALS = {"none": 0, "flower": 1, "animal": 2, "summer": 3, "firefly": 4, "moon": 5, "harvest": 6,
             "harmony_day": 7, "starry_night": 8, "new_years": 9, "circus_spring": 10,
             "circus_summer": 11, "circus_autumn": 12, "circus_winter": 13, "wedding": 14,
             "anniversary": 15, "baby_day": 16, "birthday": 23,
             "any": -5, "not_festival": -3, "circus": -4}
# dates: flower Spring 14, animal Spring 28, summer Summer 17, firefly Summer 7, moon Autumn 14,
# harvest Autumn 27, harmony_day Winter 5, starry_night Winter 11, new_years Winter 28, circus the
# 22nd of each season; seasons have 28 days

ENC = "cp932"


def parse(buf):
    text = buf.decode(ENC)
    blocks, pos = [], 0
    for m in re.finditer(r"\{(.*?)\}\r?\n?", text, re.S):
        fields = []
        for line in m.group(1).replace("\r", "").split("\n"):
            s = line.split("#")[0].strip() if not line.strip().startswith("#") else ""
            if not s:
                continue
            key, _, value = s.partition(" ")
            value = value.strip()
            if value.startswith('"') and value.endswith('"'):
                value = value[1:-1]
            else:
                try:
                    value = int(value)
                except ValueError:
                    try:
                        value = float(value)
                    except ValueError:
                        pass
            fields.append([key, value])
        blocks.append({"fields": fields, "_text": text[m.start():m.end()], "_gap": text[pos:m.start()]})
        pos = m.end()
    return {"format": "apmod/evt_db", "blocks": blocks, "_tail": text[pos:]}


def _value(v):
    if isinstance(v, str):
        return f'"{v}"'
    if isinstance(v, float):
        return f"{v:.1f}" if v == int(v) else repr(v)
    return str(v)


def render(fields, indent="    "):
    return "{\r\n" + "".join(f"{indent}{k}  {_value(v)}\r\n" for k, v in fields) + "}\r\n"


def _original(block):
    """The block's fields as parsed from its own text (to tell whether it was edited)."""
    return parse(block["_text"].encode(ENC))["blocks"][0]["fields"] if "_text" in block else None


def build(doc):
    out = []
    for b in doc["blocks"]:
        out.append(b.get("_gap", ""))
        if "_text" in b and _original(b) == b["fields"]:
            out.append(b["_text"])
        else:
            out.append(render(b["fields"]))
    out.append(doc["_tail"])
    return "".join(out).encode(ENC)


def get(block, key, default=None):
    for k, v in block["fields"]:
        if k == key:
            return v
    return default


def set_field(block, key, value, before=("timeS",)):
    for f in block["fields"]:
        if f[0] == key:
            f[1] = value
            return
    # new keys go before timeS/timeE, where the game's own files keep conditions
    idx = next((i for i, (k, _) in enumerate(block["fields"]) if k in before), len(block["fields"]))
    block["fields"].insert(idx, [key, value])


def remove_field(block, key):
    block["fields"] = [f for f in block["fields"] if f[0] != key]
