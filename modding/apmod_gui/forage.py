"""Foraging editor (param/etc/find_item.pBin): what the 10 forage tables give each season, and which
table each of the 30 forage spots uses; saving writes "forage_tables" and "forage_spots"."""

import copy
from collections import Counter

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QColor
from PySide6.QtWidgets import (QAbstractItemView, QComboBox, QGridLayout, QGroupBox, QHBoxLayout,
                               QHeaderView, QLabel, QListWidget, QListWidgetItem, QMessageBox, QSpinBox,
                               QSplitter, QTableWidget, QTableWidgetItem, QVBoxLayout, QWidget, QPushButton)

from apmod import forage_dat, patch
from .widgets import ItemPicker

SEASONS = forage_dat.SEASONS
SLOTS = forage_dat.SLOTS
EDITED = QColor(220, 170, 40, 80)


def load_base(files):
    doc = forage_dat.parse((files / "param/etc/find_item.pBin").read_bytes())
    return doc


class State:
    def __init__(self, base, mod_doc, mod_name="mod"):
        self.base = base
        self.doc = copy.deepcopy(base)
        patch.apply_forage(self.doc, mod_doc, mod_name)

    def table_changes(self, t):
        a, b = self.doc["tables"][t], self.base["tables"][t]
        return {s: list(a[s]) for s in SEASONS if a[s] != b[s]}

    def spot_changes(self, s):
        a, b = self.doc["spots"][s], self.base["spots"][s]
        return {k: a[k] for k in ("table", "min", "max") if a[k] != b[k]}

    def patch(self):
        tables = {str(t): ch for t in range(len(self.doc["tables"])) if (ch := self.table_changes(t))}
        spots = {str(s): ch for s in range(len(self.doc["spots"])) if (ch := self.spot_changes(s))}
        return tables, spots


class ForageEditor(QWidget):
    dirty = Signal(bool)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.base = load_base(data.files)
        self.state = State(self.base, {})
        self._dirty = self._loading = False

        # tables
        self.tables = QListWidget()
        self.tables.currentRowChanged.connect(self._table_picked)
        grid_box = QGroupBox("What the table gives (an item listed twice is twice as likely)")
        grid = QGridLayout(grid_box)
        self.pickers = {}
        self.chances = {}
        for c, s in enumerate(SEASONS):
            grid.addWidget(QLabel(f"<b>{s.capitalize()}</b>"), 0, c)
            for k in range(SLOTS):
                p = ItemPicker(data, empty="(empty)", shared=True)
                p.setMinimumWidth(150)
                p.picked.connect(lambda v, s=s, k=k: self._slot(s, k, v))
                grid.addWidget(p, k + 1, c)
                self.pickers[s, k] = p
            lab = QLabel()
            lab.setWordWrap(True)
            lab.setAlignment(Qt.AlignTop)
            grid.addWidget(lab, SLOTS + 1, c)
            self.chances[s] = lab
        self.used_by = QLabel()
        self.used_by.setWordWrap(True)
        grid.addWidget(self.used_by, SLOTS + 2, 0, 1, 4)
        b = QPushButton("Undo changes to this table")
        b.clicked.connect(self._undo_table)
        self.b_undo_table = b
        grid.addWidget(b, SLOTS + 3, 0)
        tl = QSplitter(Qt.Horizontal)
        left = QWidget()
        ll = QVBoxLayout(left)
        ll.setContentsMargins(0, 0, 0, 0)
        ll.addWidget(QLabel("Forage tables"))
        ll.addWidget(self.tables)
        tl.addWidget(left)
        tl.addWidget(grid_box)
        tl.setStretchFactor(1, 3)
        tl.setSizes([260, 900])

        # spots
        spot_box = QGroupBox("Forage spots: which table each uses, and how many finds (min/max look like "
                             "the range; unconfirmed)")
        sl = QVBoxLayout(spot_box)
        self.spots = QTableWidget(len(self.base["spots"]), 4)
        self.spots.setHorizontalHeaderLabels(["Spot", "Table", "Min", "Max"])
        self.spots.verticalHeader().setVisible(False)
        self.spots.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.spots.setSelectionMode(QAbstractItemView.NoSelection)
        h = self.spots.horizontalHeader()
        h.setSectionResizeMode(1, QHeaderView.Stretch)
        for c in (0, 2, 3):
            h.setSectionResizeMode(c, QHeaderView.ResizeToContents)
        self.spot_widgets = []
        for s in range(len(self.base["spots"])):
            self.spots.setItem(s, 0, QTableWidgetItem(f"Spot {s}"))
            box = QComboBox()
            box.currentIndexChanged.connect(lambda _i, s=s: self._spot(s, "table", self.spot_widgets[s][0].currentData()))
            mn, mx = QSpinBox(), QSpinBox()
            for sp in (mn, mx):
                sp.setRange(0, 65535)
            mn.valueChanged.connect(lambda v, s=s: self._spot(s, "min", v))
            mx.valueChanged.connect(lambda v, s=s: self._spot(s, "max", v))
            self.spots.setCellWidget(s, 1, box)
            self.spots.setCellWidget(s, 2, mn)
            self.spots.setCellWidget(s, 3, mx)
            self.spot_widgets.append((box, mn, mx))
        sl.addWidget(self.spots)

        split = QSplitter(Qt.Vertical)
        split.addWidget(tl)
        split.addWidget(spot_box)
        split.setStretchFactor(0, 3)
        split.setStretchFactor(1, 2)
        lay = QVBoxLayout(self)
        lay.addWidget(split, 1)
        self.note = QLabel()
        self.note.setWordWrap(True)
        lay.addWidget(self.note)
        self.setEnabled(False)

    def table_label(self, t):
        tab = self.state.doc["tables"][t]
        names = []
        for s in SEASONS:
            for i in tab[s]:
                n = self.data.item_name(i)
                if n not in names:
                    names.append(n)
        shown = ", ".join(names[:3]) + ("…" if len(names) > 3 else "")
        return f"Table {t}: {shown or '(empty)'}"

    # ---- loading
    def set_mod(self, mod, all_mods=()):
        self.mod = mod
        self.setEnabled(mod is not None and not mod.error)
        self.error = ""
        try:
            self.state = State(self.base, mod.doc if mod else {}, mod.name if mod else "mod")
        except (patch.PatchError, ValueError, KeyError) as e:
            self.state, self.error = State(self.base, {}), str(e)
        others = [m.name for m in all_mods if m is not mod and m.enabled
                  and (m.doc.get("forage_tables") or m.doc.get("forage_spots"))]
        note = ("Also changing foraging: " + ", ".join(others) + ".") if others else ""
        if self.error:
            note = f"This mod's foraging changes don't apply: {self.error}"
        self.note.setText(note)
        row = max(self.tables.currentRow(), 0)
        self._fill_tables()
        self.tables.setCurrentRow(row)
        self._fill_spots()
        self._set_dirty(False)

    def _fill_tables(self):
        self._loading = True
        cur = self.tables.currentRow()
        self.tables.clear()
        for t in range(len(self.state.doc["tables"])):
            it = QListWidgetItem(self.table_label(t))
            if self.state.table_changes(t):
                it.setBackground(EDITED)
            self.tables.addItem(it)
        self.tables.setCurrentRow(cur)
        self._loading = False
        for s, (box, _, _) in enumerate(self.spot_widgets):
            box.blockSignals(True)
            v = box.currentData()
            box.clear()
            for t in range(len(self.state.doc["tables"])):
                box.addItem(self.table_label(t), t)
            box.setCurrentIndex(max(box.findData(v), 0))
            box.blockSignals(False)

    def _fill_spots(self):
        self._loading = True
        for s, (box, mn, mx) in enumerate(self.spot_widgets):
            sp = self.state.doc["spots"][s]
            box.setCurrentIndex(box.findData(sp["table"]))
            mn.setValue(sp["min"])
            mx.setValue(sp["max"])
            changed = self.state.spot_changes(s)
            self.spots.item(s, 0).setBackground(EDITED if changed else QColor(0, 0, 0, 0))
        self._loading = False

    def _table_picked(self, t):
        if t < 0 or self._loading:
            return
        self._loading = True
        tab = self.state.doc["tables"][t]
        for s in SEASONS:
            for k in range(SLOTS):
                self.pickers[s, k].set_item(tab[s][k] if k < len(tab[s]) else -1)
            self._show_chances(s, tab[s])
        users = [str(i) for i, sp in enumerate(self.state.doc["spots"]) if sp["table"] == t]
        self.used_by.setText(("Used by spots " + ", ".join(users)) if users else "No spot uses this table.")
        self.b_undo_table.setEnabled(bool(self.state.table_changes(t)))
        self._loading = False

    def _show_chances(self, s, items):
        if not items:
            self.chances[s].setText("nothing")
            return
        cnt = Counter(items)
        self.chances[s].setText("<br>".join(f"{100 * n / len(items):.0f}% {self.data.item_name(i)}"
                                            for i, n in cnt.most_common()))

    # ---- editing
    def _slot(self, s, k, v):
        if self._loading:
            return
        t = self.tables.currentRow()
        if t < 0:
            return
        vals = [self.pickers[s, j].item_id() for j in range(SLOTS)]
        vals = [x for x in vals if x is not None and x >= 0]   # empty slots close up
        self.state.doc["tables"][t][s] = vals
        self._after_table(t)

    def _after_table(self, t):
        self._fill_tables()
        self.tables.setCurrentRow(t)
        self._table_picked(t)
        self._set_dirty(True)

    def _undo_table(self):
        t = self.tables.currentRow()
        if t < 0:
            return
        self.state.doc["tables"][t] = copy.deepcopy(self.base["tables"][t])
        self._after_table(t)

    def _spot(self, s, field, value):
        if self._loading or value is None:
            return
        self.state.doc["spots"][s][field] = value
        self.spots.item(s, 0).setBackground(EDITED if self.state.spot_changes(s) else QColor(0, 0, 0, 0))
        t = self.tables.currentRow()
        if t >= 0:
            self._loading = True
            users = [str(i) for i, sp in enumerate(self.state.doc["spots"]) if sp["table"] == t]
            self.used_by.setText(("Used by spots " + ", ".join(users)) if users else "No spot uses this table.")
            self._loading = False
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
            QMessageBox.warning(self, "Can't save", "This mod's foraging changes don't apply:\n" + self.error)
            return False
        for s, sp in enumerate(self.state.doc["spots"]):
            if sp["min"] > sp["max"]:
                QMessageBox.warning(self, "Forage spots", f"Spot {s}: min is more than max.")
                return False
        tables, spots = self.state.patch()
        for key, value in (("forage_tables", tables), ("forage_spots", spots)):
            if value:
                self.mod.doc[key] = value
            else:
                self.mod.doc.pop(key, None)
        self.mod.save()
        self._set_dirty(False)
        return True
