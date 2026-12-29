"""The game's own data, read from your extracted disc (never stored here)."""

import copy
import sys
from functools import lru_cache
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from apmod import item_dat, shop_dat, cook_dat, patch, mod_settings, prp_dat, costume_dat, book_dat  # noqa: E402
from . import pricing, unlocks  # noqa: E402

LANG_ROOT = "param_la/eng/female"   # the copy shown in the editors (mods apply to every copy)

SHOP_NAMES = {
    0: "Land and vacation homes", 1: "Animal shop: goods", 2: "Animal shop: animals",
    3: "Animal shop: animals (2)", 4: "Marimba Farm", 5: "Clinic", 6: "General store",
    7: "Restaurant", 8: "Bar", 9: "Blacksmith", 10: "Jeweler", 11: "Jeweler (2)",
    12: "Carpenter: buildings", 13: "Carpenter: furniture", 14: "Clothing", 15: "Fish shop",
    16: "Tropical seeds", 17: "Cameras", 40: "Herb seeds", 41: "Clothing (2)",
}
# Marimba Farm's tabs as the README lists them; other shops show tab numbers.
TAB_NAMES = {4: {0: "Seeds", 1: "Saplings", 2: "Fertilizer/feed", 3: "Crops", 4: "Recipes"}}
UNUSED_SHOPS = set(range(18, 30)) | {45, 46, 52, 53, 55} | set(range(61, 66))
# What a shop entry sells: the low byte of its "unk". Its "id" is a number in that table.
ITEM, LAND, BUILDING, FURNITURE, ANIMAL, FEED, BOOK, CLOTHES, RECIPE = range(9)
SOLD = {ITEM: "item", LAND: "land", BUILDING: "building", FURNITURE: "furniture", ANIMAL: "animal",
        FEED: "feed", BOOK: "book", CLOTHES: "clothes", RECIPE: "recipe"}
MOD_SECTIONS = {ITEM: "items", FURNITURE: "furniture", CLOTHES: "clothes"}


def sold_kind(entry):
    return entry.get("unk", 0) & 0xFF


class GameData:
    def __init__(self, files):
        self.files = Path(files)
        self.root = self.files / LANG_ROOT
        if not (self.root / "item/item.dat").is_file():
            raise FileNotFoundError(f"no {LANG_ROOT}/item/item.dat under {self.files}")
        self._item_doc = item_dat.parse((self.root / "item/item.dat").read_bytes())
        self.items = self._item_doc["items"]
        self._shops = {}
        self._cook = None
        self._phone = None
        self.renamed = {}   # item names the enabled mods (and the one being edited) give
        self._furniture_doc = None
        self._clothes_doc = self._clothes_looks = None
        self.furniture_renamed = {}
        self.mod_text = {}  # {kind: {number: (name, description or None)}} from the mods
        self._sold = None
        self._unlock_rules = None
        self.mod_ship, self.mod_dish = {}, {}   # shipping prices and recipe pages' dishes from the mods
        self._dishes = None
        self._tab_rules = {}

    def set_mods(self, mods, current=None):
        """Show items under the names mods give them (lower priority first, so later ones win)."""
        self.renamed, self.furniture_renamed = {}, {}
        self.read_mod_text(mods, current)
        for m in mods:
            if (m.enabled or m is current) and not m.error:
                doc = mod_settings.apply(m.doc, m.folder)   # (names can use the mod's settings)
                for k, v in (doc.get("items") or {}).items():
                    if isinstance(v, dict) and v.get("name"):
                        self.renamed[int(k)] = v["name"]
                for k, v in (doc.get("furniture") or {}).items():
                    if isinstance(v, dict) and v.get("name"):
                        self.furniture_renamed[int(k)] = v["name"]

    def read_mod_text(self, mods, current=None):
        """The names and descriptions the saved mods give to what shops sell."""
        self.mod_text = {k: {} for k in SOLD}
        self.mod_ship, self.mod_dish = {}, {}
        for m in mods:
            if (m.enabled or m is current) and not m.error:
                doc = mod_settings.apply(m.doc, m.folder)
                for k, v in (doc.get("items") or {}).items():
                    if isinstance(v, dict) and isinstance(v.get("ship_price", v.get("copy_from")), int):
                        self.mod_ship[int(k)] = v["ship_price"] if "ship_price" in v else self.ship_price(v["copy_from"])
                for p in doc.get("recipe_pages") or []:
                    if isinstance(p, dict) and isinstance(p.get("dish"), int) and "number" in p:
                        self.mod_dish[p["number"]] = p["dish"]
                for kind, section in MOD_SECTIONS.items():
                    for k, v in (doc.get(section) or {}).items():
                        if isinstance(v, dict) and v.get("name"):
                            self.mod_text[kind][int(k)] = (v["name"], v.get("description"))
                for p in doc.get("recipe_pages") or []:
                    if p.get("title") and "number" in p:
                        self.mod_text[RECIPE][p["number"]] = (p["title"], p.get("subtitle"))

    # ---- what shops sell
    def _sold_tables(self):
        """{kind: {number: (name, description)}} on the disc: the game's table of that kind. Land,
        buildings, animals, feed and books: what some shop sells, in its words."""
        if self._sold is None:
            t = {k: {} for k in SOLD}
            t[ITEM] = {i: (e["name"], e["description"]) for i, e in enumerate(self.items)}
            t[FURNITURE] = {i: (e["name"], e["description"]) for i, e in enumerate(self.furniture)}
            t[CLOTHES] = {e["index"]: (e["name"], e["description"]) for e in self.clothes_doc()["clothes"]}
            book = book_dat.parse((self.root / "menu/book.dat").read_bytes())
            t[RECIPE] = {p["number"]: (p["title"], p["subtitle"]) for b in book["books"]
                         if b["kind"] == book_dat.RECIPE_KIND for p in b["pages"]}
            for no in self.shop_numbers():
                if no not in UNUSED_SHOPS:
                    for e in self.shop(no)["stock"]:
                        t.setdefault(sold_kind(e), {}).setdefault(e["id"], (e["name"], e["description"]))
            self._sold = t
        return self._sold

    def sold_numbers(self, kind):
        return sorted(set(self._sold_tables().get(kind, {})) | set(self.mod_text.get(kind, {})))

    def sold_text(self, kind, i):
        """(name, description) for a new shop entry."""
        name, desc = self._sold_tables().get(kind, {}).get(i, ("", ""))
        mod_name, mod_desc = self.mod_text.get(kind, {}).get(i, (None, None))
        if kind == ITEM:
            mod_name = self.renamed.get(i, mod_name)
        elif kind == FURNITURE:
            mod_name = self.furniture_renamed.get(i, mod_name)
        return mod_name or name, desc if mod_desc is None else mod_desc

    def sold_name(self, kind, i):
        name = self.sold_text(kind, i)[0].replace("\n", " ").strip() or f"(no name, {i})"
        clothes = self.clothes_doc()["clothes"]
        if kind == CLOTHES and 0 <= i < len(clothes) and clothes[i]["who"] > 0:
            name += f" ({costume_dat.WHO[clothes[i]['who']]})"   # many come once for each
        return name

    def item_name(self, i):
        if i in self.renamed:
            return self.renamed[i]
        if isinstance(i, int) and 0 <= i < len(self.items):
            return self.items[i]["name"] or f"(item {i})"
        return f"#{i}"

    # ---- furniture (prop/prp.dat)
    def furniture_doc(self):
        """The furniture table as on the disc (shared: don't change it)."""
        if self._furniture_doc is None:
            self._furniture_doc = prp_dat.parse((self.root / "prop/prp.dat").read_bytes())
        return self._furniture_doc

    @property
    def furniture(self):
        return self.furniture_doc()["furniture"]

    def furniture_name(self, i):
        if i in self.furniture_renamed:
            return self.furniture_renamed[i]
        if isinstance(i, int) and 0 <= i < len(self.furniture):
            return self.furniture[i]["name"] or f"(furniture {i})"
        return f"#{i}"

    def furniture_model_files(self):
        """The furniture models (cg/3d/prp/PRP*.pBin) in the game's numbering."""
        return sorted((self.files / "cg/3d/prp").glob("PRP*.pBin"))

    # ---- clothes (menu/costume.dat + costume_text.dat)
    def clothes_doc(self):
        """The clothes as on the disc (shared: don't change it)."""
        if self._clothes_doc is None:
            self._clothes_doc = costume_dat.parse((self.root / "menu/costume.dat").read_bytes(),
                                                  (self.root / "menu/costume_text.dat").read_bytes())
        return self._clothes_doc

    def clothes_looks(self):
        """{record: [(model file under files/, style or None)]} (costume_dat.looks)."""
        if self._clothes_looks is None:
            self._clothes_looks = costume_dat.looks(self.files, self.clothes_doc())
        return self._clothes_looks

    # ---- villagers (gift values are numbered like their talk files: 1 = NPC_01Rina.tak)
    def villagers(self):
        """{number: name} from the people table (init/valPeopleDataBase.dat: one 0x258-byte
        record per villager, in talk-file order, the name at 0x8720 + 0x258 * (number - 1))."""
        if getattr(self, "_villagers", None) is None:
            names = {}
            try:
                b = (self.root / "init/valPeopleDataBase.dat").read_bytes()
            except OSError:
                b = b""
            for n in range(1, item_dat.GIFT_VILLAGERS + 1):
                o = 0x8720 + 0x258 * (n - 1)
                raw = b[o:o + 0x40]
                text = raw.decode("utf-16-be", "replace").split("\0")[0] if len(raw) == 0x40 else ""
                names[n] = text if text.isascii() and text.isprintable() and text.strip() else ""
            # the talk files name the rest (romanized), e.g. NPC_32Boan
            for f in (self.files / "talk_la/eng/female").glob("NPC_*.tak"):
                try:
                    n = int(f.stem[4:6])
                except ValueError:
                    continue
                if n in names and not names[n]:
                    names[n] = f"({f.stem[6:]})"
            self._villagers = {n: v or f"(unused {n})" for n, v in names.items()}
        return self._villagers

    def gifts(self, item):
        return item_dat.gifts(self._item_doc, item)

    # ---- shops
    def shop_numbers(self):
        out = []
        for f in sorted((self.root / "shop/shop_item").glob("SHOP_ITEM_*.dat")):
            out.append(int(f.stem[-3:]))
        return out

    def shop_label(self, no):
        name = SHOP_NAMES.get(no)
        if name is None:
            src = [k for k, v in self.phone_mirrors().items() if no in v]
            if src:
                name = f"Phone order: {SHOP_NAMES.get(src[0], src[0])}"
        if name is None:
            name = "probably unused" if no in UNUSED_SHOPS else "small vendor"
        return f"{no:03d}  {name}"

    def shop(self, no):
        """The shop as on the disc (a fresh copy each call)."""
        if no not in self._shops:
            path = self.root / f"shop/shop_item/SHOP_ITEM_{no:03d}.dat"
            self._shops[no] = shop_dat.parse(path.read_bytes())
        return copy.deepcopy(self._shops[no])

    # ---- what the game would ask (pricing.py)
    def ship_price(self, item):
        if item in self.mod_ship:
            return self.mod_ship[item]
        return self.items[item]["ship_price"] if 0 <= item < len(self.items) else 0

    def sold_ship_price(self, kind, i):
        """The shipping price a shop's price goes by: the item's, or a recipe's dish's (0: none)."""
        if kind == ITEM:
            return self.ship_price(i)
        if kind != RECIPE:
            return 0
        if self._dishes is None:
            book = book_dat.parse((self.root / "menu/book.dat").read_bytes())
            self._dishes = {p["number"]: p["dish"] for b in book["books"] for p in b.get("pages", []) if "dish" in p}
        dish = self.mod_dish.get(i, self._dishes.get(i))
        if dish is None:
            return 0
        # a dish of several qualities: its page shows the Good one, its price goes by the Decent one
        name = self.items[dish]["name"] if 0 < dish < len(self.items) else ""
        if name.startswith("Good ") and self.items[dish - 1]["name"] == "Decent " + name[5:]:
            dish -= 1
        return self.ship_price(dish)

    def tab_rule(self, shop_no, tab, kind):
        key = (shop_no, tab, kind)
        if key not in self._tab_rules:
            mods, self.mod_ship, self.mod_dish = (self.mod_ship, self.mod_dish), {}, {}
            try:
                self._tab_rules[key] = pricing.tab_rule(
                    [(self.sold_ship_price(kind, e["id"]), e["price"]) for e in self.shop(shop_no)["stock"]
                     if e["tab"] == tab and sold_kind(e) == kind])
            finally:
                self.mod_ship, self.mod_dish = mods
        return self._tab_rules[key]

    def suggested_price(self, shop_no, tab, kind, i):
        """(price, why) as the game prices that tab, or None."""
        ship = self.sold_ship_price(kind, i) if i is not None else 0
        rule = self.tab_rule(shop_no, tab, kind) if ship > 0 else None
        if rule is None:
            return None
        return pricing.price(ship, rule[0], rule[2]), pricing.explain(ship, rule, kind == RECIPE)

    def unlock_rules(self):
        """What sets the shops' level flags (unlocks.py)."""
        if self._unlock_rules is None:
            self._unlock_rules = unlocks.read_rules(self.files / "event/evtFlgDayEnd.epc")
        return self._unlock_rules

    def phone_mirrors(self):
        """{shop: [phone-order shops]}: the shops 42-60 whose entries (nearly) all come from it."""
        if self._phone is None:
            self._phone = {}
            keys = {n: {(e["id"], e["tab"]) for e in self.shop(n)["stock"]} for n in self.shop_numbers()}
            for phone in range(42, 61):
                if phone not in keys or phone in UNUSED_SHOPS or not keys[phone]:
                    continue
                mains = [n for n in keys if n < 42 and n not in UNUSED_SHOPS]
                best = max(mains, key=lambda n: (len(keys[n] & keys[phone]), -n))
                if len(keys[best] & keys[phone]) >= 0.9 * len(keys[phone]):
                    self._phone.setdefault(best, []).append(phone)
        return self._phone

    def tab_label(self, shop_no, tab):
        return TAB_NAMES.get(shop_no, {}).get(tab, f"Tab {tab}")

    # ---- recipes
    def cook(self):
        if self._cook is None:
            self._cook = cook_dat.parse((self.root / "menu/cook.dat").read_bytes())
        return copy.deepcopy(self._cook)

    def group_label(self, groups, gid, limit=4):
        members = groups[gid] if 0 <= gid < len(groups) else []
        names = [self.item_name(i) for i in members]
        if len(names) == 1:
            return names[0]
        shown = ", ".join(names[:limit])
        return f"any of: {shown}" + (f" … ({len(names)} items)" if len(names) > limit else "")


@lru_cache(maxsize=4)
def load(files):
    return GameData(files)


def apply_shop_patch(base, rules, mod_name, shop_no):
    doc = copy.deepcopy(base)
    patch.apply_shop(doc, rules, mod_name, shop_no)
    return doc


UTENSILS = list(cook_dat.UTENSILS)
