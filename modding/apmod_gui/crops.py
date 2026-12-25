"""Crop editor (param/crop/crp.dat): season, regrowing, harvest items, days per growth stage and
field models per crop row; saving writes the mod's "crops" (only what differs from the disc, or from
the row a new crop copies)."""

import copy

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QBrush, QColor
from PySide6.QtWidgets import (QAbstractItemView, QCheckBox, QComboBox, QDialog, QDialogButtonBox,
                               QFormLayout, QGridLayout, QGroupBox, QHBoxLayout, QHeaderView, QLabel,
                               QLineEdit, QMessageBox, QPushButton, QScrollArea, QSpinBox, QSplitter,
                               QTableWidget, QTableWidgetItem, QVBoxLayout, QWidget)

from apmod import crp_dat, patch
from .widgets import ItemPicker
from . import env, seed_mixes as mixui

FIELDS = ["type", "season", "regrows", "harvest", "stage_count", "stage_days", "models", "model_groups",
          "model_flag", "seed"]
FREE_ROWS = [19] + list(range(55, 74))
SPECIAL = {54: "withered crop (not free: the game uses it by number)"}
QUALITIES = ["Decent", "Good", "Perfect", "Shining"]
SPEEDS = 5
EDITED = QColor(220, 170, 40, 80)
NEW = QColor(80, 170, 90, 70)


def load_base(files):
    return crp_dat.parse((files / "param/crop/crp.dat").read_bytes())


class State:
    def __init__(self, base, mod_crops, mod_name="mod"):
        self.base = base
        self.doc = copy.deepcopy(base)
        patch.apply_crops(self.doc, mod_crops or {}, mod_name)
        self.copy_from = {int(k): int(v["copy_from"]) for k, v in (mod_crops or {}).items()
                          if isinstance(v, dict) and "copy_from" in v}

    def reference(self, row):
        src = self.copy_from.get(row, row)
        ref = copy.deepcopy(self.base["crops"][src])
        ref["row"] = row
        return ref

    def changed(self, row):
        ref, c = self.reference(row), self.doc["crops"][row]
        out = {f for f in FIELDS if c.get(f) != ref.get(f)}
        if row in self.copy_from:
            out.add("copy_from")
        return out

    def make_copy(self, row, src):
        c = copy.deepcopy(self.base["crops"][src])
        c["row"] = row
        if c["seed"] >= 0 and c["type"] in ("crop", "flower", "grass"):
            c["seed"] = 70 + row
        self.doc["crops"][row] = c
        self.copy_from[row] = src

    def undo(self, row):
        self.doc["crops"][row] = copy.deepcopy(self.base["crops"][row])
        self.copy_from.pop(row, None)

    def patch(self):
        out = {}
        for row in range(len(self.doc["crops"])):
            ch = self.changed(row)
            if not ch:
                continue
            c, entry = self.doc["crops"][row], {}
            if row in self.copy_from:
                entry["copy_from"] = self.copy_from[row]
            for f in FIELDS:
                if f in ch:
                    v = copy.deepcopy(c[f])
                    if f == "stage_days" and all(r == v[0] for r in v):
                        v = v[0]          # one row stands for every growth speed
                    entry[f] = v
            out[str(row)] = entry
        return out


def days_text(c):
    totals = sorted({sum(r) for r in c["stage_days"]})
    if not totals or c["stage_count"] == 0:
        return ""
    return f"{totals[0]}" if len(totals) == 1 else f"{totals[0]}–{totals[-1]}"


class CropEditor(QWidget):
    dirty = Signal(bool)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.base = load_base(data.files)
        self.state = State(self.base, {})
        self.mixes = {}
        self._dirty = self._loading = False

        top = QHBoxLayout()
        self.filter = QLineEdit()
        self.filter.setPlaceholderText("Filter by seed or harvest")
        self.filter.textChanged.connect(self._apply_filter)
        self.kind = QComboBox()
        for label, key in [("Crops, flowers and grass", "plants"), ("Trees", "tree"), ("Free rows (for new crops)", "free"),
                           ("Everything", None)]:
            self.kind.addItem(label, key)
        self.kind.currentIndexChanged.connect(self._apply_filter)
        self.only_changed = QCheckBox("Only this mod's")
        self.only_changed.toggled.connect(self._apply_filter)
        top.addWidget(self.filter, 1)
        top.addWidget(self.kind)
        top.addWidget(self.only_changed)
        self.b_mixes = QPushButton("Seed mixes… (port only)" if env.STANDALONE else "Seed mixes…")
        self.b_mixes.setToolTip("Which crops each seed mix grows, and new seed mixes (native port)")
        self.b_mixes.clicked.connect(self._edit_mixes)
        top.addWidget(self.b_mixes)

        self.table = QTableWidget(0, 7)
        self.table.setHorizontalHeaderLabels(["Row", "Seed", "Harvest", "Type", "Season", "Regrows", "Days"])
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SingleSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.verticalHeader().setVisible(False)
        h = self.table.horizontalHeader()
        for c in range(7):
            h.setSectionResizeMode(c, QHeaderView.Stretch if c in (1, 2) else QHeaderView.ResizeToContents)
        self.table.itemSelectionChanged.connect(self._row_picked)

        det = QWidget()
        dl = QHBoxLayout(det)
        dl.setContentsMargins(0, 0, 0, 0)
        left = QWidget()
        form = QFormLayout(left)
        form.setContentsMargins(0, 0, 0, 0)
        self.d_head = QLabel()
        self.d_head.setWordWrap(True)
        form.addRow(self.d_head)
        self.d_type = QComboBox()
        for code, name in sorted(crp_dat.TYPES.items()):
            self.d_type.addItem(name.replace("_", " ").capitalize(), name)
        self.d_type.currentIndexChanged.connect(lambda: self._edit("type", self.d_type.currentData()))
        self.d_season = QComboBox()
        for s in ("spring", "summer", "fall", "winter", "none"):
            self.d_season.addItem(s.capitalize(), s)
        self.d_season.currentIndexChanged.connect(lambda: self._edit("season", self.d_season.currentData()))
        self.d_regrows = QCheckBox("Regrows after harvest")
        self.d_regrows.toggled.connect(lambda on: self._edit("regrows", on))
        form.addRow("Type", self.d_type)
        form.addRow("Season", self.d_season)
        form.addRow("", self.d_regrows)
        self.d_harvest = []
        for q in range(4):
            p = ItemPicker(data, empty="(none)", shared=True)
            p.picked.connect(lambda v, q=q: self._harvest(q, v))
            form.addRow(f"{QUALITIES[q]} harvest", p)
            self.d_harvest.append(p)
        self.d_seed = QLabel()
        self.d_seed.setWordWrap(True)
        form.addRow("Seed", self.d_seed)
        self.d_mix = QLabel()
        self.d_mix.setWordWrap(True)
        form.addRow("In seed mixes", self.d_mix)
        row = QHBoxLayout()
        self.b_copy = QPushButton("Make a new crop from…")
        self.b_copy.clicked.connect(self._copy)
        self.b_undo = QPushButton("Undo changes to this row")
        self.b_undo.clicked.connect(self._undo)
        row.addWidget(self.b_copy)
        row.addWidget(self.b_undo)
        row.addStretch(1)
        form.addRow(row)

        right = QWidget()
        rl = QVBoxLayout(right)
        rl.setContentsMargins(0, 0, 0, 0)
        gbox = QGroupBox("Days per growth stage")
        gl = QVBoxLayout(gbox)
        sc = QHBoxLayout()
        sc.addWidget(QLabel("Stages"))
        self.d_stages = QSpinBox()
        self.d_stages.setRange(0, 5)
        self.d_stages.setToolTip("Growth stages: 5 for crops, 3 for flowers, herbs and grass")
        self.d_stages.valueChanged.connect(lambda v: self._edit("stage_count", v))
        sc.addWidget(self.d_stages)
        sc.addStretch(1)
        self.d_same = QCheckBox("Same for every growth speed")
        self.d_same.setToolTip("A crop has 5 rows of days, one per growth speed; their totals are the "
                               "\"Days: 5-7\" range in the Crop List")
        self.d_same.toggled.connect(self._same_toggled)
        sc.addWidget(self.d_same)
        gl.addLayout(sc)
        grid = QGridLayout()
        self.days = []
        for c in range(1, 6):
            grid.addWidget(QLabel(f"Stage {c}"), 0, c)
        grid.addWidget(QLabel("Total"), 0, 6)
        self.totals = []
        for r in range(SPEEDS):
            lab = QLabel(f"Speed {r + 1}")
            grid.addWidget(lab, r + 1, 0)
            row_spins = []
            for c in range(1, 6):
                sp = QSpinBox()
                sp.setRange(0, 99)
                sp.valueChanged.connect(lambda v, r=r, c=c: self._day(r, c, v))
                grid.addWidget(sp, r + 1, c)
                row_spins.append(sp)
            t = QLabel()
            grid.addWidget(t, r + 1, 6)
            self.totals.append((lab, t))
            self.days.append(row_spins)
        gl.addLayout(grid)
        rl.addWidget(gbox)
        mbox = QGroupBox("Field models (one per stage; stage 0 is the planted seed)")
        ml = QGridLayout(mbox)
        ml.addWidget(QLabel("Model"), 1, 0)
        ml.addWidget(QLabel("Group"), 2, 0)
        self.d_models, self.d_groups = [], []
        for c in range(6):
            ml.addWidget(QLabel(str(c)), 0, c + 1)
            m = QSpinBox()
            m.setRange(-1, 9999)
            m.valueChanged.connect(lambda v, c=c: self._model("models", c, v))
            g = QSpinBox()
            g.setRange(-1, 9)
            g.valueChanged.connect(lambda v, c=c: self._model("model_groups", c, v))
            ml.addWidget(m, 1, c + 1)
            ml.addWidget(g, 2, c + 1)
            self.d_models.append(m)
            self.d_groups.append(g)
        note = QLabel("Models are numbers in the season's crop model archive (cg/3d/crp; turnip 37-41, "
                      "strawberry 102-106), -1 for none. A crop must use models from its season's archive.")
        note.setWordWrap(True)
        ml.addWidget(note, 3, 0, 1, 7)
        rl.addWidget(mbox)
        rl.addStretch(1)

        dl.addWidget(left, 2)
        dl.addWidget(right, 3)
        self.details = det
        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setWidget(det)
        split = QSplitter(Qt.Vertical)
        split.addWidget(self.table)
        split.addWidget(scroll)
        split.setStretchFactor(0, 2)
        split.setStretchFactor(1, 3)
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
        try:
            self.state = State(self.base, (mod.doc.get("crops") if mod else None) or {}, mod.name if mod else "mod")
        except (patch.PatchError, ValueError, KeyError) as e:
            self.state, self.error = State(self.base, {}), str(e)
        self.mixes = copy.deepcopy((mod.doc.get("seed_mixes") if mod else None) or {})
        others = [m.name for m in all_mods if m is not mod and m.enabled and m.doc.get("crops")]
        note = ("Also changing crops: " + ", ".join(others) + ". ") if others else ""
        note += "Changing a crop doesn't change its Crop List page or seed description: edit those texts too."
        if self.error:
            note = f"This mod's crops don't apply: {self.error}"
        self.note.setText(note)
        self._fill()
        self._set_dirty(False)

    def _name(self, i):
        return self.data.item_name(i) if i is not None and i >= 0 else ""

    def _is_free(self, row):
        c = self.state.doc["crops"][row]
        return row in FREE_ROWS and c["seed"] < 0

    def _fill(self):
        self._loading = True
        n = len(self.state.doc["crops"])
        self.table.setRowCount(n)
        for i in range(n):
            self._fill_row(i)
        self._loading = False
        self._apply_filter()
        self._row_picked()

    def _fill_row(self, i):
        c = self.state.doc["crops"][i]
        free = self._is_free(i)
        if free:
            cells = [str(i), "(free row for a new crop)", "", "", "", "", ""]
        else:
            harvest = next((h for h in c["harvest"] if h >= 0), -1)
            seed = self._name(c["seed"]) or SPECIAL.get(i, "(no seed)")
            cells = [str(i), seed, self._name(harvest), c["type"].replace("_", " "), c["season"],
                     "yes" if c["regrows"] else "", days_text(c)]
        ch = self.state.changed(i)
        new = i in self.state.copy_from
        cols = {2: "harvest", 3: "type", 4: "season", 5: "regrows", 6: "stage_days"}
        for col, text in enumerate(cells):
            it = QTableWidgetItem(text)
            if col in (0, 6):
                it.setTextAlignment(Qt.AlignRight | Qt.AlignVCenter)
            if new:
                it.setBackground(NEW)
            elif cols.get(col) in ch or (col == 1 and ch - set(cols.values())):
                it.setBackground(EDITED)
            if free or (c["seed"] < 0 and not ch):
                it.setForeground(QBrush(QColor(140, 140, 140)))
            self.table.setItem(i, col, it)

    def _apply_filter(self):
        t = self.filter.text().lower()
        kind = self.kind.currentData()
        only = self.only_changed.isChecked()
        for i, c in enumerate(self.state.doc["crops"]):
            free = self._is_free(i)
            if kind == "free":
                show = free
            elif kind == "plants":
                show = c["type"] != "tree" and (c["seed"] >= 0 or bool(self.state.changed(i)))
            elif kind == "tree":
                show = c["type"] == "tree" and c["seed"] >= 0
            else:
                show = True
            if show and only:
                show = bool(self.state.changed(i))
            if show and t:
                show = t == str(i) or any(t in (self.table.item(i, k).text().lower()) for k in (1, 2))
            self.table.setRowHidden(i, not show)

    # ---- editing
    def current(self):
        sel = self.table.selectionModel().selectedRows() if self.table.selectionModel() else []
        return sel[0].row() if sel else None

    def _row_picked(self):
        i = self.current()
        self._loading = True
        self.details.setEnabled(i is not None)
        if i is not None:
            c = self.state.doc["crops"][i]
            head = f"<b>Crop row {i}</b>"
            if i in self.state.copy_from:
                head += f" — a new crop copied from row {self.state.copy_from[i]}"
            elif self._is_free(i):
                head += " — free. Use \"Make a new crop from…\" to start one from an existing crop."
            elif i in SPECIAL:
                head += f" — {SPECIAL[i]}"
            elif c["type"] == "tree":
                head += " — trees have one row per season; the row with the fruit is its harvest season"
            self.d_head.setText(head)
            self.d_type.setCurrentIndex(self.d_type.findData(c["type"]))
            self.d_season.setCurrentIndex(self.d_season.findData(c["season"]))
            self.d_regrows.setChecked(bool(c["regrows"]))
            for q, p in enumerate(self.d_harvest):
                p.set_item(c["harvest"][q] if q < len(c["harvest"]) else -1)
            if c["seed"] >= 0:
                seed = f"item {c['seed']}, {self._name(c['seed'])}"
                if self._name(c["seed"]).startswith("アイテム"):
                    seed += (" — an unused item: on the Items tab, make it a copy of a similar seed and name it "
                             "(set its Advanced \"link\" to this row)")
                self.d_seed.setText(seed)
            else:
                self.d_seed.setText("none")
            self.d_stages.setValue(c["stage_count"])
            days = c["stage_days"]
            same = all(r == days[0] for r in days)
            self.d_same.setChecked(same)
            self._show_days(c)
            for k in range(6):
                self.d_models[k].setValue(c["models"][k])
                self.d_groups[k].setValue(c["model_groups"][k])
            self.d_mix.setText(mixui.mix_summary(self.mixes, i, self.state.doc["crops"], self._name) or "none")
            self.b_undo.setEnabled(bool(self.state.changed(i)))
            self.b_copy.setEnabled(self._is_free(i) or i in self.state.copy_from)
        self._loading = False

    def _show_days(self, c):
        same = self.d_same.isChecked()
        for r in range(SPEEDS):
            row = c["stage_days"][r]
            for k in range(5):
                sp = self.days[r][k]
                sp.setValue(row[k + 1] if k + 1 < len(row) else 0)
                sp.setVisible(not same or r == 0)
                sp.setEnabled(k < max(c["stage_count"], 1))
            lab, tot = self.totals[r]
            lab.setVisible(not same or r == 0)
            lab.setText("All speeds" if same and r == 0 else f"Speed {r + 1}")
            tot.setVisible(not same or r == 0)
            tot.setText(f"{sum(row)} days")

    def _same_toggled(self, on):
        if self._loading:
            return
        i = self.current()
        if i is None:
            return
        c = self.state.doc["crops"][i]
        if on:
            c["stage_days"] = [list(c["stage_days"][0]) for _ in range(SPEEDS)]
            self._changed(i)
        self._show_days(c)

    def _day(self, r, k, v):
        if self._loading:
            return
        i = self.current()
        if i is None:
            return
        c = self.state.doc["crops"][i]
        days = copy.deepcopy(c["stage_days"])
        rows = range(SPEEDS) if self.d_same.isChecked() else [r]
        for rr in rows:
            days[rr][k] = v      # k: the stage (1-5); index 0 is always 0
        c["stage_days"] = days
        self._changed(i)
        loading, self._loading = self._loading, True
        self._show_days(c)
        self._loading = loading

    def _edit(self, field, value):
        if self._loading:
            return
        i = self.current()
        if i is None:
            return
        self.state.doc["crops"][i][field] = value
        self._changed(i)
        if field == "stage_count":
            loading, self._loading = self._loading, True
            self._show_days(self.state.doc["crops"][i])
            self._loading = loading

    def _harvest(self, q, v):
        if self._loading:
            return
        i = self.current()
        if i is None:
            return
        h = list(self.state.doc["crops"][i]["harvest"])
        h[q] = v
        self.state.doc["crops"][i]["harvest"] = h
        self._changed(i)

    def _model(self, field, k, v):
        if self._loading:
            return
        i = self.current()
        if i is None:
            return
        vals = list(self.state.doc["crops"][i][field])
        vals[k] = v
        self.state.doc["crops"][i][field] = vals
        self._changed(i)

    def _copy(self):
        i = self.current()
        if i is None:
            return
        dlg = QDialog(self)
        dlg.setWindowTitle("New crop")
        form = QFormLayout(dlg)
        box = QComboBox()
        for r, c in enumerate(self.base["crops"]):
            if c["seed"] >= 0 and c["type"] in ("crop", "flower", "grass"):
                box.addItem(f"{r}  {self._name(c['seed'])}", r)
        form.addRow("Copy", box)
        form.addRow(QLabel(f"Row {i} becomes a copy (season, days, harvest, models); its seed is item {70 + i}.\n"
                           "Then change what you like, and set up the seed and harvest items on the Items tab."))
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(dlg.accept)
        bb.rejected.connect(dlg.reject)
        form.addRow(bb)
        if dlg.exec() != QDialog.Accepted:
            return
        self.state.make_copy(i, box.currentData())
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
        self._set_dirty(True)

    def _edit_mixes(self):
        d = mixui.SeedMixDialog(self.data, self.mixes, self.state.doc["crops"], parent=self)
        if d.exec() == QDialog.Accepted and d.mixes != self.mixes:
            self.mixes = d.mixes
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
            QMessageBox.warning(self, "Can't save", "This mod's crops don't apply, so they weren't changed:\n" + self.error)
            return False
        out = self.state.patch()
        try:   # the build's own checks (seed numbers, rows that can't hold a crop...)
            patch.apply_crops(copy.deepcopy(self.base), out, self.mod.name)
        except (patch.PatchError, ValueError) as e:
            QMessageBox.warning(self, "Can't save the crops", str(e))
            return False
        if out:
            self.mod.doc["crops"] = out
        else:
            self.mod.doc.pop("crops", None)
        if self.mixes:
            self.mod.doc["seed_mixes"] = self.mixes
        else:
            self.mod.doc.pop("seed_mixes", None)
        self.mod.save()
        self._set_dirty(False)
        return True
