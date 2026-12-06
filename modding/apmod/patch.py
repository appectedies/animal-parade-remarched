"""Apply mod patches (small JSON documents) on top of parsed game data.

Mods only describe what they change, so several mods can stack on the same file.

  "items": {
      "75":   {"price": 10},                                   # edit fields
      "1490": {"copy_from": 825, "name": "Peach Pie", ...}     # fill an unused slot
  }
  "shops": {
      "4": {
          "edit":   [{"match": {"id": 76, "tab": 0}, "set": {"price": 5}}],
          "remove": [{"match": {"name": "Wheat Seeds"}}],
          "add":    [{"copy_from": {"id": 76, "tab": 0}, "id": 1490, "name": "...", ...}]
      }
  }
"""

import copy

ITEM_EDITABLE = {"name", "description", "category", "stamina", "ship_price",
                 "flags_a", "flags_b", "link", "unk_0c", "earnings", "model_ref",
                 "model"}  # model: name of an "item_models" entry (apmod.py assigns its model_ref)
SHOP_EDITABLE = {"id", "name", "description", "price", "tab", "seasons",
                 "lead", "unk", "conditions"}


class PatchError(Exception):
    pass


def _set_fields(target, changes, allowed, where):
    for key, value in changes.items():
        if key not in allowed:
            raise PatchError(f"{where}: unknown field {key!r} (editable: {', '.join(sorted(allowed))})")
        target[key] = value
        # Any edit to a text field replaces the preserved original slot bytes.
        target.pop(f"_{key}_slot", None)


def apply_items(doc, patch, mod):
    items = doc["items"]
    for key, changes in patch.items():
        idx = int(key)
        where = f"[{mod}] item {idx}"
        if not 0 <= idx < len(items):
            raise PatchError(f"{where}: no such item (valid ids are 0-{len(items) - 1})")
        changes = dict(changes)
        gift_values = changes.pop("gifts", None)
        src = changes.pop("copy_from", None)
        if src is not None:
            base = copy.deepcopy(items[int(src)])
            base["id"] = idx
            base.pop("_name_slot", None)
            base.pop("_description_slot", None)
            # model_ref is kept, so the new item shows the source item's model and icon.
            items[idx] = base
        _set_fields(items[idx], changes, ITEM_EDITABLE, where)
        if src is not None or gift_values:
            from . import item_dat
            try:
                item_dat.set_gifts(doc, idx, gift_values or {}, None if src is None else int(src))
            except ValueError as e:
                raise PatchError(f"{where}: {e}")


def _matches(entry, match):
    return all(entry.get(k) == v for k, v in match.items())


FIRST_ENTRY_LEAD = 0x30000  # every shop's first entry carries this; no other entry does


def apply_shop(doc, patch, mod, shop_no):
    where = f"[{mod}] shop {shop_no}"
    stock = doc["stock"]
    first_lead = stock[0]["lead"] if stock else 0
    for rule in patch.get("remove", []):
        before = len(stock)
        stock[:] = [e for e in stock if not _matches(e, rule["match"])]
        if len(stock) == before:
            raise PatchError(f"{where}: remove matched nothing: {rule['match']}")
    for rule in patch.get("edit", []):
        hits = [e for e in stock if _matches(e, rule["match"])]
        if not hits:
            raise PatchError(f"{where}: edit matched nothing: {rule['match']}")
        for e in hits:
            _set_fields(e, rule["set"], SHOP_EDITABLE, where)
    for new in patch.get("add", []):
        new = dict(new)
        src = new.pop("copy_from", None)
        if src is not None:
            hits = [e for e in stock if _matches(e, src)]
            if not hits:
                raise PatchError(f"{where}: copy_from matched nothing: {src}")
            entry = copy.deepcopy(hits[0])
            entry.pop("_name_slot", None)
            entry.pop("_description_slot", None)
        else:
            entry = {"lead": 0, "unk": 0, "conditions": [-1, 0] * 4 + [-1] * 4}
        _set_fields(entry, new, SHOP_EDITABLE, where)
        missing = {"id", "name", "description", "price", "tab", "seasons"} - entry.keys()
        if missing:
            raise PatchError(f"{where}: new stock entry is missing {', '.join(sorted(missing))}")
        if entry.get("lead") == FIRST_ENTRY_LEAD:
            entry["lead"] = 0
        stock.append(entry)
    # The game gives each tab as many entries as have that tab value, taken in file
    # order, so entries must stay grouped by tab. A stable sort keeps the order within a tab.
    stock.sort(key=lambda e: e["tab"])
    if stock and first_lead == FIRST_ENTRY_LEAD:
        for e in stock:
            if e["lead"] == FIRST_ENTRY_LEAD:
                e["lead"] = 0
        stock[0]["lead"] = first_lead
    for key, text in patch.get("messages", {}).items():
        m = doc["messages"][int(key)]
        m["text"] = text
        m.pop("_text_slot", None)


RECIPE_EDITABLE = {"dish", "utensil", "min_ingredients", "quality_value", "ingredients", "unk"}


def _group_id(doc, ingredient, where):
    """An ingredient is an existing group number, or a list of item ids that
    becomes a group (reusing an identical existing group when there is one)."""
    if isinstance(ingredient, int):
        if not 0 <= ingredient < len(doc["groups"]):
            raise PatchError(f"{where}: ingredient group {ingredient} doesn't exist")
        return ingredient
    items = [int(i) for i in ingredient]
    if not items:
        raise PatchError(f"{where}: an ingredient needs at least one item")
    for gid, members in enumerate(doc["groups"]):
        if members == items:
            return gid
    doc["groups"].append(items)
    return len(doc["groups"]) - 1


def apply_recipes(doc, patch, mod):
    recipes = doc["recipes"]
    for key, changes in patch.items():
        idx = int(key)
        where = f"[{mod}] recipe {idx}"
        if not 0 <= idx < len(recipes):
            raise PatchError(f"{where}: no such recipe (valid indexes are 0-{len(recipes) - 1})")
        changes = dict(changes)
        gift_values = changes.pop("gifts", None)
        src = changes.pop("copy_from", None)
        if src is not None:
            base = copy.deepcopy(recipes[int(src)])
            base["index"] = idx
            recipes[idx] = base
        if "ingredients" in changes:
            changes["ingredients"] = [_group_id(doc, ing, where) for ing in changes["ingredients"]]
        _set_fields(recipes[idx], changes, RECIPE_EDITABLE, where)
        r = recipes[idx]
        if r["utensil"] != "unused" and not 1 <= r["min_ingredients"] <= len(r["ingredients"]):
            raise PatchError(f"{where}: min_ingredients must be between 1 and the number of ingredients")


def apply_recipe_groups(doc, patch, mod):
    for key, changes in patch.items():
        gid = int(key)
        where = f"[{mod}] recipe group {gid}"
        if not 0 <= gid < len(doc["groups"]):
            raise PatchError(f"{where}: no such group")
        members = doc["groups"][gid]
        for item in changes.get("remove", []):
            if item not in members:
                raise PatchError(f"{where}: remove: item {item} isn't in this group")
            members.remove(item)
        for item in changes.get("add", []):
            if item not in members:
                members.append(item)


RECIPE_PAGE_FIELDS = {"number", "book", "dish", "title", "subtitle", "utensil_text", "ingredients_text"}


def apply_recipe_pages(doc, pages, mod):
    """Each page is matched by recipe number: an existing page is replaced (and moved if its
    book changes); a new number is added to the end of its utensil's recipe book."""
    from .book_dat import BOOK_FOR_UTENSIL
    by_index = {b["index"]: b for b in doc["books"] if b["kind"] == 1}
    for page in pages:
        where = f"[{mod}] recipe page {page.get('number')}"
        unknown = set(page) - RECIPE_PAGE_FIELDS
        if unknown:
            raise PatchError(f"{where}: unknown field(s) {', '.join(sorted(unknown))}")
        missing = {"number", "book", "dish", "title", "ingredients_text"} - page.keys()
        if missing:
            raise PatchError(f"{where}: missing {', '.join(sorted(missing))}")
        book_no = BOOK_FOR_UTENSIL.get(page["book"], page["book"])
        if book_no not in by_index:
            raise PatchError(f"{where}: book must be a utensil name or a recipe book number (8-15)")
        book = by_index[book_no]
        new = {"number": page["number"], "dish": page["dish"], "book": book_no,
               "line_count": len(page["ingredients_text"]),
               "title": page["title"], "subtitle": page.get("subtitle", page["title"] + " Recipe"),
               "utensil_text": page.get("utensil_text", book["pages"][0]["utensil_text"]),
               "ingredients_text": list(page["ingredients_text"])}
        for b in by_index.values():
            for i, p in enumerate(b["pages"]):
                if p["number"] == new["number"]:
                    del b["pages"][i]
                    if b is book:
                        book["pages"].insert(i, new)
                        new = None
                    break
            if new is None:
                break
        if new is not None:
            book["pages"].append(new)


ITEM_PAGE_FIELDS = {"book", "number", "item", "title", "subtitle", "info", "description", "unlocked_by"}


def apply_item_pages(doc, pages, mod):
    """Bookshelf item-list pages (Crop List, Fish List...), matched by page number: an existing number
    replaces that page, a new one goes at the end of its book. Numbers must stay below 256 (the save
    keeps one unlock byte per number); 224 and up are unused by the game."""
    from .book_dat import ITEM_BOOKS, ITEM_KIND
    by_index = {b["index"]: b for b in doc["books"] if b["kind"] == ITEM_KIND}
    for page in pages:
        where = f"[{mod}] item page {page.get('number')}"
        unknown = set(page) - ITEM_PAGE_FIELDS
        if unknown:
            raise PatchError(f"{where}: unknown field(s) {', '.join(sorted(unknown))}")
        missing = {"book", "number", "item", "title", "info", "description"} - page.keys()
        if missing:
            raise PatchError(f"{where}: missing {', '.join(sorted(missing))}")
        if not 0 <= page["number"] < 256:
            raise PatchError(f"{where}: page numbers must be 0-255 (new pages: 224 and up)")
        book_no = ITEM_BOOKS.get(page["book"], page["book"])
        if book_no not in by_index:
            raise PatchError(f"{where}: book must be one of {', '.join(ITEM_BOOKS)} or 0-7")
        new = {"number": page["number"], "item": page["item"], "book": book_no, "title": page["title"],
               "subtitle": page.get("subtitle", page["title"]), "info": page["info"],
               "description": page["description"]}
        for b in by_index.values():
            for i, p in enumerate(b["pages"]):
                if p["number"] == new["number"]:
                    del b["pages"][i]
                    if b["index"] == book_no:
                        b["pages"].insert(i, new)
                        new = None
                    break
            if new is None:
                break
        if new is not None:
            by_index[book_no]["pages"].append(new)


def apply_item_page_unlocks(doc, pages, mod):
    """Make getting each "unlocked_by" item unlock its item page (ecp_rgst.dat item rows)."""
    from .book_dat import ITEM_BOOKS
    rows = doc["item_rows"]
    for page in pages:
        book_no = ITEM_BOOKS.get(page["book"], page["book"])
        for item in page.get("unlocked_by", []):
            for row in rows:
                if row[1] == item:
                    row[0], row[3] = page["number"], book_no
                    break
            else:
                rows.append([page["number"], item, 0, book_no])


def apply_recipe_registration(doc, mod_doc, mod):
    """Make cooking a dish teach its recipe: register each added recipe page's dish under the
    page's number, plus any extra dishes (other quality tiers) listed in "recipe_dishes"."""
    wanted = [(p["dish"], p["number"]) for p in mod_doc.get("recipe_pages", [])]
    wanted += [(int(dish), number) for dish, number in mod_doc.get("recipe_dishes", {}).items()]
    rows = doc["recipe_rows"]
    for dish, number in wanted:
        for row in rows:
            if row[1] == dish:
                row[0] = number
                break
        else:
            rows.append([number, dish])


CROP_EDITABLE = {"models", "model_groups", "model_flag", "type", "seed", "harvest", "season", "regrows", "stage_count", "stage_days"}


def apply_crops(doc, patch, mod):
    crops = doc["crops"]
    for key, changes in patch.items():
        row = int(key)
        where = f"[{mod}] crop {row}"
        if not 0 <= row < len(crops):
            raise PatchError(f"{where}: no such crop row (valid rows are 0-{len(crops) - 1})")
        changes = dict(changes)
        gift_values = changes.pop("gifts", None)
        src = changes.pop("copy_from", None)
        if src is not None:
            base = copy.deepcopy(crops[int(src)])
            base["row"] = row
            crops[row] = base
        days = changes.get("stage_days")
        if days and all(isinstance(x, int) for x in days):
            changes["stage_days"] = [list(days) for _ in range(5)]  # one row for every growth speed
        _set_fields(crops[row], changes, CROP_EDITABLE, where)
        c = crops[row]
        if c["seed"] >= 0 and c["type"] in ("crop", "flower", "grass") and c["seed"] != 70 + row:
            raise PatchError(f"{where}: seed must be item {70 + row} (a seed is item 70 + its crop row). "
                             f"Free rows for new crops: 19 and 55-73 (seed items 89 and 125-143)")
        if row == 54 or row >= 102:
            raise PatchError(f"{where}: row {row} can't hold a new crop "
                             f"({'it is the withered crop' if row == 54 else 'it has no seed item'}); "
                             f"use row 19 or 55-73 (seed items 89 and 125-143)")
        models = changes.get("models")
        if models is not None and len(models) == 5:
            raise PatchError(f"{where}: models needs 6 entries; the first is the planted seed (0)")


FORAGE_SPOT_EDITABLE = {"table", "min", "max"}
FORAGE_TABLE_EDITABLE = {"spring", "summer", "fall", "winter"}
from .mine_dat import EDITABLE as MINE_FLOOR_EDITABLE


def apply_forage(doc, mod_doc, mod):
    for key, changes in mod_doc.get("forage_tables", {}).items():
        t = int(key)
        if not 0 <= t < len(doc["tables"]):
            raise PatchError(f"[{mod}] forage table {t}: no such table (0-{len(doc['tables']) - 1})")
        _set_fields(doc["tables"][t], changes, FORAGE_TABLE_EDITABLE, f"[{mod}] forage table {t}")
    for key, changes in mod_doc.get("forage_spots", {}).items():
        s = int(key)
        if not 0 <= s < len(doc["spots"]):
            raise PatchError(f"[{mod}] forage spot {s}: no such spot (0-{len(doc['spots']) - 1})")
        _set_fields(doc["spots"][s], changes, FORAGE_SPOT_EDITABLE, f"[{mod}] forage spot {s}")


FURNITURE_EDITABLE = {"name", "description", "width", "depth", "kind", "subkind", "capacity", "unk5", "placement",
                      "flags", "unk8", "model", "variant"}


def apply_furniture(doc, patch, mod):
    """"furniture": {"175": {"copy_from": 63, "name": "...", ...}} changes a piece by its number, or fills
    a spare slot (175-191) from another (its model and variant too, so it looks the same)."""
    from .prp_dat import FIELDS
    items = doc["furniture"]
    for key, changes in patch.items():
        i = int(key)
        where = f"[{mod}] furniture {i}"
        if not 0 <= i < len(items):
            raise PatchError(f"{where}: no such slot (0-{len(items) - 1})")
        changes = dict(changes)
        src = changes.pop("copy_from", None)
        if src is not None:
            s = int(src)
            if not 0 <= s < len(items):
                raise PatchError(f"{where}: copy_from {s}: no such furniture")
            base = copy.deepcopy(items[s])
            base["index"] = i
            items[i] = base
        _set_fields(items[i], changes, FURNITURE_EDITABLE, where)
        for f in FIELDS + ("model", "variant"):
            if f in items[i] and not isinstance(items[i][f], int) and not (f == "model" and isinstance(items[i][f], str)):
                raise PatchError(f"{where}: {f} must be a whole number" + (" (or a furniture_models name)" if f == "model" else ""))


CLOTHES_EDITABLE = {"name", "description", "value", "tab", "kind", "who", "accessory", "outfit", "part", "item"}


def apply_clothes(doc, patch, mod):
    """"clothes": {"156": {"name": "...", "description": "...", "value": 600, "tab": 0}} changes a
    record of menu/costume.dat (+ costume_text.dat) by its number (the clothing shops' numbers).
    Looks are changed with "textures" on the record's model files (the Mod Manager's Clothes tab
    writes those)."""
    from .costume_dat import FIELDS, WARDROBE_MAX, HIDDEN
    clothes = doc["clothes"]
    for key, changes in sorted(patch.items(), key=lambda kv: int(kv[0])):
        i = int(key)
        where = f"[{mod}] clothes {i}"
        changes = dict(changes)
        src = changes.pop("copy_from", None)
        if i >= len(clothes):
            if src is None:
                raise PatchError(f"{where}: a new record needs \"copy_from\" (records 0-{len(clothes) - 1} exist)")
            if i >= WARDROBE_MAX:
                raise PatchError(f"{where}: the wardrobe lists at most {WARDROBE_MAX} records (0-{WARDROBE_MAX - 1})")
            while len(clothes) <= i:      # gaps: hidden records (never listed)
                filler = copy.deepcopy(clothes[HIDDEN])
                filler["index"] = len(clothes)
                clothes.append(filler)
        if src is not None:
            s = int(src)
            if not 0 <= s < len(clothes):
                raise PatchError(f"{where}: copy_from {s}: no such record")
            base = copy.deepcopy(clothes[s])
            base["index"] = i
            base.pop("_name_slot", None)
            base.pop("_description_slot", None)
            clothes[i] = base
        _set_fields(clothes[i], changes, CLOTHES_EDITABLE, where)
        for f in FIELDS:
            v = clothes[i][f]
            if not isinstance(v, int) or not -32768 <= v <= 32767:
                raise PatchError(f"{where}: {f} must be a whole number from -32768 to 32767")


ACCESSORY_EDITABLE = {"model", "attach", "variant", "flag"}


def apply_accessories(entries, patch, mod):
    """"accessories": {"384": {"copy_from": 70, "model": "green_hat"}} changes or adds entries of
    param/atc/atc_define.dat by accessory number (what a clothes record's "accessory" names). "model"
    is an accessory_models name or a model number; "variant" is the texture within the model."""
    for key, changes in sorted(patch.items(), key=lambda kv: int(kv[0])):
        i = int(key)
        where = f"[{mod}] accessory {i}"
        changes = dict(changes)
        src = changes.pop("copy_from", None)
        if i >= len(entries):
            if src is None:
                raise PatchError(f"{where}: a new accessory needs \"copy_from\" (0-{len(entries) - 1} exist)")
            while len(entries) <= i:
                entries.append(list(entries[int(src)]))
        if src is not None:
            if not 0 <= int(src) < len(entries):
                raise PatchError(f"{where}: copy_from {src}: no such accessory")
            entries[i] = list(entries[int(src)])
        e = dict(zip(("model", "attach", "variant", "flag"), entries[i]))
        _set_fields(e, changes, ACCESSORY_EDITABLE, where)
        for f, v in e.items():
            if not isinstance(v, int) and not (f == "model" and isinstance(v, str)):
                raise PatchError(f"{where}: {f} must be a whole number" + (" (or an accessory_models name)" if f == "model" else ""))
        entries[i] = [e["model"], e["attach"], e["variant"], e["flag"]]


def _floor_range(text, floors, where):
    """Floors by in-game number, e.g. "3" or "2-9"; works whichever way the mine is stored."""
    lo, _, hi = str(text).partition("-")
    lo, hi = int(lo), int(hi or lo)
    numbers = {f["floor"] for f in floors}
    if lo > hi or lo not in numbers or hi not in numbers:
        raise PatchError(f"{where}: floors {text} out of range ({min(numbers)}-{max(numbers)})")
    return [f for f in floors if lo <= f["floor"] <= hi]


def apply_mine(doc, changes_by_range, mod, mine):
    for rng, changes in changes_by_range.items():
        where = f"[{mod}] mine {mine} floors {rng}"
        from .mine_dat import OLD_NAMES
        changes = {OLD_NAMES.get(k, k): v for k, v in changes.items()}
        for floor in _floor_range(rng, doc["floors"], where):
            _set_fields(floor, changes, MINE_FLOOR_EDITABLE, where)


def apply_judgment(doc, patch, mod, check_total=True):
    """"identify": {"958": [[986, 70], [1000, 20], [996, 10]]} sets what an item turns into;
    a new input item gets a new row (the game then lets the jeweler appraise it)."""
    for key, results in patch.items():
        item = int(key)
        where = f"[{mod}] identify {item}"
        if not 0 <= item < 0xFFFF:
            raise PatchError(f"{where}: not an item number")
        if not isinstance(results, list) or len(results) > 4:
            raise PatchError(f"{where}: give 1-4 results as [item, chance] pairs")
        for r in results:
            if (not isinstance(r, (list, tuple)) or len(r) != 2 or not all(isinstance(x, int) for x in r)
                    or not 0 <= r[0] < 0xFFFF or not 0 <= r[1] <= 100):
                raise PatchError(f"{where}: {r!r} is not an [item, chance 0-100] pair")
        total = sum(c for _, c in results)
        if check_total and (not results or total != 100):
            raise PatchError(f"{where}: chances add up to {total}, not 100")
        for row in doc["rows"]:
            if row["item"] == item:
                row["results"] = [list(r) for r in results]
                break
        else:
            doc["rows"].append({"item": item, "results": [list(r) for r in results]})
