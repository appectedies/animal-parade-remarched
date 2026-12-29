"""Shop editor: a shop's stock as the mod leaves it; saving writes the mod's "shops" rules
(edit / remove / add, matched by id and tab) from the difference to the disc's shop."""

import copy

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QBrush, QColor, QFont
from PySide6.QtWidgets import (QAbstractItemView, QCheckBox, QComboBox, QDialog, QDialogButtonBox,
                               QFormLayout, QHBoxLayout, QHeaderView, QLabel, QLineEdit, QMessageBox,
                               QPlainTextEdit, QPushButton, QSpinBox, QSplitter, QTableWidget,
                               QTableWidgetItem, QVBoxLayout, QWidget)

from apmod import patch
from . import unlocks
from .gamedata import ITEM, SOLD, sold_kind
from .widgets import SeasonBoxes, SEASONS, SoldPicker

FIELDS = ["name", "description", "price", "seasons", "lead", "unk", "conditions"]
NEW_FIELDS = ["id", "name", "description", "price", "tab", "seasons"]
TAG = "_gui_base"
ADDED = QColor(80, 170, 90, 70)
EDITED = QColor(220, 170, 40, 80)


class Row:
    def __init__(self, entry, base=None, template=None):
        self.entry = entry          # the entry as it will be
        self.base = base            # the disc's entry (None for an added one)
        self.template = template    # added: the (id, tab) it was copied from, or None
        self.removed = False

    @property
    def key(self):
        e = self.base or self.entry
        return e["id"], e["tab"]

    def changed_fields(self):
        if self.base is None:
            return set()
        return {f for f in FIELDS if self.entry.get(f) != self.base.get(f)}


# ---- turning a mod's rules into rows and back (no Qt: tested on its own)

def rows_from_mod(base_doc, rules, mod_name="mod", shop_no=0):
    """The shop with the mod's rules applied, as rows that remember the disc's entries."""
    doc = copy.deepcopy(base_doc)
    for i, e in enumerate(doc["stock"]):
        e[TAG] = i
    patch.apply_shop(doc, rules or {}, mod_name, shop_no)
    templates = [r.get("copy_from") for r in (rules or {}).get("add", [])]
    rows, seen = [], set()
    adds = 0
    for e in doc["stock"]:
        tag = e.pop(TAG, None)
        if tag is not None and tag not in seen:
            seen.add(tag)
            rows.append(Row(e, base_doc["stock"][tag]))
        else:
            src = templates[adds] if adds < len(templates) else None
            adds += 1
            rows.append(Row(e, None, (src["id"], src["tab"]) if src and {"id", "tab"} <= src.keys() else None))
    # entries the mod removes stay listed (struck through) so they can be restored
    for i, e in enumerate(base_doc["stock"]):
        if i not in seen:
            r = Row(copy.deepcopy(e), e)
            r.removed = True
            rows.append(r)
    rows.sort(key=lambda r: (r.entry["tab"]))
    return rows


def rules_from_rows(rows, base_stock):
    """The shortest rules that turn the disc's shop into the rows."""
    base_keys = {(e["id"], e["tab"]): e for e in base_stock}
    remove, edit, add = [], [], []
    for r in rows:
        if r.base is not None:
            match = {"id": r.base["id"], "tab": r.base["tab"]}
            if r.removed:
                remove.append({"match": match})
                continue
            changes = {f: r.entry[f] for f in FIELDS + ["id", "tab"] if r.entry.get(f) != r.base.get(f)}
            if changes:
                edit.append({"match": match, "set": changes})
        elif not r.removed:
            new = {}
            tpl = base_keys.get(r.template) if r.template else None
            if tpl is not None:
                new["copy_from"] = {"id": r.template[0], "tab": r.template[1]}
            for f in NEW_FIELDS:
                new[f] = r.entry[f]
            ref = tpl or {"lead": 0, "unk": 0, "conditions": [-1, 0] * 4 + [-1] * 4}
            for f in ("lead", "unk", "conditions"):
                if f in r.entry and r.entry[f] != ref.get(f) and not (f == "lead" and r.entry[f] == patch.FIRST_ENTRY_LEAD):
                    new[f] = r.entry[f]
            add.append(new)
    out = {}
    if edit:
        out["edit"] = edit
    if remove:
        out["remove"] = remove
    if add:
        out["add"] = add
    return out


PHONE_PRICE = 2     # the phone shops' files hold twice the shop's prices (the game doubles nothing itself)


def rules_for_mirror(rows, mirror_stock, times=PHONE_PRICE):
    """The same changes for a phone-order copy of the shop, limited to what it sells, at phone prices."""
    keys = {(e["id"], e["tab"]): e for e in mirror_stock}
    mirrored = []
    for r in rows:
        if r.base is not None:
            if r.key not in keys:
                continue
            m = Row(copy.deepcopy(keys[r.key]), keys[r.key])
            for f in r.changed_fields():
                m.entry[f] = r.entry[f] * times if f == "price" else copy.deepcopy(r.entry[f])
            m.removed = r.removed
            mirrored.append(m)
        elif not r.removed:
            e = copy.deepcopy(r.entry)
            e["price"] *= times
            # a phone shop has fewer tabs: only add to tabs it has
            if r.entry["tab"] not in {k[1] for k in keys}:
                continue
            mirrored.append(Row(e, None, r.template if r.template in keys else None))
    return rules_from_rows(mirrored, mirror_stock)


def kinds_by_tab(rows):
    """{tab: {kind: "unk"}}: what each tab sells, commonest first, with the "unk" its entries use
    (kind + 0x100 for things you can own once). The disc's entries decide where there are any."""
    count = {}
    for r in [r for r in rows if r.base is not None] or rows:
        e = r.base or r.entry
        kinds = count.setdefault(e["tab"], {})
        kinds[e["unk"]] = kinds.get(e["unk"], 0) + 1
    out = {}
    for tab, unks in count.items():
        for unk in sorted(unks, key=lambda u: -unks[u]):
            out.setdefault(tab, {}).setdefault(unk & 0xFF, unk)
    return out


def view_order(rows, column=0, down=False):
    """The rows' numbers in the order the table shows them; column 0 is the shop's own order."""
    keys = {1: lambda e: e["id"], 2: lambda e: e["name"].lower(), 3: lambda e: e["price"],
            4: lambda e: str(e["seasons"]), 5: lambda e: unlocks.rank(unlocks.flags_of(e))}
    if column == 6:      # this mod's changes first
        return sorted(range(len(rows)), key=lambda i: (not (rows[i].removed or rows[i].base is None
                                                            or rows[i].changed_fields())) != down)
    if column not in keys:
        return list(range(len(rows)))
    return sorted(range(len(rows)), key=lambda i: keys[column](rows[i].entry), reverse=down)


# ---- the editor

class UnlockBox(QComboBox):
    """When something starts to be sold: from the start, or at one of the shop's levels."""

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data = data
        self.setSizeAdjustPolicy(QComboBox.AdjustToMinimumContentsLengthWithIcon)
        self.setMinimumContentsLength(28)
        self.setToolTip("The game checks what a level needs at the end of each day, so a new one starts the "
                        "next morning")
        self.values = []

    def set_choices(self, values, flags=()):
        flags = tuple(flags)
        self.values = list(values) + ([flags] if flags not in values else [])
        self.blockSignals(True)
        self.clear()
        self.addItems([unlocks.full(v, self.data.unlock_rules()) for v in self.values])
        self.setCurrentIndex(self.values.index(flags))
        self.blockSignals(False)

    def flags(self):
        return self.values[self.currentIndex()] if 0 <= self.currentIndex() < len(self.values) else ()

def price_hint(suggestion, price):
    value, why = suggestion
    if value == price:
        return f"As the game would price it: {why}."
    return f"The game would ask {value:,} G ({why}). <a href=\"use\">Use it</a>"


def materials_text(data, materials):
    return ", ".join(f"{n} {data.item_name(i)}" for i, n in materials)


class AddDialog(QDialog):
    def __init__(self, data, rows, template_row, tab_label, unlock_choices=((),), parent=None, shop_no=None):
        super().__init__(parent)
        self.setWindowTitle("Add to the shop")
        form = QFormLayout(self)
        self.kinds = kinds_by_tab(rows)
        self.tab = QComboBox()
        for t in sorted({r.entry["tab"] for r in rows}) or [0]:
            self.tab.addItem(tab_label(t), t)
        form.addRow("Tab", self.tab)
        self.kind = QComboBox()
        form.addRow("Kind", self.kind)
        self.item = SoldPicker(data, ITEM)
        self.item.setMinimumWidth(320)
        form.addRow("Sells", self.item)
        self.price = QSpinBox()
        self.price.setRange(0, 9_999_999)
        self.price.setSuffix(" G")
        form.addRow("Price", self.price)
        self.data, self.shop_no = data, shop_no
        self.typed = False              # a price typed in stays
        self.hint = QLabel()
        self.hint.setWordWrap(True)
        self.hint.linkActivated.connect(lambda _: self._use_suggestion())
        form.addRow("", self.hint)
        self.unlock = UnlockBox(data)
        self.unlock.set_choices(unlock_choices, unlocks.flags_of(template_row.entry) if template_row else ())
        self.unlock.setMinimumWidth(480)
        form.addRow("Unlocks at", self.unlock)
        self.copy = QCheckBox()
        materials = unlocks.materials_of(template_row.entry) if template_row is not None else []
        if template_row is not None:
            self.tab.setCurrentIndex(max(0, self.tab.findData(template_row.entry["tab"])))
            self.price.setValue(template_row.entry["price"])
        if materials:
            self.copy.setText(f"Needs the same materials as \"{template_row.entry['name']}\": "
                              + materials_text(data, materials))
        self.copy.setChecked(True)
        self.copy.setVisible(bool(materials))
        form.addRow("", self.copy)
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(self.accept)
        bb.rejected.connect(self.reject)
        form.addRow(bb)
        self.tab.currentIndexChanged.connect(self._tab_picked)
        self.kind.currentIndexChanged.connect(self._kind_picked)
        self._tab_picked()
        if template_row is not None:
            self.kind.setCurrentIndex(max(0, self.kind.findData(sold_kind(template_row.entry))))
        self.price.valueChanged.connect(self._price_typed)
        self.item.picked.connect(lambda _: self._suggest())
        self.tab.currentIndexChanged.connect(lambda _: self._suggest())
        self.kind.currentIndexChanged.connect(lambda _: self._suggest())
        self._suggest()

    def _suggestion(self):
        if self.shop_no is None or self.item.item_id() is None:
            return None
        return self.data.suggested_price(self.shop_no, self.tab.currentData(), self.kind.currentData(), self.item.item_id())

    def _suggest(self):
        """Fill in what the game would ask, unless a price was typed."""
        s = self._suggestion()
        if s and not self.typed:
            self._set_price(s[0])
        self._show_hint(s)

    def _set_price(self, value):
        self.price.blockSignals(True)
        self.price.setValue(value)
        self.price.blockSignals(False)

    def _price_typed(self):
        self.typed = True
        self._show_hint(self._suggestion())

    def _use_suggestion(self):
        self.typed = False
        self._suggest()

    def _show_hint(self, s):
        self.hint.setText(price_hint(s, self.price.value()) if s else
                          "Nothing to suggest a price from: set your own." if self.item.item_id() is not None else "")

    def _tab_picked(self):
        """A tab offers the kinds of thing it already sells."""
        before = self.kind.currentData()
        self.kind.blockSignals(True)
        self.kind.clear()
        for k in self.kinds.get(self.tab.currentData()) or {ITEM: ITEM}:
            self.kind.addItem(SOLD.get(k, f"kind {k}").capitalize(), k)
        self.kind.setCurrentIndex(max(0, self.kind.findData(before)))
        self.kind.blockSignals(False)
        self.kind.setEnabled(self.kind.count() > 1)
        if self.kind.currentData() != before:
            self._kind_picked()

    def _kind_picked(self):
        self.item.set_kind(self.kind.currentData())

    def unk(self):
        kind = self.kind.currentData()
        return self.kinds.get(self.tab.currentData(), {}).get(kind, kind)


class ShopEditor(QWidget):
    dirty = Signal(bool)

    COLS = ["Tab", "No.", "Name", "Price", "Seasons", "Unlocks at", "Status"]

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod, self.shop_no, self.rows = data, None, None, []
        self._dirty = False
        self._loading = False

        top = QHBoxLayout()
        top.addWidget(QLabel("Shop:"))
        self.shop_box = QComboBox()
        for n in data.shop_numbers():
            self.shop_box.addItem(data.shop_label(n), n)
        self.shop_box.currentIndexChanged.connect(self._shop_picked)
        top.addWidget(self.shop_box, 1)
        self.filter = QLineEdit()
        self.filter.setPlaceholderText("Filter")
        self.filter.textChanged.connect(self._apply_filter)
        top.addWidget(self.filter)
        self.level = QComboBox()
        self.level.setToolTip("Show only what unlocks then, the game's and this mod's")
        self.level.currentIndexChanged.connect(lambda _: self._apply_filter())
        top.addWidget(self.level)

        self.table = QTableWidget(0, len(self.COLS))
        self.table.setHorizontalHeaderLabels(self.COLS)
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SingleSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.verticalHeader().setVisible(False)
        h = self.table.horizontalHeader()
        h.setSectionResizeMode(2, QHeaderView.Stretch)
        for c in (0, 1, 3, 4, 5, 6):
            h.setSectionResizeMode(c, QHeaderView.ResizeToContents)
        h.setSectionsClickable(True)
        h.setSortIndicatorShown(True)
        h.setSortIndicator(0, Qt.AscendingOrder)
        h.sectionClicked.connect(self._sort_by)
        self.sort, self.view = (0, False), []     # view: the rows' numbers as shown
        self.table.itemSelectionChanged.connect(self._row_picked)

        # details of the selected entry
        det = QWidget()
        form = QFormLayout(det)
        self.d_name = QLineEdit()
        self.d_price = QSpinBox()
        self.d_price.setRange(0, 9_999_999)
        self.d_price.setSuffix(" G")
        self.d_seasons = SeasonBoxes()
        self.d_unlock = UnlockBox(data)
        self.d_desc = QPlainTextEdit()
        self.d_desc.setFixedHeight(70)
        self.d_info = QLabel()
        self.d_info.setWordWrap(True)
        form.addRow("Name", self.d_name)
        self.d_hint = QLabel()
        self.d_hint.setWordWrap(True)
        self.d_hint.linkActivated.connect(lambda _: self._use_suggestion())
        form.addRow("Price", self.d_price)
        form.addRow("", self.d_hint)
        form.addRow("Seasons", self.d_seasons)
        form.addRow("Unlocks at", self.d_unlock)
        form.addRow("Description", self.d_desc)
        form.addRow(self.d_info)
        self.d_name.textEdited.connect(lambda t: self._edit("name", t))
        self.d_price.valueChanged.connect(lambda v: self._edit("price", v))
        self.d_price.valueChanged.connect(lambda _: self._show_hint())
        self.d_seasons.changed.connect(lambda: self._edit("seasons", self.d_seasons.value()))
        self.d_unlock.currentIndexChanged.connect(lambda _: self._unlock_picked())
        self.d_desc.textChanged.connect(lambda: self._edit("description", self.d_desc.toPlainText()))
        self.details = det

        buttons = QHBoxLayout()
        self.b_add = QPushButton("Add item…")
        self.b_remove = QPushButton("Remove")
        self.b_restore = QPushButton("Undo changes to this entry")
        self.b_add.clicked.connect(self._add)
        self.b_remove.clicked.connect(self._remove)
        self.b_restore.clicked.connect(self._restore)
        for b in (self.b_add, self.b_remove, self.b_restore):
            buttons.addWidget(b)
        buttons.addStretch(1)
        self.mirror = QCheckBox()
        self.mirror.toggled.connect(lambda: self._set_dirty(True) if not self._loading else None)
        buttons.addWidget(self.mirror)

        self.others = QLabel()
        self.others.setWordWrap(True)
        self.others.linkActivated.connect(self._double_phone_prices)
        self.others.setStyleSheet("color: palette(mid);")

        split = QSplitter(Qt.Vertical)
        split.addWidget(self.table)
        split.addWidget(det)
        split.setStretchFactor(0, 3)
        lay = QVBoxLayout(self)
        lay.addLayout(top)
        lay.addWidget(split, 1)
        lay.addLayout(buttons)
        lay.addWidget(self.others)
        self.setEnabled(False)

    # ---- loading
    def set_mod(self, mod, all_mods=()):
        self.mod, self.all_mods = mod, list(all_mods)
        self.setEnabled(mod is not None and not mod.error)
        shops = (mod.doc.get("shops") if mod else None) or {}
        # open the first shop the mod changes (or Marimba Farm)
        first = min((int(k) for k in shops), default=4)
        i = self.shop_box.findData(first)
        self._loading = True
        self.shop_box.setCurrentIndex(max(i, 0))
        self._loading = False
        self._load_shop()

    def _shop_picked(self):
        if self._loading or self.mod is None:
            return
        if self._dirty and not self.save():
            return
        self._load_shop()

    def _load_shop(self):
        if self.mod is None:
            return
        self._loading = True
        self.shop_no = self.shop_box.currentData()
        self.base = self.data.shop(self.shop_no)
        rules = (self.mod.doc.get("shops") or {}).get(str(self.shop_no), {})
        try:
            self.rows = rows_from_mod(self.base, rules, self.mod.name, self.shop_no)
            self.error = ""
        except patch.PatchError as e:
            self.rows, self.error = [], str(e)
        old_prices = False
        mirrors = self.data.phone_mirrors().get(self.shop_no, [])
        self.mirror.setVisible(bool(mirrors))
        if mirrors:
            self.mirror.setText("Same changes for the phone order, at twice the price (" + ", ".join(f"{m:03d}" for m in mirrors) + ")")
            shops = self.mod.doc.get("shops") or {}
            same, single = (all(shops.get(str(m), {}) == rules_for_mirror(self.rows, self.data.shop(m)["stock"], t)
                                for m in mirrors) for t in (PHONE_PRICE, 1))
            old_prices = single and not same      # written before the Mod Manager doubled them
            self.mirror.setChecked(same or single or not any(str(m) in shops for m in mirrors))
        others = [m.name for m in self.all_mods if m is not self.mod and m.enabled
                  and str(self.shop_no) in (m.doc.get("shops") or {})]
        self.others.setText(("Also changed by: " + ", ".join(others) + " (the higher priority wins).") if others else "")
        if old_prices:
            self.others.setText("By phone, this mod's things cost the same as in the shop; the game's cost twice as "
                                "much. <a href=\"double\">Double the phone prices</a>, then save.")
        if self.error:
            self.others.setText(f"This mod's rules for this shop don't apply: {self.error}")
        self.choices = unlocks.choices(self.base["stock"])
        self.level.blockSignals(True)
        self.level.clear()
        self.level.addItem("Any unlock", None)
        for v in self.choices:
            self.level.addItem(unlocks.short(v, self.data.unlock_rules()), v)
        self.level.setEnabled(len(self.choices) > 1)
        self.level.blockSignals(False)
        self._loading = False
        self._fill()
        self._set_dirty(False)

    def _fill(self):
        self._loading = True
        self.view = view_order(self.rows, *self.sort)
        self.table.setRowCount(len(self.rows))
        for i, r in enumerate(self.rows):
            self._fill_row(i, r)
        self._loading = False
        self._apply_filter()
        self._row_picked()

    def _double_phone_prices(self, _link=""):
        self.others.setText("The phone prices will be doubled when you save.")
        self.mirror.setChecked(True)
        self._set_dirty(True)

    def _sort_by(self, column):
        i, _ = self.current()
        self.sort = (column, column != 0 and self.sort == (column, False))
        self.table.horizontalHeader().setSortIndicator(column, Qt.DescendingOrder if self.sort[1] else Qt.AscendingOrder)
        self._fill()
        self._select(i)

    def _select(self, i):
        if i is not None:
            self.table.selectRow(self.view.index(i))

    def _fill_row(self, i, r):
        at = self.view.index(i)
        e = r.entry
        seasons = e["seasons"]
        seasons_text = ", ".join(s[:2].capitalize() for s in seasons) if isinstance(seasons, list) else str(seasons)
        if r.removed:
            status = "removed"
        elif r.base is None:
            status = "added"
        else:
            status = "changed" if r.changed_fields() else ""
        cells = [self.data.tab_label(self.shop_no, e["tab"]), str(e["id"]), e["name"].replace("\n", " "),
                 f"{e['price']:,} G", seasons_text,
                 unlocks.short(unlocks.flags_of(e), self.data.unlock_rules()), status]
        changed = r.changed_fields()
        colmap = {2: "name", 3: "price", 4: "seasons", 5: "conditions"}
        for c, text in enumerate(cells):
            it = QTableWidgetItem(text)
            if c in (1, 3):
                it.setTextAlignment(Qt.AlignRight | Qt.AlignVCenter)
            if r.removed:
                f = QFont()
                f.setStrikeOut(True)
                it.setFont(f)
                it.setForeground(QBrush(QColor(140, 140, 140)))
            elif r.base is None:
                it.setBackground(ADDED)
            elif colmap.get(c) in changed or (c == 6 and changed):
                it.setBackground(EDITED)
            if c == 5:
                it.setToolTip(unlocks.full(unlocks.flags_of(e), self.data.unlock_rules()))
            self.table.setItem(at, c, it)

    def _apply_filter(self):
        t, level = self.filter.text().lower(), self.level.currentData()
        for at, i in enumerate(self.view):
            r = self.rows[i]
            hit = not t or t in r.entry["name"].lower() or t == str(r.entry["id"])
            if level is not None and unlocks.flags_of(r.entry) != tuple(level):
                hit = False
            self.table.setRowHidden(at, not hit)

    # ---- editing
    def current(self):
        rows = self.table.selectionModel().selectedRows() if self.table.selectionModel() else []
        if not rows:
            return None, None
        i = self.view[rows[0].row()]
        return i, self.rows[i]

    def _row_picked(self):
        i, r = self.current()
        self.d_hint.setText("")
        self._loading = True
        on = r is not None and not r.removed
        self.details.setEnabled(on)
        self.b_remove.setEnabled(on)
        self.b_restore.setEnabled(r is not None and (r.removed or bool(r.changed_fields())))
        self.b_restore.setText("Restore" if r is not None and r.removed else "Undo changes to this entry")
        if r is not None:
            e = r.entry
            self.d_name.setText(e["name"])
            self.d_price.setValue(e["price"])
            self.d_seasons.set_value(e["seasons"])
            self.d_unlock.set_choices(self.choices, unlocks.flags_of(e))
            self.d_desc.setPlainText(e["description"])
            kind = "added by this mod" if r.base is None else ("removed by this mod" if r.removed else "from the game")
            k = sold_kind(e)
            self.d_info.setText(f"{self.data.tab_label(self.shop_no, e['tab'])}, {SOLD.get(k, f'kind {k}')} number "
                                f"{e['id']}: {self.data.sold_name(k, e['id'])}; {kind}."
                                + (f" Needs {materials_text(self.data, m)}." if (m := unlocks.materials_of(e)) else ""))
        self._loading = False
        self._show_hint()

    def _suggestion(self):
        _, r = self.current()
        if r is None or r.removed:
            return None
        e = r.entry
        return self.data.suggested_price(self.shop_no, e["tab"], sold_kind(e), e["id"])

    def _show_hint(self):
        """What the game would ask, for this mod's entries and prices."""
        _, r = self.current()
        s = self._suggestion() if r is not None and (r.base is None or r.entry["price"] != r.base["price"]) else None
        self.d_hint.setText(price_hint(s, r.entry["price"]) if s else "")

    def _use_suggestion(self):
        s = self._suggestion()
        if s:
            self.d_price.setValue(s[0])

    def _unlock_picked(self):
        i, r = self.current()
        if r is not None:
            self._edit("conditions", unlocks.with_flags(r.entry["conditions"], self.d_unlock.flags()))

    def _edit(self, field, value):
        if self._loading:
            return
        i, r = self.current()
        if r is None or r.removed:
            return
        r.entry[field] = value
        self._fill_row(i, r)
        self.b_restore.setEnabled(bool(r.changed_fields()) or r.base is None)
        self._set_dirty(True)

    def _add(self):
        i, r = self.current()
        self.data.read_mod_text(self.all_mods, self.mod)    # things made in other tabs since
        dlg = AddDialog(self.data, self.rows, r if r is not None and not r.removed else None,
                        lambda t: self.data.tab_label(self.shop_no, t), self.choices, self, self.shop_no)
        if dlg.exec() != QDialog.Accepted or dlg.item.item_id() is None:
            return
        iid, tab, unk = dlg.item.item_id(), dlg.tab.currentData(), dlg.unk()
        if any(x.key == (iid, tab) and sold_kind(x.entry) == unk & 0xFF and not x.removed for x in self.rows):
            QMessageBox.information(self, "Already there", "That tab already sells this. Edit the existing entry instead.")
            return
        name, desc = self.data.sold_text(unk & 0xFF, iid)
        use_tpl = dlg.copy.isChecked() and r is not None
        e = copy.deepcopy(r.entry) if use_tpl else {"lead": 0, "unk": 0, "conditions": [-1, 0] * 4 + [-1] * 4}
        for k in [k for k in e if k.startswith("_")]:
            del e[k]
        e.update(id=iid, tab=tab, name=name, description=desc, price=dlg.price.value(), unk=unk,
                 seasons=list(SEASONS), conditions=unlocks.with_flags(e["conditions"], dlg.unlock.flags()))
        if e.get("lead") == patch.FIRST_ENTRY_LEAD:
            e["lead"] = 0
        new = Row(e, None, r.key if use_tpl and r.base is not None else (r.template if use_tpl else None))
        # keep the stock grouped by tab, as the game needs (and apmod.py does)
        pos = max((k + 1 for k, x in enumerate(self.rows) if x.entry["tab"] <= tab), default=0)
        self.rows.insert(pos, new)
        self._fill()
        self._select(pos)
        self._set_dirty(True)

    def _remove(self):
        i, r = self.current()
        if r is None:
            return
        if r.base is None:
            del self.rows[i]
        else:
            r.entry = copy.deepcopy(r.base)
            r.removed = True
        self._fill()
        self._set_dirty(True)

    def _restore(self):
        i, r = self.current()
        if r is None or r.base is None:
            return
        r.entry, r.removed = copy.deepcopy(r.base), False
        self._fill_row(i, r)
        self._row_picked()
        self._set_dirty(True)

    def _set_dirty(self, on):
        self._dirty = on
        self.dirty.emit(on)

    def is_dirty(self):
        return self._dirty

    # ---- saving
    def save(self):
        if self.mod is None or not self._dirty:
            return True
        if self.error:
            QMessageBox.warning(self, "Can't save", "This shop's rules in the mod don't apply, so they weren't changed:\n" + self.error)
            return False
        missing = [r.entry["name"] for r in self.rows if not r.removed and not r.entry["seasons"]]
        if missing:
            QMessageBox.warning(self, "No seasons", "These entries aren't sold in any season:\n" + "\n".join(missing))
        shops = dict(self.mod.doc.get("shops") or {})
        rules = rules_from_rows(self.rows, self.base["stock"])
        targets = [(self.shop_no, rules)]
        if not self.mirror.isHidden() and self.mirror.isChecked():
            targets += [(m, rules_for_mirror(self.rows, self.data.shop(m)["stock"]))
                        for m in self.data.phone_mirrors().get(self.shop_no, [])]
        for no, r in targets:
            if r:
                shops[str(no)] = r
            else:
                shops.pop(str(no), None)
        shops = dict(sorted(shops.items(), key=lambda kv: int(kv[0])))
        if shops:
            self.mod.doc["shops"] = shops
        else:
            self.mod.doc.pop("shops", None)
        self.mod.save()
        self._set_dirty(False)
        return True
