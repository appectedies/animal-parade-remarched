"""Recipe-book pages (book.dat) and which dishes teach them (ecp_rgst.dat), as a mod leaves them.

A page is found by recipe number. A recipe's number is the one cooking its dish teaches: the
game's registration table (plus the mod's pages and "recipe_dishes"); a free recipe slot's
number is the slot minus 24 (README).
"""

import copy

from apmod import book_dat, ecp_dat
from apmod.book_dat import BOOK_FOR_UTENSIL

UTENSIL_FOR_BOOK = {v: k for k, v in BOOK_FOR_UTENSIL.items()}
FREE_SLOTS = list(range(265, 282)) + list(range(297, 317)) + list(range(346, 366))
LINE_MAX = 0x40 // 2 - 1      # 31 characters per title / ingredient line
SUB_MAX = 0x100 // 2 - 1
MAX_LINES = book_dat.LINES


def load_base(root):
    book = book_dat.parse((root / "menu/book.dat").read_bytes())
    ecp = ecp_dat.parse((root / "menu/ecp_rgst.dat").read_bytes())
    pages = {}
    for b in book["books"]:
        if b["kind"] == book_dat.RECIPE_KIND:
            for p in b["pages"]:
                pages[p["number"]] = p
    defaults = {b["index"]: (b["pages"][0]["utensil_text"] if b["pages"] else "")
                for b in book["books"] if b["kind"] == book_dat.RECIPE_KIND}
    return pages, {dish: num for num, dish in ecp["recipe_rows"]}, defaults


def _page_from_mod(p):
    book = BOOK_FOR_UTENSIL.get(p["book"], p["book"])
    return {"number": p["number"], "dish": p["dish"], "book": book, "title": p["title"],
            "subtitle": p.get("subtitle", p["title"] + " Recipe"), "utensil_text": p.get("utensil_text"),
            "ingredients_text": list(p["ingredients_text"])}


class Pages:
    def __init__(self, base_pages, base_dishes, book_defaults, mod_doc):
        self.base_pages, self.base_dishes, self.defaults = base_pages, base_dishes, book_defaults
        self.mine = {}                     # number -> page the mod writes
        for p in mod_doc.get("recipe_pages", []) or []:
            self.mine[p["number"]] = _page_from_mod(p)
        self.extra = {int(k): v for k, v in (mod_doc.get("recipe_dishes") or {}).items()}

    # ---- lookups
    def page(self, number):
        """(page, "mod" | "game" | None)"""
        if number in self.mine:
            p = copy.deepcopy(self.mine[number])
            if p["utensil_text"] is None:
                p["utensil_text"] = self.defaults.get(p["book"], "")
            return p, "mod"
        if number in self.base_pages:
            return copy.deepcopy(self.base_pages[number]), "game"
        return None, None

    def taught(self):
        """dish -> number, as the build registers them."""
        out = dict(self.base_dishes)
        for n, p in self.mine.items():
            out[p["dish"]] = n
        out.update(self.extra)
        return out

    def number_for(self, recipe):
        n = self.taught().get(recipe["dish"])
        if n is not None:
            return n
        if recipe["index"] in FREE_SLOTS:
            return recipe["index"] - 24
        return None

    def used_numbers(self):
        return set(self.base_pages) | set(self.mine)

    def free_number(self, preferred=None):
        used = self.used_numbers()
        if preferred is not None and preferred not in used:
            return preferred
        return next(n for n in range(241, 1000) if n not in used)

    def dishes_for(self, number, except_dish=None):
        """Other dishes whose cooking teaches this number (quality tiers), mod-added ones marked."""
        out = []
        for dish, n in sorted(self.taught().items()):
            if n == number and dish != except_dish:
                out.append((dish, dish in self.extra and self.base_dishes.get(dish) != number))
        return out

    # ---- changes
    def set_page(self, page):
        p = copy.deepcopy(page)
        if p.get("utensil_text") == self.defaults.get(p["book"]):
            p["utensil_text"] = None
        self.mine[p["number"]] = p

    def drop_page(self, number):
        self.mine.pop(number, None)

    def add_dish(self, dish, number):
        self.extra[dish] = number

    def drop_dish(self, dish):
        self.extra.pop(dish, None)

    # ---- writing
    def export(self):
        pages = []
        for n in sorted(self.mine):
            p = self.mine[n]
            base = self.base_pages.get(n)
            if base is not None and all(p.get(k) == base.get(k) for k in
                                        ("dish", "book", "title", "subtitle", "ingredients_text")) \
                    and p.get("utensil_text") in (None, base["utensil_text"]):
                continue   # same as the game's page
            out = {"number": n, "book": UTENSIL_FOR_BOOK.get(p["book"], p["book"]), "dish": p["dish"],
                   "title": p["title"], "subtitle": p["subtitle"]}
            if p.get("utensil_text") is not None:
                out["utensil_text"] = p["utensil_text"]
            out["ingredients_text"] = list(p["ingredients_text"])
            pages.append(out)
        # (a page's own dish is registered by the build itself; the game's rows need nothing)
        own = {(p["dish"], n) for n, p in self.mine.items()}
        dishes = {str(d): n for d, n in sorted(self.extra.items())
                  if self.base_dishes.get(d) != n and (d, n) not in own}
        return pages, dishes
