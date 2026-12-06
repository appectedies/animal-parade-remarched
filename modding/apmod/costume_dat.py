"""Clothes: param_la/<lang>/<gender>/menu/costume.dat and costume_text.dat (the copies the game reads;
file 0x3B3D / 0x3B3E through the localized loader; read by main.dol 0x80181C98 / 0x801821BC).

costume.dat: "COS\\0", u32 count (470), then count x 8 s16:
    kind        0 an outfit (player), 1 an outfit (child), 2 an accessory
    who         outfits: 1 the male player, 2 the female player, 3 boy, 4 girl (who 1/2 with kind 0,
                3/4 with kind 1: 0x80181FF4 looks outfits up by (number, who)). Accessories: 0 anyone
                (jewellery made from items), 1-4 as for outfits, -1 none (record 155, "Book")
    accessory   accessories: their number (0-383; what the 9 worn-accessory slots hold, world values
                0x42-0x4A; looked up by 0x80181F74), -1 for outfits
    outfit      outfits: their number within (kind, who) (0-26 player, 0-15 child; world value 0x22
                is the player's, 0x23 says male/female), 0 for accessories
    part        accessories: where it is worn (1-5, 9); 0 for outfits
    value       the price shown, and added up over everything worn (0x8010BC88)
    tab         the wardrobe tab: 0 accessories, 1 outfits, 2 jewellery; -1 never listed
    item        jewellery: the item it is made from (1108-1176), else -1

costume_text.dat: "COST", u32 count, then count x 320 bytes: name (32 UTF-16 characters, 64 bytes)
and description (128 characters, 256 bytes), in the same order.

The clothing shops (014, 041, phone order 057) sell clothes by record number. Owning one is a u32
per record number in the save (0x8010C580: save + 0x679D8), sized for exactly 470 records: the next
save array follows at 0x68130, so records past 469 need the port to move that array.

Their looks (resolve with looks()):
- A player's outfit: param/chara/ChDL_Pc.cd0 ("CD0 ", u32 count 6, then 0xF0-byte bodies: an 8-character
  name, 27 folder numbers, 27 file numbers, 2 words; read by 0x800883C4) gives each outfit number a
  model: the n-th file of the folder (0 = cg/3d/chr/model/PCC, in the file table's order: the sorted
  names; folder bases at main.dol 0x803DCD28). Bodies: 0 male, 1 female (PCC000-026, PCC027-053),
  2 / 3 a second male / female set (PCC121-147, PCC148-174; not yet known when it is used), 4 / 5 Mii
  (one model for all). Body = gender + 2 * type (0x800884EC).
- A child's outfit is a texture set on the child's model, not a model: cg/3d/chr/tex/<BOYA|BOYB|GIRLA|
  GIRLB>/<..>_SM_body_tcNN.tex for outfits 0-7 (summer) and _WI_body_tcNN for 8-15 (winter), NN =
  outfit mod 8 (A/B: the child's two looks). Babies and toddlers (BABY, LITB, LITG) have one body.
- An accessory: param/atc/atc_define.dat ("ATCD", u32 count 384, then 16 bytes per accessory number:
  model, attach point, variant, flag; 0x8007CFDC) -> cg/3d/atc/ATC*.cmp, the model-th file (file
  0x53C + model, sorted), and variant = the texture (style) within it, as furniture's.
"""

import struct

FIELDS = ("kind", "who", "accessory", "outfit", "part", "value", "tab", "item")
REC = 16
NAME_LEN, DESC_LEN = 64, 256
TEXT_REC = NAME_LEN + DESC_LEN
KINDS = {0: "outfit", 1: "child outfit", 2: "accessory"}
WHO = {-1: "none", 0: "anyone", 1: "male player", 2: "female player", 3: "boy", 4: "girl"}
TABS = {-1: "not listed", 0: "accessories", 1: "outfits", 2: "jewellery"}
SAVE_SLOTS = 470    # the save's ownership flags


def _text(raw):
    return raw.decode("utf-16-be", "replace").split("\0")[0]


def _slot(text, size, what):
    b = text.encode("utf-16-be")
    if len(b) > size - 2:
        raise ValueError(f"{what} too long: {len(text)} characters (at most {size // 2 - 1})")
    return b + b"\0" * (size - len(b))


def parse(buf, text_buf=None):
    if buf[:4] != b"COS\0":
        raise ValueError("not a costume.dat")
    n = struct.unpack_from(">I", buf, 4)[0]
    if len(buf) != 8 + REC * n:
        raise ValueError("costume.dat size doesn't match its count")
    clothes = []
    for i in range(n):
        e = {"index": i}
        e.update(zip(FIELDS, struct.unpack_from(">8h", buf, 8 + REC * i)))
        clothes.append(e)
    if text_buf is not None:
        if text_buf[:4] != b"COST" or struct.unpack_from(">I", text_buf, 4)[0] != n \
                or len(text_buf) != 8 + TEXT_REC * n:
            raise ValueError("costume_text.dat doesn't match costume.dat")
        for i, e in enumerate(clothes):
            o = 8 + TEXT_REC * i
            name, desc = text_buf[o:o + NAME_LEN], text_buf[o + NAME_LEN:o + TEXT_REC]
            e["name"], e["description"] = _text(name), _text(desc)
            # the text slots as stored (they can hold leftovers after the end), kept until edited
            e["_name_slot"], e["_description_slot"] = name.hex(), desc.hex()
    return {"format": "apmod/costume.dat", "clothes": clothes}


def build(doc):
    """(costume.dat bytes, costume_text.dat bytes or None when the doc has no text)."""
    clothes = doc["clothes"]
    out = bytearray(b"COS\0" + struct.pack(">I", len(clothes)))
    for e in clothes:
        out += struct.pack(">8h", *(e[f] for f in FIELDS))
    if not all("name" in e for e in clothes):
        return bytes(out), None
    text = bytearray(b"COST" + struct.pack(">I", len(clothes)))
    for e in clothes:
        where = f"clothes {e['index']}"
        text += bytes.fromhex(e["_name_slot"]) if "_name_slot" in e else _slot(e["name"], NAME_LEN, where + " name")
        text += (bytes.fromhex(e["_description_slot"]) if "_description_slot" in e
                 else _slot(e["description"], DESC_LEN, where + " description"))
    return bytes(out), bytes(text)


def atc_define(buf):
    """[(model, attach, variant, flag)] per accessory number."""
    if buf[:4] != b"ATCD":
        raise ValueError("not an atc_define.dat")
    n = struct.unpack_from(">I", buf, 4)[0]
    return [struct.unpack_from(">4i", buf, 8 + 16 * i) for i in range(n)]


def build_atc_define(entries):
    return b"ATCD" + struct.pack(">I", len(entries)) + b"".join(struct.pack(">4i", *e) for e in entries)


ATC_BASE = 0x53C       # file-table entry of accessory model 0 (cg/3d/atc, sorted)
WARDROBE_MAX = 512     # the wardrobe lists at most this many records (0x8018B790's buffer)
HIDDEN = 155           # a record never listed ("Book"): filler for gaps between added records


def outfit_bodies(buf):
    """ChDL_Pc.cd0: [(name, [(folder, number)] x 27)] per player body."""
    if buf[:3] != b"CD0":
        raise ValueError("not a ChDL_Pc.cd0")
    out = []
    for k in range(struct.unpack_from(">I", buf, 4)[0]):
        o = 8 + 0xF0 * k
        name = buf[o:o + 16].decode("utf-16-be", "replace").split("\0")[0]
        folders = struct.unpack_from(">27i", buf, o + 0x10)
        numbers = struct.unpack_from(">27i", buf, o + 0x7C)
        out.append((name, list(zip(folders, numbers))))
    return out


CHILD_LOOKS = {3: ("BOYA", "BOYB"), 4: ("GIRLA", "GIRLB")}


def looks(files_root, doc):
    """{record number: [(file under files/, variant or None)]}: the model or textures each record shows
    (outfits: the main bodies 0/1 and the second set 2/3; children: both looks' texture sets)."""
    from pathlib import Path
    root = Path(files_root)
    chr_ = root / "cg/3d/chr"
    pcc = sorted(p.name for p in (chr_ / "model/PCC").glob("PCC*.cmp"))
    atc = sorted(p.name for p in (root / "cg/3d/atc").glob("ATC*.cmp"))
    bodies = outfit_bodies((root / "param/chara/ChDL_Pc.cd0").read_bytes())
    acc = atc_define((root / "param/atc/atc_define.dat").read_bytes())
    out = {}
    for e in doc["clothes"]:
        i, files = e["index"], []
        if e["kind"] == 0 and e["who"] in (1, 2):
            for body in (e["who"] - 1, e["who"] + 1):
                folder, n = bodies[body][1][e["outfit"]]
                if folder == 0 and 0 <= n < len(pcc):
                    files.append((f"cg/3d/chr/model/PCC/{pcc[n]}", None))
        elif e["kind"] == 1 and e["who"] in CHILD_LOOKS:
            season = "SM" if e["outfit"] < 8 else "WI"
            for look in CHILD_LOOKS[e["who"]]:
                files.append((f"cg/3d/chr/tex/{look}/{look}_{season}_body_tc{e['outfit'] % 8:02d}.tex", None))
        elif e["kind"] == 2 and 0 <= e["accessory"] < len(acc):
            model, _, variant, _ = acc[e["accessory"]]
            if 0 <= model < len(atc):
                files.append((f"cg/3d/atc/{atc[model]}", variant))
        out[i] = files
    return out


class _Dat:
    """costume.dat alone, for apmod verify."""
    @staticmethod
    def parse(buf):
        return parse(buf)

    @staticmethod
    def build(doc):
        return build(doc)[0]


class _Text:
    """costume_text.dat (with a dummy costume.dat of the same count), for apmod verify."""
    @staticmethod
    def parse(buf):
        n = struct.unpack_from(">I", buf, 4)[0]
        return parse(b"COS\0" + struct.pack(">I", n) + bytes(REC * n), buf)

    @staticmethod
    def build(doc):
        return build(doc)[1]


dat, text = _Dat(), _Text()


def label(e):
    who = WHO.get(e["who"], str(e["who"]))
    if e["kind"] == 2:
        what = f"accessory {e['accessory']}, part {e['part']}"
        if e["item"] >= 0:
            what += f", from item {e['item']}"
    else:
        what = f"{KINDS[e['kind']]} {e['outfit']}"
    return f"{who}: {what}, {e['value']} G, tab {TABS.get(e['tab'], e['tab'])}"
