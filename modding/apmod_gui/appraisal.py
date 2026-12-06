"""Appraisal editor (menu/item_judgment.dat): what the jeweler turns each Wonderful into, and what each
ore becomes, with percent chances. Saving writes "identify".

The game searches this table by item number and reads how many rows it has from the file, so a new
row makes any item something the jeweler can appraise (a new Wonderful or ore type)."""

import copy

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QColor
from PySide6.QtWidgets import (QDialog, QDialogButtonBox, QGridLayout, QGroupBox, QHBoxLayout, QLabel,
                               QListWidget, QListWidgetItem, QMessageBox, QPushButton, QSpinBox, QSplitter,
                               QVBoxLayout, QWidget)

from apmod import judge_dat, patch
from .mines import MINES, load_base as load_mine
from .widgets import ItemPicker

EDITED = QColor(220, 170, 40, 80)
ADDED = QColor(80, 170, 90, 80)
SLOTS = judge_dat.MAX
EMPTY = 0xFFFF


def load_base(files):
    return judge_dat.parse((files / "param/menu/item_judgment.dat").read_bytes())


def floors_text(numbers):
    """[1, 2, 3, 7] -> "1-3, 7"."""
    out, run = [], None
    for n in sorted(numbers):
        if run and n == run[1] + 1:
            run[1] = n
            continue
        if run:
            out.append(f"{run[0]}" if run[0] == run[1] else f"{run[0]}-{run[1]}")
        run = [n, n]
    if run:
        out.append(f"{run[0]}" if run[0] == run[1] else f"{run[0]}-{run[1]}")
    return ", ".join(out)


class State:
    def __init__(self, base, mod_doc, mod_name="mod"):
        self.base = base
        self.doc = copy.deepcopy(base)
        patch.apply_judgment(self.doc, mod_doc or {}, mod_name, check_total=False)

    def base_row(self, item):
        return next((r for r in self.base["rows"] if r["item"] == item), None)

    def changed(self, row):
        b = self.base_row(row["item"])
        return b is None or b["results"] != row["results"]

    def patch(self):
        return {str(r["item"]): [list(x) for x in r["results"]] for r in self.doc["rows"] if self.changed(r)}


class AddDialog(QDialog):
    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.setWindowTitle("Something new to appraise")
        lay = QVBoxLayout(self)
        note = QLabel("Pick the item the jeweler should appraise, for example a new Wonderful or ore you "
                      "made on the Items tab. To find it in the mines, add it to a floor's rock or crystal "
                      "rock items on the Mines tab.")
        note.setWordWrap(True)
        lay.addWidget(note)
        self.picker = ItemPicker(data, shared=True)
        self.picker.setMinimumWidth(320)
        lay.addWidget(self.picker)
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(self.accept)
        bb.rejected.connect(self.reject)
        lay.addWidget(bb)


class AppraisalEditor(QWidget):
    dirty = Signal(bool)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.base = load_base(data.files)
        self.state = State(self.base, {})
        self.mine_bases = {m: load_mine(data.files, m) for m in MINES}
        self.mine_mods = {}
        self._dirty = self._loading = False
        self.error = ""

        # left: what can be appraised
        self.rows = QListWidget()
        self.rows.currentRowChanged.connect(self._picked)
        b_add = QPushButton("Add something to appraise…")
        b_add.clicked.connect(self._add)
        self.b_remove = QPushButton("Remove")
        self.b_remove.setToolTip("Only for items this mod added; the game's own can be changed but not removed")
        self.b_remove.clicked.connect(self._remove)
        left = QWidget()
        ll = QVBoxLayout(left)
        ll.setContentsMargins(0, 0, 0, 0)
        ll.addWidget(QLabel("What the jeweler appraises"))
        ll.addWidget(self.rows, 1)
        row = QHBoxLayout()
        row.addWidget(b_add)
        row.addWidget(self.b_remove)
        ll.addLayout(row)

        # right: results
        box = QGroupBox("What it turns into")
        grid = QGridLayout(box)
        grid.addWidget(QLabel("<b>Result</b>"), 0, 0)
        grid.addWidget(QLabel("<b>Chance</b>"), 0, 1)
        self.pickers, self.chances = [], []
        for k in range(SLOTS):
            p = ItemPicker(data, empty="(none)", shared=True)
            p.setMinimumWidth(280)
            p.picked.connect(lambda _v: self._edited())
            s = QSpinBox()
            s.setRange(0, 100)
            s.setSuffix(" %")
            s.valueChanged.connect(lambda _v: self._edited())
            grid.addWidget(p, k + 1, 0)
            grid.addWidget(s, k + 1, 1)
            self.pickers.append(p)
            self.chances.append(s)
        self.total = QLabel()
        grid.addWidget(self.total, SLOTS + 1, 0, 1, 2)
        self.b_undo = QPushButton("Undo changes to this item")
        self.b_undo.clicked.connect(self._undo)
        grid.addWidget(self.b_undo, SLOTS + 2, 0, Qt.AlignLeft)
        self.found = QLabel()
        self.found.setWordWrap(True)
        grid.addWidget(self.found, SLOTS + 3, 0, 1, 2)
        help_ = QLabel("Up to 4 results; the chances must add up to 100%. A result can be any item, "
                       "including new ones you make on the Items tab (a new gem or metal).")
        help_.setWordWrap(True)
        grid.addWidget(help_, SLOTS + 4, 0, 1, 2)
        grid.setRowStretch(SLOTS + 5, 1)
        grid.setColumnStretch(0, 1)
        self.box = box

        split = QSplitter(Qt.Horizontal)
        split.addWidget(left)
        split.addWidget(box)
        split.setStretchFactor(1, 2)
        split.setSizes([380, 700])
        lay = QVBoxLayout(self)
        lay.addWidget(split, 1)
        self.note = QLabel()
        self.note.setWordWrap(True)
        lay.addWidget(self.note)
        self.setEnabled(False)

    # ---- labels
    def label(self, row):
        res = ", ".join(f"{self.data.item_name(i)} {c}%" for i, c in row["results"])
        return f"{self.data.item_name(row['item'])}  →  {res or '(nothing yet)'}"

    def where_found(self, item):
        """Mine floors whose rocks can give this item (with this mod's mine changes)."""
        out = []
        for mine, base in self.mine_bases.items():
            doc = copy.deepcopy(base)
            for k, ch in self.mine_mods.items():
                if k.upper() == mine:
                    try:
                        patch.apply_mine(doc, ch, "mod", mine)
                    except (patch.PatchError, ValueError, KeyError):
                        pass
            for kind, name in (("rock", "rocks"), ("crystal", "crystal rocks")):
                floors = [f["floor"] for f in doc["floors"]
                          if f.get(f"{kind}_nothing", 100) < 100 and any(i == item and w for i, w in
                                                          zip(f[f"{kind}_items"], f[f"{kind}_weights"]))]
                if floors:
                    out.append(f"{MINES[mine]} {name}, floors {floors_text(floors)}")
        return out

    # ---- loading
    def set_mod(self, mod, all_mods=()):
        self.mod = mod
        self.setEnabled(mod is not None and not mod.error)
        self.error = ""
        self.mine_mods = (mod.doc.get("mines") or {}) if mod else {}
        try:
            self.state = State(self.base, mod.doc.get("identify") if mod else {}, mod.name if mod else "mod")
        except (patch.PatchError, ValueError, KeyError, TypeError) as e:
            self.state, self.error = State(self.base, {}), str(e)
        others = [m.name for m in all_mods if m is not mod and m.enabled and m.doc.get("identify")]
        note = ("Also changing appraisal: " + ", ".join(others) + ". The last one built wins for an item "
                "both change.") if others else ""
        if self.error:
            note = f"This mod's appraisal changes don't apply: {self.error}"
        self.note.setText(note)
        self._fill(max(self.rows.currentRow(), 0))
        self._set_dirty(False)

    def _fill(self, select):
        self._loading = True
        self.rows.clear()
        for r in self.state.doc["rows"]:
            it = QListWidgetItem(self.label(r))
            if self.state.base_row(r["item"]) is None:
                it.setBackground(ADDED)
                it.setToolTip("Added by this mod")
            elif self.state.changed(r):
                it.setBackground(EDITED)
            self.rows.addItem(it)
        self._loading = False
        self.rows.setCurrentRow(min(select, self.rows.count() - 1))
        self._picked(self.rows.currentRow())

    def _picked(self, k):
        if self._loading:
            return
        self.box.setEnabled(k >= 0)
        if k < 0:
            return
        row = self.state.doc["rows"][k]
        self._loading = True
        for j in range(SLOTS):
            item, chance = row["results"][j] if j < len(row["results"]) else (-1, 0)
            self.pickers[j].set_item(item)
            self.chances[j].setValue(chance)
        self._loading = False
        self.box.setTitle(f"What {self.data.item_name(row['item'])} (item {row['item']}) turns into")
        added = self.state.base_row(row["item"]) is None
        self.b_remove.setEnabled(added)
        self.b_undo.setEnabled(not added and self.state.changed(row))
        found = self.where_found(row["item"])
        self.found.setText(("Found in: " + "; ".join(found) + ".") if found else
                           "No mine floor gives this item yet (Mines tab: a floor's rock or crystal rock items).")
        self._show_total(row)

    def _show_total(self, row):
        t = sum(c for _, c in row["results"])
        self.total.setText(f"Adds up to {t}%" + ("" if t == 100 else "  <b>(must be 100%)</b>"))

    # ---- editing
    def _edited(self):
        k = self.rows.currentRow()
        if self._loading or k < 0:
            return
        res = []
        for p, s in zip(self.pickers, self.chances):
            i = p.item_id()
            if i is not None and i >= 0:
                res.append([i, s.value()])
        row = self.state.doc["rows"][k]
        row["results"] = res
        it = self.rows.item(k)
        it.setText(self.label(row))
        if self.state.base_row(row["item"]) is not None:
            it.setBackground(EDITED if self.state.changed(row) else QColor(0, 0, 0, 0))
            self.b_undo.setEnabled(self.state.changed(row))
        self._show_total(row)
        self._set_dirty(True)

    def _add(self):
        d = AddDialog(self.data, self)
        if d.exec() != QDialog.Accepted or d.picker.item_id() is None or d.picker.item_id() < 0:
            return
        item = d.picker.item_id()
        rows = self.state.doc["rows"]
        k = next((n for n, r in enumerate(rows) if r["item"] == item), None)
        if k is None:
            rows.append({"item": item, "results": [[986, 100]]})   # Glass, as a start
            k = len(rows) - 1
            self._set_dirty(True)
        self._fill(k)

    def _remove(self):
        k = self.rows.currentRow()
        if k < 0 or self.state.base_row(self.state.doc["rows"][k]["item"]) is not None:
            return
        del self.state.doc["rows"][k]
        self._fill(max(k - 1, 0))
        self._set_dirty(True)

    def _undo(self):
        k = self.rows.currentRow()
        if k < 0:
            return
        row = self.state.doc["rows"][k]
        b = self.state.base_row(row["item"])
        if b is not None:
            row["results"] = copy.deepcopy(b["results"])
            self._fill(k)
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
            QMessageBox.warning(self, "Can't save", "This mod's appraisal changes don't apply:\n" + self.error)
            return False
        for r in self.state.doc["rows"]:
            if not self.state.changed(r):
                continue
            t = sum(c for _, c in r["results"])
            if not r["results"] or t != 100:
                QMessageBox.warning(self, "Appraisal", f"{self.data.item_name(r['item'])}: the chances add up "
                                                       f"to {t}%; they must add up to 100%.")
                return False
        value = self.state.patch()
        if value:
            self.mod.doc["identify"] = value
        else:
            self.mod.doc.pop("identify", None)
        self.mod.save()
        self._set_dirty(False)
        return True
