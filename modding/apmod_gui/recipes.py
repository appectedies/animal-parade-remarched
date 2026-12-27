"""Recipe editor: every cooking recipe as the mod leaves it; saving writes the mod's "recipes"
entries (only the fields that differ from the disc). Ingredients are groups ("any fish") or
lists of items, which apmod.py turns into new groups."""

import copy
import html

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QBrush, QColor
from PySide6.QtWidgets import (QAbstractItemView, QCheckBox, QComboBox, QDialog, QDialogButtonBox,
                               QFormLayout, QGroupBox, QPlainTextEdit, QHBoxLayout, QHeaderView, QInputDialog, QLabel, QLineEdit,
                               QListWidget, QListWidgetItem, QMessageBox, QPushButton, QSpinBox,
                               QScrollArea, QSplitter, QTableWidget, QTableWidgetItem, QVBoxLayout, QWidget)

from apmod import patch
from .gamedata import UTENSILS
from .widgets import ItemPicker, ItemListDialog
from . import pages as pagemod

FIELDS = ["dish", "utensil", "min_ingredients", "quality_value", "ingredients"]
UTENSIL_LABELS = {u: u.replace("_", " ").capitalize() for u in UTENSILS}
EDITED = QColor(220, 170, 40, 80)
NEW = QColor(80, 170, 90, 70)


# ---- logic (no Qt)

def effective(base_cook, mod_doc, mod_name="mod"):
    """The recipe table with the mod's recipe_groups and recipes applied (as apmod.py does)."""
    doc = copy.deepcopy(base_cook)
    patch.apply_recipe_groups(doc, mod_doc.get("recipe_groups", {}), mod_name)
    patch.apply_recipes(doc, mod_doc.get("recipes", {}), mod_name)
    return doc


def ingredient_spec(doc, gid, base_group_count):
    """How to write an ingredient: its group number, or (a group the mod made) its items."""
    return gid if gid < base_group_count else list(doc["groups"][gid])


def recipes_patch(doc, base_cook):
    """The mod's "recipes" section for doc: per changed recipe, the fields that differ."""
    out = {}
    n_base = len(base_cook["groups"])
    for r, b in zip(doc["recipes"], base_cook["recipes"]):
        changes = {}
        for f in FIELDS:
            if f == "ingredients":
                specs = [ingredient_spec(doc, g, n_base) for g in r["ingredients"]]
                if r["ingredients"] != b["ingredients"]:
                    changes[f] = specs
            elif r[f] != b[f]:
                changes[f] = r[f]
        if changes:
            # a recipe slot made from nothing needs every field
            if b["utensil"] == "unused":
                changes = {f: (r[f] if f != "ingredients" else [ingredient_spec(doc, g, n_base) for g in r[f]])
                           for f in FIELDS}
            out[str(r["index"])] = changes
    return out


def group_for_items(doc, items):
    """The group to use for these items: an identical existing one, or a new one."""
    for gid, members in enumerate(doc["groups"]):
        if members == items:
            return gid
    doc["groups"].append(list(items))
    return len(doc["groups"]) - 1


def min_for(current, before, after):
    """"At least" when the number of ingredients changes: a recipe that needs all of them still does."""
    return after if before == 0 or current >= before else min(current, after)


def shared_name(names):
    """What a group's items are called without their quality ("Decent Rice", "Good Rice"... -> "Rice"), or ""."""
    words = [n.split() for n in names]
    k = 0
    while words and all(len(w) > k for w in words) and len({w[-1 - k] for w in words}) == 1:
        k += 1
    return " ".join(words[0][len(words[0]) - k:]) if k else ""


# ---- the editor

class RecipeEditor(QWidget):
    dirty = Signal(bool)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.base = data.cook()
        self.page_base = pagemod.load_base(data.root)
        self.pages = pagemod.Pages(*self.page_base, {})
        self.group_text = self._group_texts()
        self.doc = copy.deepcopy(self.base)
        self._dirty = self._loading = False

        top = QHBoxLayout()
        self.filter = QLineEdit()
        self.filter.setPlaceholderText("Filter by dish or ingredient")
        self.filter.textChanged.connect(self._apply_filter)
        self.utensil_filter = QComboBox()
        self.utensil_filter.addItem("All utensils", None)
        for u in UTENSILS:
            self.utensil_filter.addItem(UTENSIL_LABELS[u], u)
        self.utensil_filter.addItem("Free slots (for new recipes)", "unused")
        self.utensil_filter.currentIndexChanged.connect(self._apply_filter)
        self.only_changed = QCheckBox("Only this mod's")
        self.only_changed.toggled.connect(self._apply_filter)
        top.addWidget(self.filter, 1)
        top.addWidget(self.utensil_filter)
        top.addWidget(self.only_changed)

        self.table = QTableWidget(0, 4)
        self.table.setHorizontalHeaderLabels(["No.", "Dish", "Utensil", "Ingredients"])
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SingleSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.verticalHeader().setVisible(False)
        h = self.table.horizontalHeader()
        for c in (0, 1, 2):
            h.setSectionResizeMode(c, QHeaderView.ResizeToContents)
        h.setSectionResizeMode(3, QHeaderView.Stretch)
        self.table.itemSelectionChanged.connect(self._row_picked)

        det = QWidget()
        dl = QHBoxLayout(det)
        dl.setContentsMargins(0, 0, 0, 0)
        left = QWidget()
        form = QFormLayout(left)
        form.setContentsMargins(0, 0, 0, 0)
        dl.addWidget(left, 3)
        dl.addWidget(self._build_page_box(), 2)
        self.d_dish = ItemPicker(data)
        self.d_dish.picked.connect(lambda v: self._edit("dish", v))
        self.d_utensil = QComboBox()
        for u in UTENSILS:
            self.d_utensil.addItem(UTENSIL_LABELS[u], u)
        self.d_utensil.currentIndexChanged.connect(lambda: self._edit("utensil", self.d_utensil.currentData()))
        self.d_min = QSpinBox()
        self.d_min.setRange(1, 6)
        self.d_min.valueChanged.connect(lambda v: self._edit("min_ingredients", v))
        self.d_quality = QSpinBox()
        self.d_quality.setRange(0, 1_000_000)
        self.d_quality.setToolTip("Higher quality tiers of a dish are separate recipes: this is the ingredient "
                                  "value needed for this one (0 for the basic dish).")
        self.d_quality.valueChanged.connect(lambda v: self._edit("quality_value", v))
        self.d_ings = QListWidget()
        self.d_ings.setFixedHeight(130)
        ib = QHBoxLayout()
        self.b_ing_item = QPushButton("Add item…")
        self.b_ing_group = QPushButton("Add group…")
        self.b_ing_edit = QPushButton("Change…")
        self.b_ing_del = QPushButton("Remove")
        self.b_ing_up = QPushButton("↑")
        self.b_ing_down = QPushButton("↓")
        for b in (self.b_ing_item, self.b_ing_group, self.b_ing_edit, self.b_ing_del, self.b_ing_up, self.b_ing_down):
            ib.addWidget(b)
        for b in (self.b_ing_up, self.b_ing_down):
            b.setFixedWidth(36)
        ib.addStretch(1)
        # (not connected directly: clicked's "checked" value would arrive as replace_row)
        self.b_ing_item.clicked.connect(lambda: self._ing_add_items())
        self.b_ing_group.clicked.connect(lambda: self._ing_add_group())
        self.b_ing_edit.clicked.connect(self._ing_change)
        self.b_ing_del.clicked.connect(self._ing_remove)
        self.b_ing_up.clicked.connect(lambda: self._ing_move(-1))
        self.b_ing_down.clicked.connect(lambda: self._ing_move(1))
        self.d_info = QLabel()
        self.d_info.setWordWrap(True)
        form.addRow("Dish", self.d_dish)
        form.addRow("Utensil", self.d_utensil)
        form.addRow("Ingredients", self.d_ings)
        form.addRow("", ib)
        form.addRow("At least", self.d_min)
        form.addRow("Quality value", self.d_quality)
        form.addRow(self.d_info)
        buttons = QHBoxLayout()
        self.b_undo = QPushButton("Undo changes to this recipe")
        self.b_undo.clicked.connect(self._undo)
        buttons.addWidget(self.b_undo)
        buttons.addStretch(1)
        form.addRow(buttons)
        self.details = det

        split = QSplitter(Qt.Vertical)
        split.addWidget(self.table)
        scroll = QScrollArea()   # (in a small window the page's fields would be squeezed into each other)
        scroll.setWidgetResizable(True)
        scroll.setFrameShape(QScrollArea.NoFrame)
        scroll.setWidget(det)
        split.addWidget(scroll)
        split.setStretchFactor(0, 2)
        split.setStretchFactor(1, 3)
        split.setSizes([200, 300])
        lay = QVBoxLayout(self)
        lay.addLayout(top)
        lay.addWidget(split, 1)
        self.note = QLabel()
        self.note.setWordWrap(True)
        lay.addWidget(self.note)
        self.setEnabled(False)

    # ---- loading
    def set_mod(self, mod, all_mods=()):
        self.mod = mod
        self.setEnabled(mod is not None and not mod.error)
        self.error = ""
        if mod is not None:
            try:
                self.doc = effective(self.base, mod.doc, mod.name)
                self.pages = pagemod.Pages(*self.page_base, mod.doc)
            except (patch.PatchError, KeyError, TypeError) as e:
                self.doc, self.error = copy.deepcopy(self.base), str(e)
                self.pages = pagemod.Pages(*self.page_base, {})
        others = [m.name for m in all_mods if m is not mod and m.enabled and m.doc.get("recipes")]
        note = "Also changing recipes: " + ", ".join(others) + "." if others else ""
        if mod is not None and mod.doc.get("recipe_groups"):
            note += " This mod also adds items to ingredient groups (\"recipe_groups\"), shown included here."
        if self.error:
            note = f"This mod's recipes don't apply: {self.error}"
        self.note.setText(note.strip())
        self._fill()
        self._set_dirty(False)

    def _ing_text(self, gid):
        return self.data.group_label(self.doc["groups"], gid)

    def _changed(self, r):
        b = self.base["recipes"][r["index"]]
        out = {f for f in FIELDS if r[f] != b[f]}
        if r["utensil"] != "unused" and self.pages.number_for(r) in self.pages.mine:
            out.add("page")
        return out

    def _fill(self):
        self._loading = True
        rs = self.doc["recipes"]
        self.table.setRowCount(len(rs))
        for i, r in enumerate(rs):
            self._fill_row(i, r)
        self._loading = False
        self._apply_filter()
        self._row_picked()

    def _fill_row(self, i, r):
        unused = r["utensil"] == "unused"
        cells = [str(r["index"]),
                 "(free slot)" if unused else self.data.item_name(r["dish"]),
                 "" if unused else UTENSIL_LABELS.get(r["utensil"], str(r["utensil"])),
                 "" if unused else " + ".join(self._ing_text(g) for g in r["ingredients"])]
        changed = self._changed(r)
        new = self.base["recipes"][r["index"]]["utensil"] == "unused" and not unused
        cols = {1: "dish", 2: "utensil", 3: "ingredients"}
        for c, text in enumerate(cells):
            it = QTableWidgetItem(text)
            if new:
                it.setBackground(NEW)
            elif cols.get(c) in changed or (c == 3 and changed & {"min_ingredients", "quality_value"}):
                it.setBackground(EDITED)
            if unused:
                it.setForeground(QBrush(QColor(140, 140, 140)))
            self.table.setItem(i, c, it)

    def _apply_filter(self):
        t = self.filter.text().lower()
        u = self.utensil_filter.currentData()
        only = self.only_changed.isChecked()
        for i, r in enumerate(self.doc["recipes"]):
            show = u is None or r["utensil"] == u
            if show and only:
                show = bool(self._changed(r))
            if show and t:
                show = t == str(r["index"]) or any(t in (self.table.item(i, c).text().lower()) for c in (1, 3))
            self.table.setRowHidden(i, not show)

    # ---- editing
    def current(self):
        sel = self.table.selectionModel().selectedRows() if self.table.selectionModel() else []
        return self.doc["recipes"][sel[0].row()] if sel else None

    def _row_picked(self):
        r = self.current()
        self._loading = True
        self.details.setEnabled(r is not None)
        if r is not None:
            unused = r["utensil"] == "unused"
            self.d_dish.set_item(r["dish"] if not unused else -1)
            self.d_utensil.setCurrentIndex(self.d_utensil.findData(r["utensil"]) if not unused else -1)
            self.d_min.setValue(r["min_ingredients"])
            self.d_quality.setValue(r["quality_value"])
            self._fill_ings(r)
            self.b_undo.setEnabled(bool(self._changed(r)))
            if unused:
                self.d_info.setText("A free recipe slot. Pick a dish, utensil and ingredients to make a new recipe. "
                                    "Then add its recipe-book page on the right, so it's listed and can be learned.")
            else:
                info = "At least that many ingredient slots must be filled when cooking."
                if self.data.item_name(r["dish"]).startswith("アイテム"):
                    info += (" The dish is an unused item: on the Items tab, make it a copy of a similar "
                             "dish and give it a name (it then shows that dish's model and icon).")
                self.d_info.setText(info)
        self._loading = False
        self._show_page()

    def _fill_ings(self, r):
        self.d_ings.clear()
        for g in r["ingredients"]:
            members = self.doc["groups"][g]
            it = QListWidgetItem(("" if len(members) == 1 else f"group {g}: ") + self._ing_text(g))
            it.setToolTip(", ".join(self.data.item_name(x) for x in members))
            self.d_ings.addItem(it)

    def _edit(self, field, value):
        if self._loading:
            return
        r = self.current()
        if r is None:
            return
        number = self.pages.number_for(r)
        page, src = self.pages.page(number) if number is not None else (None, None)
        if src == "mod" and field == "dish" and page["dish"] == r["dish"]:
            page["dish"] = value
            self.pages.set_page(page)
        if src == "mod" and field == "utensil" and value in pagemod.BOOK_FOR_UTENSIL:
            page["book"] = pagemod.BOOK_FOR_UTENSIL[value]
            page["utensil_text"] = self.pages.defaults.get(page["book"], page["utensil_text"])
            self.pages.set_page(page)
        if r["utensil"] == "unused" and field != "utensil":
            # filling a free slot: it needs a utensil to be a recipe
            r["utensil"] = self.d_utensil.currentData() or UTENSILS[0]
        r[field] = value
        self._after_edit(r)

    def _after_edit(self, r):
        if r["utensil"] != "unused":
            n = max(1, len(r["ingredients"]))
            if r["min_ingredients"] > n:
                r["min_ingredients"] = n
        i = r["index"]
        self._fill_row(i, r)
        self._row_picked()
        self._set_dirty(True)

    def _set_ings(self, ings):
        r = self.current()
        if r is None:
            return
        if r["utensil"] == "unused":
            r["utensil"] = self.d_utensil.currentData() or UTENSILS[0]
            if r["dish"] in (0, 0xFFFF):
                r["dish"] = self.d_dish.item_id() or 0
        if len(ings) > 6:
            QMessageBox.information(self, "Too many", "A recipe can have up to 6 ingredients.")
            return
        r["min_ingredients"] = min_for(r["min_ingredients"], len(r["ingredients"]), len(ings))
        r["ingredients"] = ings
        self._after_edit(r)

    def _ing_add_items(self, replace_row=None):
        r = self.current()
        if r is None:
            return
        old = self.doc["groups"][r["ingredients"][replace_row]] if replace_row is not None else []
        dlg = ItemListDialog(self.data, old, "Ingredient: any of these items", self)
        if dlg.exec() != QDialog.Accepted or not dlg.chosen():
            return
        gid = group_for_items(self.doc, dlg.chosen())
        ings = list(r["ingredients"])
        if replace_row is None:
            ings.append(gid)
        else:
            ings[replace_row] = gid
        self._set_ings(ings)

    def _ing_add_group(self, replace_row=None):
        r = self.current()
        if r is None:
            return
        n_base = len(self.base["groups"])
        multi = [(g, self.data.group_label(self.doc["groups"], g, 6)) for g in range(n_base)
                 if len(self.doc["groups"][g]) > 1]
        labels = [f"{g}: {t}" for g, t in multi]
        choice, ok = QInputDialog.getItem(self, "Ingredient group", "Any item of the group counts:", labels, 0, False)
        if not ok:
            return
        gid = multi[labels.index(choice)][0]
        ings = list(r["ingredients"])
        if replace_row is None:
            ings.append(gid)
        else:
            ings[replace_row] = gid
        self._set_ings(ings)

    def _ing_change(self):
        r, row = self.current(), self.d_ings.currentRow()
        if r is None or row < 0:
            return
        if len(self.doc["groups"][r["ingredients"][row]]) > 1 and r["ingredients"][row] < len(self.base["groups"]):
            self._ing_add_group(row)
        else:
            self._ing_add_items(row)

    def _ing_remove(self):
        r, row = self.current(), self.d_ings.currentRow()
        if r is None or row < 0:
            return
        ings = list(r["ingredients"])
        del ings[row]
        if not ings:
            QMessageBox.information(self, "Needs an ingredient", "A recipe needs at least one ingredient.")
            return
        self._set_ings(ings)

    def _ing_move(self, d):
        r, row = self.current(), self.d_ings.currentRow()
        if r is None or row < 0 or not 0 <= row + d < len(r["ingredients"]):
            return
        ings = list(r["ingredients"])
        ings[row], ings[row + d] = ings[row + d], ings[row]
        self._set_ings(ings)
        self.d_ings.setCurrentRow(row + d)

    def _undo(self):
        r = self.current()
        if r is None:
            return
        i = r["index"]
        self.doc["recipes"][i] = copy.deepcopy(self.base["recipes"][i])
        self._fill_row(i, self.doc["recipes"][i])
        self._row_picked()
        self._set_dirty(True)

    def _set_dirty(self, on):
        self._dirty = on
        self.dirty.emit(on)

    def is_dirty(self):
        return self._dirty

    def save(self):
        if self.mod is None or not self._dirty:
            return True
        if self.error:
            QMessageBox.warning(self, "Can't save", "This mod's recipes don't apply, so they weren't changed:\n" + self.error)
            return False
        bad = [r["index"] for r in self.doc["recipes"] if r["utensil"] != "unused" and not r["ingredients"]]
        if bad:
            QMessageBox.warning(self, "Missing ingredients", f"Recipes {bad} have no ingredients; add one first.")
            return False
        # recipe_groups stay as the mod wrote them; compare against the disc with them applied, so
        # their additions aren't written again as recipe changes
        base = copy.deepcopy(self.base)
        patch.apply_recipe_groups(base, self.mod.doc.get("recipe_groups", {}), self.mod.name)
        out = recipes_patch(self.doc, base)
        if out:
            self.mod.doc["recipes"] = dict(sorted(out.items(), key=lambda kv: int(kv[0])))
        else:
            self.mod.doc.pop("recipes", None)
        bad = self._page_problems()
        if bad:
            QMessageBox.warning(self, "Recipe-book pages", "\n".join(bad))
            return False
        pages, dishes = self.pages.export()
        for key, value in (("recipe_pages", pages), ("recipe_dishes", dishes)):
            if value:
                self.mod.doc[key] = value
            else:
                self.mod.doc.pop(key, None)
        self.mod.save()
        self._set_dirty(False)
        return True


# ---- recipe-book pages (methods of RecipeEditor, kept together here)

def _group_texts(self):
    """How the game's own pages name each ingredient group ("Egg", "Fish"...), where a page has
    one line per ingredient."""
    out = {}
    for r in self.base["recipes"]:
        if r["utensil"] == "unused":
            continue
        n = self.pages.number_for(r)
        page, _ = self.pages.page(n) if n is not None else (None, None)
        if page and len(page["ingredients_text"]) == len(r["ingredients"]):
            for g, text in zip(r["ingredients"], page["ingredients_text"]):
                out.setdefault(g, text)
    return out


def _build_page_box(self):
    box = QGroupBox("Recipe-book page")
    lay = QVBoxLayout(box)
    self.p_status = QLabel()
    self.p_status.setWordWrap(True)
    lay.addWidget(self.p_status)
    form = QFormLayout()
    self.p_number = QSpinBox()
    self.p_number.setRange(0, 999)
    self.p_number.setToolTip("The recipe number: what the page is found by and what shops sell")
    self.p_title = QLineEdit()
    self.p_title.setMaxLength(pagemod.LINE_MAX)
    self.p_sub = QLineEdit()
    self.p_sub.setMaxLength(pagemod.SUB_MAX)
    self.p_utensil = QLineEdit()
    self.p_utensil.setMaxLength(pagemod.LINE_MAX)
    self.p_lines = QPlainTextEdit()
    self.p_lines.setFixedHeight(80)
    self.p_lines.setToolTip(f"One ingredient per line, up to {pagemod.MAX_LINES} lines of {pagemod.LINE_MAX} characters")
    form.addRow("Number", self.p_number)
    form.addRow("Title", self.p_title)
    form.addRow("Subtitle", self.p_sub)
    form.addRow("Utensil", self.p_utensil)
    form.addRow("Ingredients", self.p_lines)
    lay.addLayout(form)
    row = QHBoxLayout()
    self.b_page_add = QPushButton("Add a page")
    self.b_page_fill = QPushButton("Fill in from the recipe")
    self.b_page_undo = QPushButton("Undo page changes")
    for b in (self.b_page_add, self.b_page_fill, self.b_page_undo):
        row.addWidget(b)
    row.addStretch(1)
    lay.addLayout(row)
    self.p_teach = QLabel()
    self.p_teach.setWordWrap(True)
    lay.addWidget(self.p_teach)
    self.p_dishes = QListWidget()
    self.p_dishes.setFixedHeight(56)
    lay.addWidget(self.p_dishes)
    row = QHBoxLayout()
    self.b_dish_add = QPushButton("Add dish…")
    self.b_dish_del = QPushButton("Remove")
    row.addWidget(self.b_dish_add)
    row.addWidget(self.b_dish_del)
    row.addStretch(1)
    lay.addLayout(row)
    self.p_hint = QLabel()
    self.p_hint.setWordWrap(True)
    lay.addWidget(self.p_hint)
    lay.addStretch(1)
    self.page_box = box
    self.p_number.valueChanged.connect(self._page_number)
    for w in (self.p_title, self.p_sub, self.p_utensil):
        w.textEdited.connect(self._page_edit)
    self.p_lines.textChanged.connect(self._page_edit)
    self.b_page_add.clicked.connect(self._page_add)
    self.b_page_fill.clicked.connect(self._page_fill)
    self.b_page_undo.clicked.connect(self._page_undo)
    self.b_dish_add.clicked.connect(self._dish_add)
    self.b_dish_del.clicked.connect(self._dish_del)
    return box


def _page_target(self):
    """(recipe, number, page, source) for the selected recipe."""
    r = self.current()
    if r is None or r["utensil"] == "unused":
        return r, None, None, None
    n = self.pages.number_for(r)
    if n is None:
        n = getattr(self, "_planned", {}).get(r["index"])
    page, src = self.pages.page(n) if n is not None else (None, None)
    if page is not None and page["dish"] != r["dish"] and src == "game" and r["dish"] not in self.pages.taught():
        page = src = None    # the number belongs to another dish's page
    return r, n, page, src


def _show_page(self):
    r, n, page, src = self._page_target()
    loading, self._loading = self._loading, True
    on = r is not None and r["utensil"] != "unused"
    self.page_box.setEnabled(on)
    has = page is not None
    for w in (self.p_title, self.p_sub, self.p_utensil, self.p_lines, self.b_page_fill):
        w.setEnabled(has)
    self.b_page_add.setVisible(on and not has)
    self.b_page_undo.setEnabled(src == "mod")
    # the number can change only for a page this mod adds (game pages keep theirs)
    self.p_number.setEnabled(on and (not has or (src == "mod" and n not in self.pages.base_pages)))
    if not on:
        self.p_status.setText("Pick a recipe (a free slot needs a dish and utensil first)." if r is not None else "")
        for w in (self.p_title, self.p_sub, self.p_utensil):
            w.clear()
        self.p_lines.clear()
        self.p_dishes.clear()
        self.p_teach.clear()
        self.p_hint.clear()
        self._loading = loading
        return
    if n is None:
        n = self.pages.free_number()
    self.p_number.setValue(n)
    if has:
        self.p_title.setText(page["title"])
        self.p_sub.setText(page["subtitle"])
        self.p_utensil.setText(page["utensil_text"] or "")
        self.p_lines.setPlainText("\n".join(page["ingredients_text"]))
        self.p_status.setText({"game": "The game's page. Editing it makes this mod replace the page.",
                               "mod": "This mod's page. Cooking the dish teaches it."}[src])
    else:
        for w in (self.p_title, self.p_sub, self.p_utensil):
            w.clear()
        self.p_lines.clear()
        self.p_status.setText("<b>No page.</b> Without one this recipe isn't listed in the utensil's "
                              "recipe book and cooking it teaches nothing. Add one:")
    self.p_teach.setText((f"Cooking <b>{html.escape(self.data.item_name(page['dish']))}</b> already teaches this recipe. "
                          "Add only others, like its higher-quality versions:") if has else
                         "Other dishes that teach it too:")
    self.p_dishes.clear()
    for dish, mine in self.pages.dishes_for(n, r["dish"]):
        it = QListWidgetItem(f"{dish}  {self.data.item_name(dish)}" + ("  (this mod)" if mine else ""))
        it.setData(Qt.UserRole, dish)
        if not mine:
            it.setForeground(QBrush(QColor(140, 140, 140)))
        self.p_dishes.addItem(it)
    self.b_dish_add.setEnabled(has)
    self.p_hint.setText(f"To sell this recipe, add number {n} to a shop's Recipes tab on the Shops tab "
                        "(e.g. Marimba Farm, tab 4)." if has else "")
    self._loading = loading


def _page_from_fields(self, r, n):
    lines = [l.strip() for l in self.p_lines.toPlainText().split("\n")]
    while lines and not lines[-1]:
        lines.pop()
    return {"number": n, "dish": r["dish"], "book": pagemod.BOOK_FOR_UTENSIL[r["utensil"]],
            "title": self.p_title.text(), "subtitle": self.p_sub.text(),
            "utensil_text": self.p_utensil.text(), "ingredients_text": lines}


def _page_edit(self):
    if self._loading:
        return
    r, n, page, src = self._page_target()
    if page is None:
        return
    new = self._page_from_fields(r, n)
    if new["title"] != page["title"] and page["subtitle"] == page["title"] + " Recipe":
        new["subtitle"] = (new["title"] + " Recipe")[:pagemod.SUB_MAX]
        self._loading = True
        self.p_sub.setText(new["subtitle"])
        self._loading = False
    new["dish"] = page["dish"]
    new["book"] = page["book"]
    self.pages.set_page(new)
    self.b_page_undo.setEnabled(True)
    self._fill_row(r["index"], r)
    self._set_dirty(True)


def _page_add(self):
    r, n, page, src = self._page_target()
    if r is None or page is not None:
        return
    n = self.p_number.value()
    if n in self.pages.used_numbers():
        n = self.pages.free_number(n)
    self._loading = True
    self.p_title.setText(self.data.item_name(r["dish"])[:pagemod.LINE_MAX])
    self.p_sub.setText((self.data.item_name(r["dish"]) + " Recipe")[:pagemod.SUB_MAX])
    self.p_utensil.setText(self.pages.defaults.get(pagemod.BOOK_FOR_UTENSIL[r["utensil"]], ""))
    self.p_lines.setPlainText("\n".join(self._ingredient_lines(r)))
    self._loading = False
    self.pages.set_page(self._page_from_fields(r, n))
    self._fill_row(r["index"], r)
    self._show_page()
    self._set_dirty(True)


def _ingredient_lines(self, r):
    out = []
    for g in r["ingredients"][:pagemod.MAX_LINES]:
        members = self.doc["groups"][g]
        text = (self.group_text.get(g) or shared_name([self.data.item_name(m) for m in members])
                or (self.data.item_name(members[0]) if members else "?"))
        out.append(text[:pagemod.LINE_MAX])
    return out


def _page_fill(self):
    r, n, page, src = self._page_target()
    if page is None:
        return
    self.p_title.setText(self.data.item_name(r["dish"])[:pagemod.LINE_MAX])
    self.p_sub.setText((self.data.item_name(r["dish"]) + " Recipe")[:pagemod.SUB_MAX])
    self.p_lines.setPlainText("\n".join(self._ingredient_lines(r)))
    self._page_edit()


def _page_undo(self):
    r, n, page, src = self._page_target()
    if src != "mod":
        return
    self.pages.drop_page(n)
    self._fill_row(r["index"], r)
    self._show_page()
    self._set_dirty(True)


def _page_number(self, value):
    if self._loading:
        return
    r, n, page, src = self._page_target()
    if r is None:
        return
    if page is None:
        self._planned = getattr(self, "_planned", {})
        self._planned[r["index"]] = value
        return
    if src != "mod" or value == n:
        return
    if value in self.pages.used_numbers():
        QMessageBox.information(self, "Number in use", f"Recipe number {value} already has a page.")
        self._show_page()
        return
    self.pages.drop_page(n)
    page["number"] = value
    self.pages.set_page(page)
    self._show_page()
    self._set_dirty(True)


def _dish_add(self):
    r, n, page, src = self._page_target()
    if page is None:
        return
    dlg = QDialog(self)
    dlg.setWindowTitle("Also teaches the recipe")
    f = QFormLayout(dlg)
    pick = ItemPicker(self.data)
    pick.setMinimumWidth(320)
    f.addRow("Cooking", pick)
    f.addRow(QLabel(f"teaches recipe {n} ({page['title']})."))
    bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
    bb.accepted.connect(dlg.accept)
    bb.rejected.connect(dlg.reject)
    f.addRow(bb)
    if dlg.exec() != QDialog.Accepted or pick.item_id() is None:
        return
    dish, name = pick.item_id(), self.data.item_name(pick.item_id())
    if dish == page["dish"]:
        QMessageBox.information(self, "Already teaches it", f"{name} is this page's own dish: cooking it already teaches "
                                "the recipe, so there's nothing to add.\n\nThis list is for other dishes that should "
                                "teach it too, such as higher-quality versions.")
        return
    other = self.pages.taught().get(dish)
    if other == n:
        QMessageBox.information(self, "Already teaches it", f"Cooking {name} already teaches this recipe.")
        return
    if other is not None:
        old = self.pages.page(other)[0]
        if QMessageBox.question(self, "Teaches another recipe", f"Cooking {name} teaches recipe {other}"
                                + (f" ({old['title']})" if old else "") + " now. A dish can teach only one recipe.\n\n"
                                f"Make it teach recipe {n} ({page['title']}) instead?") != QMessageBox.Yes:
            return
    self.pages.add_dish(dish, n)
    self._show_page()
    self._set_dirty(True)


def _dish_del(self):
    it = self.p_dishes.currentItem()
    if it is None:
        return
    dish = it.data(Qt.UserRole)
    if dish not in self.pages.extra:
        QMessageBox.information(self, "From the game", "That dish teaches this recipe in the game itself; "
                                "only dishes this mod adds can be removed.")
        return
    self.pages.drop_dish(dish)
    self._show_page()
    self._set_dirty(True)


def _page_problems(self):
    out = []
    for n, p in self.pages.mine.items():
        lines = p["ingredients_text"]
        if not p["title"]:
            out.append(f"Page {n} needs a title.")
        if len(lines) > pagemod.MAX_LINES:
            out.append(f"Page {n} ({p['title']}): at most {pagemod.MAX_LINES} ingredient lines.")
        if any(len(l) > pagemod.LINE_MAX for l in lines):
            out.append(f"Page {n} ({p['title']}): ingredient lines fit {pagemod.LINE_MAX} characters.")
    return out


for _f in (_group_texts, _build_page_box, _page_target, _show_page, _page_from_fields, _page_edit, _page_add,
           _ingredient_lines, _page_fill, _page_undo, _page_number, _dish_add, _dish_del, _page_problems):
    setattr(RecipeEditor, _f.__name__, _f)
