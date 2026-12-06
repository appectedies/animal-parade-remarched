"""param[_la/<lang>/<gender>]/shop/shop_item/SHOP_ITEM_###.dat — one shop's dialogue and stock.

Layout (all big-endian):
  0x00   "SHOP", u8 tab_count, u8 unk, 9 x u16 header words (word 4 = stock count)
  0x18   10 dialogue lines, 0x104 bytes each: u16 a, u16 b, UTF-16 text (0x100)
  0xA40  stock entries, 0x180 bytes each (see ENTRY_FMT)
  end    0x20 bytes of padding
"""

import struct

from .binutil import read_text, write_text, check_slot, b64, unb64

HEADER = 0x18
MSG_COUNT, MSG_SIZE, MSG_TEXT = 10, 0x104, 0x100
ENTRY, NAME, DESC = 0x180, 0x40, 0x100
COUNT_WORD = 4
SEASONS = {"spring": 1, "summer": 2, "fall": 4, "winter": 8}

# After name + description: price, tab, season mask, unk, id, then 12 condition words.
ENTRY_FMT = ">IBBHI12i"


def seasons_to_list(mask):
    return [name for name, bit in SEASONS.items() if mask & bit]


def seasons_to_mask(value):
    if isinstance(value, int):
        return value
    return sum(SEASONS[s] for s in value)


def parse(buf):
    magic, tabs, unk, *words = struct.unpack_from(">4sBB9H", buf, 0)
    if magic != b"SHOP":
        raise ValueError("not a SHOP file")
    count = words[COUNT_WORD]
    stock_off = HEADER + MSG_COUNT * MSG_SIZE
    padding = buf[stock_off + count * ENTRY:]
    if len(padding) != 0x20:
        raise ValueError("unexpected SHOP file size")

    messages = []
    for i in range(MSG_COUNT):
        o = HEADER + i * MSG_SIZE
        a, b = struct.unpack_from(">HH", buf, o)
        msg = {"a": a, "b": b, "text": read_text(buf, o + 4, MSG_TEXT)}
        if not check_slot(buf, o + 4, MSG_TEXT, msg["text"]):
            msg["_text_slot"] = b64(buf[o + 4:o + 4 + MSG_TEXT])
        messages.append(msg)

    stock = []
    for i in range(count):
        o = stock_off + i * ENTRY
        (lead,) = struct.unpack_from(">I", buf, o)
        price, tab, seasons, unk2, sid, *cond = struct.unpack_from(ENTRY_FMT, buf, o + 4 + NAME + DESC)
        entry = {
            "id": sid,
            "name": read_text(buf, o + 4, NAME),
            "description": read_text(buf, o + 4 + NAME, DESC),
            "price": price,
            "tab": tab,
            "seasons": seasons_to_list(seasons) if seasons & ~15 == 0 else seasons,
            "lead": lead,
            "unk": unk2,
            "conditions": cond,
        }
        if not check_slot(buf, o + 4, NAME, entry["name"]):
            entry["_name_slot"] = b64(buf[o + 4:o + 4 + NAME])
        if not check_slot(buf, o + 4 + NAME, DESC, entry["description"]):
            entry["_description_slot"] = b64(buf[o + 4 + NAME:o + 4 + NAME + DESC])
        stock.append(entry)

    return {
        "format": "apmod/shop",
        "tab_count": tabs,
        "unk": unk,
        "header_words": words,
        "messages": messages,
        "stock": stock,
        "_padding": b64(padding),
    }


def _slot(obj, key, size, what):
    raw = obj.get(f"_{key}_slot")
    if raw is not None:
        raw = unb64(raw)
        if read_text(raw, 0, size) == obj[key]:
            return raw
    return write_text(obj[key], size, what)


def build(doc):
    words = list(doc["header_words"])
    words[COUNT_WORD] = len(doc["stock"])
    out = bytearray(struct.pack(">4sBB9H", b"SHOP", doc["tab_count"], doc["unk"], *words))
    if len(doc["messages"]) != MSG_COUNT:
        raise ValueError(f"a shop needs exactly {MSG_COUNT} dialogue lines")
    for i, m in enumerate(doc["messages"]):
        out += struct.pack(">HH", m["a"], m["b"])
        out += _slot(m, "text", MSG_TEXT, f"message {i}")
    for i, e in enumerate(doc["stock"]):
        if len(e["conditions"]) != 12:
            raise ValueError(f"stock entry {i} needs 12 condition values")
        out += struct.pack(">I", e.get("lead", 0))
        out += _slot(e, "name", NAME, f"stock {i} name")
        out += _slot(e, "description", DESC, f"stock {i} description")
        out += struct.pack(ENTRY_FMT, e["price"], e["tab"], seasons_to_mask(e["seasons"]),
                           e.get("unk", 0), e["id"], *e["conditions"])
    out += unb64(doc["_padding"])
    return bytes(out)
