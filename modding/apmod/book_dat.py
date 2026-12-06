"""param[_la/<lang>/<gender>]/menu/book.dat — the in-game library, including each utensil's recipe list.

Layout (all big-endian):
  0x00    "BOOK", u16 book_count (64), u16 item_pages (223), u16 recipe_slots (343),
          u16 guide_books (26), u16 0, u16 guide_pages (171)
  0x10    books, 0x148 bytes each: u16 index, u16 kind (0 item list, 1 recipes, 2 guide),
          u16 first page (within its kind), u16 page count, title (0x40), description (0x100)
  ....    item_pages x 844-byte pages (crop list, fish list...)       decoded
  ....    recipe_slots x 844-byte recipe pages; unused slots are zero  decoded
  ....    guidebook pages                                              kept as-is

A recipe page: u16 0, u16 dish item, u16 book, u16 recipe number, u16 ingredient line count,
u16 0, title (0x40), subtitle (0x100), utensil text (0x40), 7 ingredient lines (0x40 each).
The recipe number is what shops sell ("Peach Pie Recipe" = its number) and appears to be the
cook.dat recipe index with each dish's quality tiers counted once.

An item-list page: u16 0, u16 item (whose model is shown), u16 0, u16 book, u16 number, u16 0,
title (0x40), subtitle (0x100), info (0x100: "Season: Spring\nDays: 5..."), description (0x100).
Item-list books cover the item pages back to back, in book order. The number is what unlocks the
page: ecp_rgst.dat's item rows map items to it, and the save keeps one byte per number (room for 256).
Numbers mostly follow the page position but needn't: 177 is skipped (Glass, position 177, is 178).
"""

import struct

from .binutil import read_text, write_text, check_slot, b64, unb64

BOOK = 0x148
PAGE = 844
LINES = 7
RECIPE_KIND = 1
# Recipe book index for each cook.dat utensil.
BOOK_FOR_UTENSIL = {"cutting_board": 8, "pot": 9, "frying_pan": 10, "oven": 11, "mixer": 12,
                    "aging_pot": 13, "bonfire": 14, "ice_cream_maker": 15}
TEXT_FIELDS = [("title", 0x0C, 0x40), ("subtitle", 0x4C, 0x100), ("utensil_text", 0x14C, 0x40)] + \
              [(f"line{j}", 0x18C + j * 0x40, 0x40) for j in range(LINES)]


def _parse_page(buf, o):
    zero_a, dish, book, number, lines, zero_b = struct.unpack_from(">6H", buf, o)
    page = {"number": number, "dish": dish, "book": book, "line_count": lines}
    raw_slots = {}
    for key, off, size in TEXT_FIELDS:
        page[key] = read_text(buf, o + off, size)
        if not check_slot(buf, o + off, size, page[key]):
            raw_slots[key] = b64(buf[o + off:o + off + size])
    page["ingredients_text"] = [page.pop(f"line{j}") for j in range(LINES)]
    while page["ingredients_text"] and not page["ingredients_text"][-1]:
        page["ingredients_text"].pop()
    if zero_a or zero_b:
        page["_header_extra"] = [zero_a, zero_b]
    if raw_slots:
        page["_raw_slots"] = raw_slots
    return page


def _build_page(page, book):
    extra = page.get("_header_extra", [0, 0])
    lines = list(page["ingredients_text"])
    if len(lines) > LINES:
        raise ValueError(f"recipe page {page['number']}: at most {LINES} ingredient lines")
    values = {"title": page["title"], "subtitle": page["subtitle"], "utensil_text": page["utensil_text"]}
    values.update({f"line{j}": (lines[j] if j < len(lines) else "") for j in range(LINES)})
    raw = page.get("_raw_slots", {})
    out = bytearray(struct.pack(">6H", extra[0], page["dish"], book, page["number"],
                                page.get("line_count", len(lines)), extra[1]))
    for key, off, size in TEXT_FIELDS:
        if key in raw and read_text(unb64(raw[key]), 0, size) == values[key]:
            out += unb64(raw[key])
        else:
            out += write_text(values[key], size, f"recipe page {page['number']} {key}")
    assert len(out) == PAGE
    return bytes(out)


ITEM_KIND = 0
ITEM_TEXT = [("title", 0x0C, 0x40), ("subtitle", 0x4C, 0x100), ("info", 0x14C, 0x100), ("description", 0x24C, 0x100)]
# Item-list book index by name.
ITEM_BOOKS = {"crops": 0, "flowers": 1, "animals": 2, "animal_products": 3, "fish": 4, "mining": 5,
              "foraged": 6, "other": 7}


def _parse_item_page(buf, o):
    zero_a, item, zero_b, book, number, zero_c = struct.unpack_from(">6H", buf, o)
    page = {"number": number, "item": item, "book": book}
    raw = {}
    for key, off, size in ITEM_TEXT:
        page[key] = read_text(buf, o + off, size)
        if not check_slot(buf, o + off, size, page[key]):
            raw[key] = b64(buf[o + off:o + off + size])
    if zero_a or zero_b or zero_c:
        page["_header_extra"] = [zero_a, zero_b, zero_c]
    if raw:
        page["_raw_slots"] = raw
    return page


def _build_item_page(page, book):
    extra = page.get("_header_extra", [0, 0, 0])
    out = bytearray(struct.pack(">6H", extra[0], page["item"], extra[1], book, page["number"], extra[2]))
    raw = page.get("_raw_slots", {})
    for key, off, size in ITEM_TEXT:
        if key in raw and read_text(unb64(raw[key]), 0, size) == page[key]:
            out += unb64(raw[key])
        else:
            out += write_text(page[key], size, f"item page {page['number']} {key}")
    assert len(out) == PAGE
    return bytes(out)


def parse(buf):
    magic, n_books, n_item, n_recipe, *rest = struct.unpack_from(">4s6H", buf, 0)
    if magic != b"BOOK":
        raise ValueError("not a BOOK file")
    books = []
    for i in range(n_books):
        o = 0x10 + i * BOOK
        idx, kind, first, count = struct.unpack_from(">4H", buf, o)
        b = {"index": idx, "kind": kind, "first": first, "count": count,
             "title": read_text(buf, o + 8, 0x40), "description": read_text(buf, o + 0x48, 0x100)}
        if not (check_slot(buf, o + 8, 0x40, b["title"]) and check_slot(buf, o + 0x48, 0x100, b["description"])):
            b["_raw"] = b64(buf[o + 8:o + BOOK])
        books.append(b)

    item_off = 0x10 + n_books * BOOK
    recipe_off = item_off + n_item * PAGE
    guide_off = recipe_off + n_recipe * PAGE

    # Recipe books must cover the used slots back to back, in book order, with the rest empty.
    nxt = 0
    for b in books:
        if b["kind"] != RECIPE_KIND:
            continue
        if b["first"] != nxt:
            raise ValueError("recipe books aren't stored back to back")
        b["pages"] = []
        for k in range(b["first"], b["first"] + b["count"]):
            page = _parse_page(buf, recipe_off + k * PAGE)
            if page["book"] != b["index"]:
                raise ValueError(f"recipe page {k} says book {page['book']}, expected {b['index']}")
            b["pages"].append(page)
        nxt += b["count"]
    if any(buf[recipe_off + nxt * PAGE:guide_off]):
        raise ValueError("unused recipe page slots aren't empty")
    nxt = 0
    for b in books:
        if b["kind"] != ITEM_KIND:
            continue
        if b["first"] != nxt:
            raise ValueError("item-list books aren't stored back to back")
        b["pages"] = [_parse_item_page(buf, item_off + k * PAGE) for k in range(b["first"], b["first"] + b["count"])]
        nxt += b["count"]
    if nxt != n_item:
        raise ValueError("item-list books don't cover the item pages")
    for b in books:
        if b["kind"] in (RECIPE_KIND, ITEM_KIND):
            del b["first"], b["count"]

    return {
        "format": "apmod/book.dat",
        "header": [n_item, n_recipe] + rest,
        "books": books,
        "_guide_pages": b64(buf[guide_off:]),
    }


def build(doc):
    n_item, n_recipe, *rest = doc["header"]
    books = doc["books"]
    n_item = sum(len(b["pages"]) for b in books if b["kind"] == ITEM_KIND)
    out = bytearray(struct.pack(">4s6H", b"BOOK", len(books), n_item, n_recipe, *rest))
    recipe_pages, item_pages = [], []
    for b in books:
        if b["kind"] == RECIPE_KIND:
            first, count = len(recipe_pages), len(b["pages"])
            recipe_pages += [_build_page(p, b["index"]) for p in b["pages"]]
        elif b["kind"] == ITEM_KIND:
            first, count = len(item_pages), len(b["pages"])
            item_pages += [_build_item_page(p, b["index"]) for p in b["pages"]]
        else:
            first, count = b["first"], b["count"]
        out += struct.pack(">4H", b["index"], b["kind"], first, count)
        if "_raw" in b:
            out += unb64(b["_raw"])
        else:
            out += write_text(b["title"], 0x40, f"book {b['index']} title")
            out += write_text(b["description"], 0x100, f"book {b['index']} description")
    if len(recipe_pages) > n_recipe:
        raise ValueError(f"too many recipe pages: {len(recipe_pages)}, the library holds {n_recipe}")
    out += b"".join(item_pages)
    out += b"".join(recipe_pages) + b"\0" * (PAGE * (n_recipe - len(recipe_pages)))
    out += unb64(doc["_guide_pages"])
    return bytes(out)
