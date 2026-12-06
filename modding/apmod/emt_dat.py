"""param/emote/emt.dat - each character's reaction presets ("emotes"). Shared by all languages.

A talk line's second number (the talk file's DAT chunk: s16 chance, s16 emote) picks one of the
speaker's presets; the game plays it while the line shows and resets it afterwards (main.dol: talk
code 0x801D2948 -> 0x800BD790, lookup 0x8008A064; the file is loaded by number, 15020, at 0x80089FE0).

Layout (big-endian): u32 character count (62), u32 presets per character (41), then per character
u32 character number (talk-file numbering: 17 = Hamilton), u32 0, and 41 presets of 5 x s32:
  face    the face (eyes and mouth) to show, -1 = leave as it is
  motion  a motion number as in actor_motion (apmod/motions.py), -1 = none
  effect  an effect number as in cmd_28d (apmod/motions.py), -1 = none
  unused  always -1
  sound   a sound number, -1 = none
"""
import struct

FIELDS = ("face", "motion", "effect", "unused", "sound")


def parse(buf):
    n, per = struct.unpack_from(">2I", buf, 0)
    if 8 + n * (8 + per * 20) != len(buf):
        raise ValueError("unexpected emt.dat size")
    o, chars = 8, []
    for _ in range(n):
        cid, extra = struct.unpack_from(">2i", buf, o)
        o += 8
        presets = [dict(zip(FIELDS, struct.unpack_from(">5i", buf, o + 20 * k))) for k in range(per)]
        o += 20 * per
        chars.append({"chara": cid, "extra": extra, "presets": presets})
    return {"format": "apmod/emt", "per": per, "characters": chars}


def build(doc):
    out = bytearray(struct.pack(">2I", len(doc["characters"]), doc["per"]))
    for c in doc["characters"]:
        out += struct.pack(">2i", c["chara"], c.get("extra", 0))
        if len(c["presets"]) != doc["per"]:
            raise ValueError(f"character {c['chara']}: needs {doc['per']} presets")
        for p in c["presets"]:
            out += struct.pack(">5i", *(p.get(f, -1) for f in FIELDS))
    return bytes(out)


def presets_of(doc, chara):
    for c in doc["characters"]:
        if c["chara"] == chara:
            return c["presets"]
    return None
