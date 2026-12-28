"""Item editor: names, descriptions, prices, stamina, category and gift values, as the mod leaves
them; saving writes the mod's "items" entries (only what differs from the disc, or from the item a
new one copies with "copy_from") and "item_models" (items with their own look)."""

import copy

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QBrush, QColor
from PySide6.QtWidgets import (QAbstractItemView, QCheckBox, QComboBox, QDialog, QDialogButtonBox,
                               QFormLayout, QGroupBox, QHBoxLayout, QHeaderView, QInputDialog, QLabel,
                               QLineEdit, QMessageBox, QPlainTextEdit, QPushButton, QSpinBox, QSplitter,
                               QTableWidget, QTableWidgetItem, QVBoxLayout, QWidget, QScrollArea)

from apmod import patch, item_dat
from .item_look import ItemModels, LookDialog, model_name
from .model_textures import to_pixmap
from .widgets import ItemPicker

NAME_MAX = item_dat.NAME // 2 - 1          # 31 characters
DESC_MAX = 0xA0 // 2 - 1                   # 79 (the localized copies' slot)
ORDER = ["name", "description", "ship_price", "stamina", "category", "earnings", "link", "model_ref", "model",
         "flags_a", "flags_b", "unk_0c"]
FIELDS = ORDER + sorted(patch.ITEM_EDITABLE - set(ORDER))
EARNINGS = ["Farming", "Fishing", "Mining", "Animals", "Other"]
EDITED = QColor(220, 170, 40, 80)
NEW = QColor(80, 170, 90, 70)
TIER_COLORS = {"love": QColor(220, 90, 140, 90), "like": QColor(240, 170, 90, 80), "neutral": None,
               "dislike": QColor(120, 140, 200, 70), "hate": QColor(110, 110, 130, 110)}


def is_free(item):
    """Unused slots carry a Japanese placeholder name ("アイテム" + number) or none."""
    return not item["name"] or item["name"].startswith("アイテム")


# ---- logic (no Qt)

def shown(i, it, free, changed, cat, only, text):
    """Whether item i is listed. cat: a category, "free" or None (all); only: just the mod's own items.
    Free slots have no name to search for, only their number or the words "free slot"; no mod owns
    them, so `only` doesn't apply when they're what was asked for."""
    t = text.strip().lower()
    if free:
        found = t == str(i) or (len(t) > 2 and t in "(free slot)")
        return (cat == "free" or (cat is None and not only)) and (not t or found)
    if cat not in (None, it["category"]) or (only and not changed):
        return False
    return not t or t == str(i) or t in it["name"].lower() or t in it["description"].lower()


class State:
    """The item table as the mod leaves it, plus which items it copies from which."""

    def __init__(self, base_doc, mod_items, mod_name="mod", models=None):
        self.base = base_doc
        self.models = copy.deepcopy(models or {})
        self.doc = copy.deepcopy(base_doc)
        patch.apply_items(self.doc, mod_items or {}, mod_name)
        self.copy_from = {int(k): int(v["copy_from"]) for k, v in (mod_items or {}).items()
                          if isinstance(v, dict) and "copy_from" in v}
        self.extra = {int(k): {f: v[f] for f in v if f not in patch.ITEM_EDITABLE and f not in ("copy_from", "gifts")}
                      for k, v in (mod_items or {}).items() if isinstance(v, dict)}

    def reference(self, i):
        """What item i is compared against: the item it copies, or the disc's item i."""
        src = self.copy_from.get(i)
        ref = copy.deepcopy(self.base["items"][src if src is not None else i])
        ref["id"] = i
        return ref, (src if src is not None else i)

    def gifts(self, i):
        return item_dat.gifts(self.doc, i)

    def set_gift(self, i, villager, value):
        item_dat.set_gifts(self.doc, i, {villager: value})

    # ---- looks ("item_models")
    def users(self, name):
        return [it["id"] for it in self.doc["items"] if it.get("model") == name]

    def set_look(self, i, ref, spec, name):
        """Item i shows model-table entry ref, or its own model (spec, under that name)."""
        it = self.doc["items"][i]
        if spec is None:
            self.drop_look(i)
        else:
            it["model"] = name
            self.models[name] = spec
        it["model_ref"] = ref

    def drop_look(self, i):
        """Item i without its own model, which goes too when no other item uses it (its PNGs stay)."""
        name = self.doc["items"][i].pop("model", None)
        if name is not None and not self.users(name):
            self.models.pop(name, None)

    def make_copy(self, i, src):
        self.drop_look(i)
        base = copy.deepcopy(self.base["items"][src])
        base["id"] = i
        base.pop("_name_slot", None)
        base.pop("_description_slot", None)
        self.doc["items"][i] = base
        item_dat.set_gifts(self.doc, i, {}, src)
        self.copy_from[i] = src

    def undo(self, i):
        self.drop_look(i)
        self.doc["items"][i] = copy.deepcopy(self.base["items"][i])
        item_dat.set_gifts(self.doc, i, item_dat.gifts(self.base, i))
        self.copy_from.pop(i, None)

    def changed(self, i):
        ref, src = self.reference(i)
        it = self.doc["items"][i]
        fields = {f for f in FIELDS if it.get(f) != ref.get(f)}
        if i in self.copy_from:
            fields.add("copy_from")
        if self.gifts(i) != item_dat.gifts(self.base, src):
            fields.add("gifts")
        return fields

    def patch(self):
        out = {}
        for i, it in enumerate(self.doc["items"]):
            ch = self.changed(i)
            if not ch:
                continue
            ref, src = self.reference(i)
            entry = {}
            if i in self.copy_from:
                entry["copy_from"] = self.copy_from[i]
            for f in FIELDS:
                if f in ch:
                    entry[f] = it.get(f)
            if "gifts" in ch:
                mine, theirs = self.gifts(i), item_dat.gifts(self.base, src)
                entry["gifts"] = {str(v): mine[v] for v in sorted(mine) if mine[v] != theirs[v]}
            entry.update(self.extra.get(i, {}))
            out[str(i)] = entry
        return out


# ---- the editor

class ItemEditor(QWidget):
    dirty = Signal(bool)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.base = copy.deepcopy(data._item_doc)
        self.state = State(self.base, {})
        self._dirty = self._loading = False
        self.villagers = data.villagers()
        self.item_models = ItemModels(data.files, self.base)

        # category labels with examples from the game's own items
        self.cat_examples = {}
        for it in self.base["items"]:
            if not is_free(it):
                self.cat_examples.setdefault(it["category"], []).append(it["name"])

        top = QHBoxLayout()
        self.filter = QLineEdit()
        self.filter.setPlaceholderText("Filter by name, description or number")
        self.filter.textChanged.connect(self._apply_filter)
        self.cat_filter = QComboBox()
        self.cat_filter.addItem("All categories", None)
        for c in sorted(self.cat_examples):
            self.cat_filter.addItem(self.cat_label(c), c)
        self.cat_filter.addItem("Free slots (for new items)", "free")
        self.cat_filter.currentIndexChanged.connect(self._apply_filter)
        self.only_changed = QCheckBox("Only this mod's")
        self.only_changed.toggled.connect(self._apply_filter)
        top.addWidget(self.filter, 1)
        top.addWidget(self.cat_filter)
        top.addWidget(self.only_changed)

        self.table = QTableWidget(0, 5)
        self.table.setHorizontalHeaderLabels(["No.", "Name", "Category", "Ships for", "Stamina"])
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SingleSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.verticalHeader().setVisible(False)
        h = self.table.horizontalHeader()
        h.setSectionResizeMode(1, QHeaderView.Stretch)
        for c in (0, 2, 3, 4):
            h.setSectionResizeMode(c, QHeaderView.ResizeToContents)
        self.table.itemSelectionChanged.connect(self._row_picked)

        # details
        det = QWidget()
        dl = QHBoxLayout(det)
        left = QWidget()
        form = QFormLayout(left)
        form.setContentsMargins(0, 0, 0, 0)
        self.d_head = QLabel()
        self.d_head.setWordWrap(True)
        self.d_name = QLineEdit()
        self.d_name.setMaxLength(NAME_MAX)
        self.d_desc = QPlainTextEdit()
        self.d_desc.setFixedHeight(64)
        self.d_desc_count = QLabel()
        self.d_price = QSpinBox()
        self.d_price.setRange(0, 65535)
        self.d_price.setSuffix(" G")
        self.d_stamina = QSpinBox()
        self.d_stamina.setRange(-32768, 32767)
        self.d_stamina.setToolTip("Stamina restored when eaten (negative drains)")
        self.d_cat = QComboBox()
        for c in sorted(self.cat_examples):
            self.d_cat.addItem(self.cat_label(c), c)
        self.d_earn = QComboBox()
        for n, e in enumerate(EARNINGS):
            self.d_earn.addItem(e, n)
        self.d_earn.setToolTip("The earnings screen row its shipping counts towards")
        form.addRow(self.d_head)
        form.addRow("Name", self.d_name)
        dbox = QWidget()
        dv = QVBoxLayout(dbox)
        dv.setContentsMargins(0, 0, 0, 0)
        dv.setSpacing(2)
        dv.addWidget(self.d_desc)
        dv.addWidget(self.d_desc_count)
        form.addRow("Description", dbox)
        form.addRow("Ships for", self.d_price)
        form.addRow("Stamina", self.d_stamina)
        form.addRow("Category", self.d_cat)
        form.addRow("Earnings", self.d_earn)
        look = QHBoxLayout()
        self.d_look = QLabel()
        self.d_look.setFixedSize(52, 52)
        self.d_look.setAlignment(Qt.AlignCenter)
        self.d_look.setStyleSheet("background: #808080;")
        self.d_look_text = QLabel()
        self.d_look_text.setWordWrap(True)
        self.b_look = QPushButton("Change look…")
        self.b_look.setToolTip("Give this item its own texture (or another item's shape)")
        self.b_look.clicked.connect(self._look)
        look.addWidget(self.d_look)
        look.addWidget(self.d_look_text, 1)
        look.addWidget(self.b_look)
        form.addRow("Look", look)
        self.adv_toggle = QCheckBox("Show advanced fields")
        adv = QWidget()
        af = QFormLayout(adv)
        af.setContentsMargins(0, 0, 0, 0)
        self.d_adv = {}
        for f, lo, hi, tip in [("link", -32768, 32767, "Seeds: the crop row they grow into (-1: none)"),
                               ("model_ref", 0, 1499, "The item whose model and icon this one shows"),
                               ("flags_a", 0, 255, "Not decoded yet"), ("flags_b", 0, 255, "Not decoded yet"),
                               ("unk_0c", 0, 65535, "Not decoded yet")]:
            sp = QSpinBox()
            sp.setRange(lo, hi)
            sp.setToolTip(tip)
            sp.valueChanged.connect(lambda v, f=f: self._edit(f, v))
            af.addRow(f, sp)
            self.d_adv[f] = sp
        adv.setVisible(False)
        self.adv_toggle.toggled.connect(adv.setVisible)
        form.addRow("", self.adv_toggle)
        form.addRow(adv)
        row = QHBoxLayout()
        self.b_copy = QPushButton("Make a copy of another item…")
        self.b_copy.setToolTip("Turn this slot into a copy of another item (its fields, model, icon and gift values)")
        self.b_copy.clicked.connect(self._copy)
        self.b_undo = QPushButton("Undo changes to this item")
        self.b_undo.clicked.connect(self._undo)
        row.addWidget(self.b_copy)
        row.addWidget(self.b_undo)
        row.addStretch(1)
        form.addRow(row)
        self.d_name.textEdited.connect(lambda t: self._edit("name", t))
        self.d_desc.textChanged.connect(self._desc_changed)
        self.d_price.valueChanged.connect(lambda v: self._edit("ship_price", v))
        self.d_stamina.valueChanged.connect(lambda v: self._edit("stamina", v))
        self.d_cat.currentIndexChanged.connect(lambda: self._edit("category", self.d_cat.currentData()))
        self.d_earn.currentIndexChanged.connect(lambda: self._edit("earnings", self.d_earn.currentData()))

        # gifts
        gbox = QGroupBox("Gift values (100 = one heart)")
        gl = QVBoxLayout(gbox)
        self.gifts = QTableWidget(len(self.villagers), 3)
        self.gifts.setHorizontalHeaderLabels(["Villager", "Value", "Reaction"])
        self.gifts.verticalHeader().setVisible(False)
        self.gifts.setEditTriggers(QAbstractItemView.NoEditTriggers)
        gh = self.gifts.horizontalHeader()
        gh.setSectionResizeMode(0, QHeaderView.Stretch)
        gh.setSectionResizeMode(1, QHeaderView.ResizeToContents)
        gh.setSectionResizeMode(2, QHeaderView.ResizeToContents)
        self.gift_spins = {}
        for r, (n, name) in enumerate(sorted(self.villagers.items())):
            it = QTableWidgetItem(f"{n:2d}  {name}")
            self.gifts.setItem(r, 0, it)
            sp = QSpinBox()
            sp.setRange(-128, 127)
            sp.setToolTip("9 to 30 love, 5 to 8 like, 0 to 4 neutral, -1 to -3 dislike, -4 and below hate. "
                          "Outside -5 to 30 the villager gives no reaction line.")
            sp.valueChanged.connect(lambda v, n=n: self._gift(n, v))
            self.gifts.setCellWidget(r, 1, sp)
            self.gifts.setItem(r, 2, QTableWidgetItem(""))
            self.gift_spins[n] = sp
        gl.addWidget(self.gifts)
        brow = QHBoxLayout()
        b = QPushButton("Set all to…")
        b.clicked.connect(self._gift_all)
        brow.addWidget(b)
        brow.addStretch(1)
        gl.addLayout(brow)

        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        holder = QWidget()
        hl = QVBoxLayout(holder)
        hl.setContentsMargins(0, 0, 0, 0)
        hl.addWidget(left)
        hl.addStretch(1)
        scroll.setWidget(holder)
        scroll.setFrameShape(QScrollArea.NoFrame)
        dl.addWidget(scroll, 3)
        dl.addWidget(gbox, 2)
        self.details = det

        split = QSplitter(Qt.Vertical)
        split.addWidget(self.table)
        split.addWidget(det)
        split.setStretchFactor(0, 2)
        split.setStretchFactor(1, 3)
        lay = QVBoxLayout(self)
        lay.addLayout(top)
        self.hint = QLabel()
        self.hint.setWordWrap(True)
        lay.addWidget(self.hint)
        lay.addWidget(split, 1)
        self.note = QLabel()
        self.note.setWordWrap(True)
        lay.addWidget(self.note)
        self.setEnabled(False)

    def cat_label(self, c):
        ex = [n for n in self.cat_examples.get(c, []) if n.isascii()][:2]
        return f"{c}" + (f" — {', '.join(ex)}…" if ex else "")

    # ---- loading
    def set_mod(self, mod, all_mods=()):
        self.mod = mod
        self.setEnabled(mod is not None and not mod.error)
        self.error = ""
        items = (mod.doc.get("items") if mod else None) or {}
        try:
            self.state = State(self.base, items, mod.name if mod else "mod", mod.doc.get("item_models") if mod else None)
        except (patch.PatchError, ValueError) as e:
            self.state, self.error = State(self.base, {}), str(e)
        others = [m.name for m in all_mods if m is not mod and m.enabled and m.doc.get("items")]
        note = ("Also changing items: " + ", ".join(others) + " (the higher priority wins).") if others else ""
        if self.error:
            note = f"This mod's items don't apply: {self.error}"
        self.note.setText(note)
        self._fill()
        self._set_dirty(False)

    def _fill(self):
        self._loading = True
        items = self.state.doc["items"]
        self.table.setRowCount(len(items))
        for i in range(len(items)):
            self._fill_row(i)
        self._loading = False
        self._apply_filter()
        self._row_picked()

    def _fill_row(self, i):
        it = self.state.doc["items"][i]
        free = is_free(it) and i not in self.state.copy_from and not self.state.changed(i)
        cells = [str(i), "(free slot)" if free else it["name"], str(it["category"]),
                 f"{it['ship_price']:,} G", str(it["stamina"])]
        ch = self.state.changed(i)
        new = i in self.state.copy_from or (is_free(self.base["items"][i]) and ch)
        cols = {1: "name", 2: "category", 3: "ship_price", 4: "stamina"}
        for c, text in enumerate(cells):
            cell = QTableWidgetItem(text)
            if c in (0, 3, 4):
                cell.setTextAlignment(Qt.AlignRight | Qt.AlignVCenter)
            if new:
                cell.setBackground(NEW)
            elif cols.get(c) in ch or (c == 1 and ch - set(cols.values())):
                cell.setBackground(EDITED)
            if free:
                cell.setForeground(QBrush(QColor(140, 140, 140)))
            self.table.setItem(i, c, cell)

    def _apply_filter(self):
        t = self.filter.text()
        cat = self.cat_filter.currentData()
        self.only_changed.setEnabled(cat != "free")   # (no mod owns a free slot)
        only = self.only_changed.isChecked()
        n = 0
        for i, it in enumerate(self.state.doc["items"]):
            changed = bool(self.state.changed(i))
            show = shown(i, it, is_free(it) and not changed, changed, cat, only, t)
            self.table.setRowHidden(i, not show)
            n += show
        if n == 0 and cat == "free":
            hint = "No free slot matches the search. They have no names yet: clear the search box to see them all."
        elif n == 0:
            hint = "Nothing matches. Clear the search box, untick \"Only this mod's\" or pick another category."
        elif cat == "free":
            hint = "Pick a slot, then \"Make a copy of another item\" to start your new item."
        else:
            hint = ("To make a new item, pick a free slot (grey). \"Free slots (for new items)\" in the category list "
                    "shows only those.")
        self.hint.setText(hint)

    # ---- editing
    def current(self):
        sel = self.table.selectionModel().selectedRows() if self.table.selectionModel() else []
        return sel[0].row() if sel else None

    def _row_picked(self):
        i = self.current()
        self._loading = True
        self.details.setEnabled(i is not None)
        if i is not None:
            it = self.state.doc["items"][i]
            src = self.state.copy_from.get(i)
            head = f"<b>Item {i}</b>"
            if src is not None:
                head += f" — a copy of {self.data.item_name(src)} ({src})"
            elif is_free(self.base["items"][i]):
                head += " — a free slot. Use \"Make a copy of another item\" to start a new item from one."
            self.d_head.setText(head)
            self.d_name.setText(it["name"])
            self.d_desc.setPlainText(it["description"])
            self._desc_count(it["description"])
            self.d_price.setValue(it["ship_price"])
            self.d_stamina.setValue(it["stamina"])
            k = self.d_cat.findData(it["category"])
            if k < 0:
                self.d_cat.addItem(str(it["category"]), it["category"])
                k = self.d_cat.count() - 1
            self.d_cat.setCurrentIndex(k)
            self.d_earn.setCurrentIndex(self.d_earn.findData(it["earnings"]))
            for f, sp in self.d_adv.items():
                sp.setValue(it[f])
            self._show_look(i)
            gifts = self.state.gifts(i)
            for r, (n, _) in enumerate(sorted(self.villagers.items())):
                self.gift_spins[n].setValue(gifts[n])
                self._gift_cell(r, gifts[n])
            self.b_undo.setEnabled(bool(self.state.changed(i)))
        self._loading = False

    def _show_look(self, i):
        """The texture the item shows, small, and whose it is."""
        it = self.state.doc["items"][i]
        name = it.get("model")
        spec = self.state.models.get(name)
        path, level = self.item_models.entry(it["model_ref"])
        img, text = None, "The game's"
        try:
            if spec is not None:
                own = self.item_models.path(str(spec.get("copy_from", "")))
                path = own if own.is_file() else path
            images, names = self.item_models.load(path) if path else ([], [])
            if level < len(images):
                img = images[level]
                png = (spec or {}).get("textures", {}).get(names[level]) or (spec or {}).get("textures", {}).get(str(level))
                if png:
                    from apmod.model_write import load_texture
                    text, img = f"Its own: {png}", None
                    img = load_texture(self.item_models.files, self.mod.folder, png)
                elif spec is not None:
                    text = "Its own model"
        except OSError:
            text += " (missing)"
        except ValueError:
            text = "(couldn't read its model)"
        if name is not None and spec is None:
            text = f"The model \"{name}\", which this mod doesn't have"
        elif spec is None and it["model_ref"] != self.state.reference(i)[0]["model_ref"]:
            text = "Another item's"
        self.d_look.clear()
        if img is not None:
            self.d_look.setPixmap(to_pixmap(img, 48))
        self.d_look_text.setText(text)

    def _look(self):
        i = self.current()
        if i is None or self.mod is None:
            return
        dlg = LookDialog(self, i)
        if dlg.exec() != QDialog.Accepted:
            return
        ref, spec = dlg.result_look()
        it = self.state.doc["items"][i]
        old = (it["model_ref"], it.get("model"), self.state.models.get(it.get("model")))
        name = it.get("model")
        if spec is not None and name not in self.state.models:
            name = model_name(self.mod.folder, it, self.state.models)
        self.state.set_look(i, ref, spec, name)
        if old != (ref, it.get("model"), self.state.models.get(it.get("model"))):
            self._changed(i)
        self._row_picked()

    def _gift_cell(self, r, v):
        tier = item_dat.gift_tier(v)
        if not -5 <= v <= 30:
            tier += " (no line)"
        cell = QTableWidgetItem(tier)
        col = TIER_COLORS.get(item_dat.gift_tier(v))
        if col is not None:
            cell.setBackground(col)
        self.gifts.setItem(r, 2, cell)

    def _desc_count(self, text):
        n = len(text)
        self.d_desc_count.setText(f"{n} / {DESC_MAX} characters" + (" — too long" if n > DESC_MAX else ""))
        self.d_desc_count.setStyleSheet("color: #c03030;" if n > DESC_MAX else "")

    def _desc_changed(self):
        text = self.d_desc.toPlainText()
        self._desc_count(text)
        self._edit("description", text)

    def _edit(self, field, value):
        if self._loading:
            return
        i = self.current()
        if i is None:
            return
        self.state.doc["items"][i][field] = value
        self.state.doc["items"][i].pop(f"_{field}_slot", None)
        if field == "model_ref":
            self._show_look(i)
        self._changed(i)

    def _gift(self, n, v):
        if self._loading:
            return
        i = self.current()
        if i is None:
            return
        self.state.set_gift(i, n, v)
        self._gift_cell(sorted(self.villagers).index(n), v)
        self._changed(i)

    def _gift_all(self):
        i = self.current()
        if i is None:
            return
        v, ok = QInputDialog.getInt(self, "Gift values", "Value for every villager:", 4, -128, 127)
        if not ok:
            return
        for n in self.villagers:
            self.state.set_gift(i, n, v)
        self._row_picked()
        self._changed(i)

    def _copy(self):
        i = self.current()
        if i is None:
            return
        dlg = QDialog(self)
        dlg.setWindowTitle("Copy an item")
        form = QFormLayout(dlg)
        pick = ItemPicker(self.data)
        pick.setMinimumWidth(320)
        form.addRow("Copy", pick)
        form.addRow(QLabel(f"Item {i} becomes a copy (name, prices, category, model, icon, gift values);\n"
                           "then change what you like."))
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(dlg.accept)
        bb.rejected.connect(dlg.reject)
        form.addRow(bb)
        if dlg.exec() != QDialog.Accepted or pick.item_id() is None:
            return
        if not is_free(self.base["items"][i]) and QMessageBox.question(
                self, "Replace an item?", f"Item {i} ({self.base['items'][i]['name']}) is used by the game. "
                "Replace it with a copy anyway?") != QMessageBox.Yes:
            return
        self.state.make_copy(i, pick.item_id())
        self._changed(i)
        self._row_picked()

    def _undo(self):
        i = self.current()
        if i is None:
            return
        self.state.undo(i)
        self._changed(i)
        self._row_picked()

    def _changed(self, i):
        self._fill_row(i)
        self.b_undo.setEnabled(bool(self.state.changed(i)))
        self.data.renamed.pop(i, None)
        if self.state.doc["items"][i]["name"] != self.base["items"][i]["name"]:
            self.data.renamed[i] = self.state.doc["items"][i]["name"]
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
            QMessageBox.warning(self, "Can't save", "This mod's items don't apply, so they weren't changed:\n" + self.error)
            return False
        long = [i for i, it in enumerate(self.state.doc["items"]) if self.state.changed(i)
                and (len(it["description"]) > DESC_MAX or len(it["name"]) > NAME_MAX)]
        if long:
            QMessageBox.warning(self, "Too long", "These items' name or description is too long for the game: "
                                + ", ".join(str(i) for i in long))
            return False
        out = self.state.patch()
        if out:
            self.mod.doc["items"] = out
        else:
            self.mod.doc.pop("items", None)
        if self.state.models:
            self.mod.doc["item_models"] = copy.deepcopy(self.state.models)
        else:
            self.mod.doc.pop("item_models", None)
        self.mod.save()
        self._set_dirty(False)
        return True
