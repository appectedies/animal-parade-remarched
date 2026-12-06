"""Seed mix editor (a dialog from the Crops tab): which crops each seed mix grows and how likely each
is, and new seed mixes. Writes the mod's "seed_mixes" (apmod/seed_mixes.py); the native port runs
them, Dolphin plants seed mixes as the game does."""

import copy

from PySide6.QtCore import Qt, QTimer
from PySide6.QtGui import QColor
from PySide6.QtWidgets import (QAbstractItemView, QCheckBox, QComboBox, QDialog, QDialogButtonBox,
                               QHBoxLayout, QHeaderView, QLabel, QMessageBox, QPushButton, QSpinBox,
                               QTableWidget, QTableWidgetItem, QVBoxLayout)

from apmod import seed_mixes as sm
from .widgets import ItemPicker

GREY = QColor(140, 140, 140)
SEASON_CHOICES = [("The game's own (spring, summer or fall)", None), ("Spring crops", "spring"),
                  ("Summer crops", "summer"), ("Fall crops", "fall"), ("Winter crops", "winter")]


def chances(rule, item, crops):
    """[(row, weight, percent)] a mix grows."""
    m = sm.members(rule or {}, item, crops)
    total = sum(w for _, w in m)
    return [(r, w, 100 * w / total) for r, w in m] if total else []


def mix_summary(mixes, row, crops, name):
    """Which seed mixes grow a crop row, as text ("" when none)."""
    out = []
    items = sorted(set(sm.GAME_MIXES) | {int(k) for k in mixes})
    for item in items:
        for r, _w, pct in chances(mixes.get(str(item), {}), item, crops):
            if r == row:
                out.append(f"{name(item)} ({pct:.0f}%)")
    return ", ".join(out)


class SeedMixDialog(QDialog):
    def __init__(self, data, mixes, crops, start=None, parent=None):
        super().__init__(parent)
        self.setWindowTitle("Seed mixes")
        self.resize(640, 560)
        self.data, self.crops = data, crops
        self.mixes = copy.deepcopy(mixes)
        self.rows = {c["row"]: c for c in crops}
        self._loading = False
        lay = QVBoxLayout(self)
        note = QLabel("Which crops a seed mix grows and how likely each is. Each crop of the mix's season "
                      "counts 1; a higher weight makes it more likely, 0 never. <b>Native port only:</b> "
                      "in Dolphin seed mixes work as in the game.")
        note.setWordWrap(True)
        lay.addWidget(note)

        top = QHBoxLayout()
        self.mix = QComboBox()
        self.mix.currentIndexChanged.connect(self._show)
        b_new = QPushButton("New seed mix…")
        b_new.clicked.connect(self._new)
        self.b_reset = QPushButton("Back to the game's mix")
        self.b_reset.clicked.connect(self._reset)
        top.addWidget(QLabel("Mix"))
        top.addWidget(self.mix, 1)
        top.addWidget(b_new)
        top.addWidget(self.b_reset)
        lay.addLayout(top)

        row = QHBoxLayout()
        self.season = QComboBox()
        for label, key in SEASON_CHOICES:
            self.season.addItem(label, key)
        self.season.currentIndexChanged.connect(self._season)
        self.only = QCheckBox("Only the crops I list")
        self.only.toggled.connect(lambda on: self._set("only", on or None))
        self.log = QCheckBox("Log each planted tile")
        self.log.setToolTip("A line in the game's log for every tile planted, to check the odds")
        self.log.toggled.connect(lambda on: self._set("log", on or None))
        row.addWidget(QLabel("Grows"))
        row.addWidget(self.season, 1)
        row.addWidget(self.only)
        row.addWidget(self.log)
        lay.addLayout(row)

        self.table = QTableWidget(0, 3)
        self.table.setHorizontalHeaderLabels(["Crop", "Weight", "Chance"])
        self.table.verticalHeader().setVisible(False)
        self.table.setSelectionMode(QAbstractItemView.NoSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        h = self.table.horizontalHeader()
        h.setSectionResizeMode(0, QHeaderView.Stretch)
        h.setSectionResizeMode(1, QHeaderView.ResizeToContents)
        h.setSectionResizeMode(2, QHeaderView.ResizeToContents)
        lay.addWidget(self.table, 1)

        add = QHBoxLayout()
        self.pick = ItemPicker(data, shared=True)
        b_add = QPushButton("Add this crop")
        b_add.clicked.connect(self._add)
        add.addWidget(QLabel("Add a crop (its seed)"))
        add.addWidget(self.pick, 1)
        add.addWidget(b_add)
        lay.addLayout(add)
        self.status = QLabel()
        self.status.setWordWrap(True)
        lay.addWidget(self.status)
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(self._ok)
        bb.rejected.connect(self.reject)
        lay.addWidget(bb)
        self._fill_mixes(start)

    # ---- helpers
    def name(self, item):
        return self.data.item_name(item)

    def item(self):
        return self.mix.currentData()

    def rule(self, create=False):
        key = str(self.item())
        if create and key not in self.mixes:
            self.mixes[key] = {}
        return self.mixes.get(key, {})

    def _fill_mixes(self, select=None):
        self._loading = True
        cur = select if select is not None else self.item()
        self.mix.clear()
        for item in sorted(set(sm.GAME_MIXES) | {int(k) for k in self.mixes if str(k).isdigit()}):
            changed = str(item) in self.mixes
            self.mix.addItem(f"{item}  {self.name(item)}" + ("  (changed)" if changed else ""), item)
        self.mix.setCurrentIndex(max(self.mix.findData(cur), 0))
        self._loading = False
        self._show()

    def _show(self, *_):
        if self._loading or self.item() is None:
            return
        self._loading = True
        item, rule = self.item(), self.rule()
        self.mix.setItemText(self.mix.currentIndex(), f"{item}  {self.name(item)}"
                             + ("  (changed)" if str(item) in self.mixes else ""))
        self.season.setCurrentIndex(max(self.season.findData(rule.get("season")), 0))
        self.season.model().item(0).setEnabled(item in sm.GAME_MIXES)
        self.only.setChecked(bool(rule.get("only")))
        self.log.setChecked(bool(rule.get("log")))
        self.b_reset.setEnabled(str(item) in self.mixes)
        self.b_reset.setText("Back to the game's mix" if item in sm.GAME_MIXES else "Remove this mix")
        # every crop the mix could grow: its season's (weight 1 unless set) and the listed ones
        season = rule.get("season", sm.GAME_MIXES.get(item))
        rows = []
        if not rule.get("only") and season in sm.SEASONS:
            rows = [c["row"] for c in self.crops
                    if c["row"] < sm.GAME_ROWS and c["type"] == "crop" and c["season"] == season]
        seeds = sm.seed_rows(self.crops)
        listed = {}
        for seed, w in (rule.get("crops") or {}).items():
            r = seeds.get(int(seed)) if str(seed).isdigit() else None
            if r is not None:
                listed[r] = w
                if r not in rows:
                    rows.append(r)
        pct = {r: p for r, _w, p in chances(rule, item, self.crops)}
        self.table.setRowCount(len(rows))
        for i, r in enumerate(rows):
            c = self.rows[r]
            it = QTableWidgetItem(f"{self.name(c['seed'])} → {self.name(c['harvest'][0])}")
            it.setData(Qt.UserRole, c["seed"])
            self.table.setItem(i, 0, it)
            spin = QSpinBox()
            spin.setRange(0, 1000)
            spin.setValue(int(listed.get(r, 1)))
            spin.setSpecialValueText("never")
            spin.valueChanged.connect(lambda v, seed=c["seed"], r=r: self._weight(seed, r, v))
            self.table.setCellWidget(i, 1, spin)
            p = QTableWidgetItem(f"{pct[r]:.0f}%" if r in pct else "—")
            if r not in pct:
                p.setForeground(GREY)
                it.setForeground(GREY)
            self.table.setItem(i, 2, p)
        problems = sm.check({str(item): rule}, self.crops) if str(item) in self.mixes else []
        self.status.setText(("<b>" + "<br>".join(problems) + "</b>") if problems else
                            ("" if str(item) in self.mixes else "The game's own mix (unchanged)."))
        self._loading = False

    # ---- editing
    def _set(self, key, value):
        if self._loading:
            return
        rule = self.rule(create=True)
        if value is None:
            rule.pop(key, None)
        else:
            rule[key] = value
        self._tidy()
        self._show()

    def _season(self, _i):
        self._set("season", self.season.currentData())

    def _weight(self, seed, row, w):
        if self._loading:
            return
        rule = self.rule(create=True)
        crops = rule.setdefault("crops", {})
        c = self.rows[row]
        season = rule.get("season", sm.GAME_MIXES.get(self.item()))
        in_season = (not rule.get("only") and row < sm.GAME_ROWS and c["type"] == "crop"
                     and c["season"] == season)
        if w == 1 and in_season:
            crops.pop(str(seed), None)
        else:
            crops[str(seed)] = w
        self._tidy()
        QTimer.singleShot(0, self._show)   # (not while the spin box that changed is still signalling)

    def _tidy(self):
        """Drop empty parts, and a game mix's rule when nothing is left."""
        key = str(self.item())
        rule = self.mixes.get(key)
        if rule is None:
            return
        if not rule.get("crops"):
            rule.pop("crops", None)
        if not rule and int(key) in sm.GAME_MIXES:
            del self.mixes[key]

    def _add(self):
        seed = self.pick.item_id()
        if seed is None or seed < 0:
            return
        if seed not in sm.seed_rows(self.crops):
            QMessageBox.information(self, "Seed mixes", f"No crop grows from {self.name(seed)}: pick a seed.")
            return
        self.rule(create=True).setdefault("crops", {})[str(seed)] = 1
        self._show()

    def _new(self):
        d = QDialog(self)
        d.setWindowTitle("New seed mix")
        l = QVBoxLayout(d)
        t = QLabel("Pick the seed item for the new mix. It must be a seed the game lets you plant: a free "
                   "seed slot (126-143, or 89) works. On the Items tab, make it a copy of a seed mix (for "
                   "example 116, Fall Seed Mix) and name it; add it to a shop to sell it.")
        t.setWordWrap(True)
        l.addWidget(t)
        p = ItemPicker(self.data, shared=True)
        p.set_item(126)
        l.addWidget(p)
        season = QComboBox()
        for label, key in SEASON_CHOICES[1:]:
            season.addItem(label, key)
        season.setCurrentIndex(3)
        l.addWidget(season)
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(d.accept)
        bb.rejected.connect(d.reject)
        l.addWidget(bb)
        if d.exec() != QDialog.Accepted or p.item_id() is None or p.item_id() < 0:
            return
        item = p.item_id()
        self.mixes.setdefault(str(item), {"season": season.currentData()})
        self._fill_mixes(item)

    def _reset(self):
        key = str(self.item())
        self.mixes.pop(key, None)
        self._fill_mixes(self.item() if int(key) in sm.GAME_MIXES else None)

    def _ok(self):
        problems = sm.check(self.mixes, self.crops)
        if problems:
            QMessageBox.warning(self, "Seed mixes", "\n".join(problems))
            return
        self.accept()
