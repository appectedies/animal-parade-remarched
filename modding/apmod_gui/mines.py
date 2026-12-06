"""Mine editor (param/dungeon/DungeonTable_*.dat): floor layout, objects, pickups, what rocks drop and
which traps they hold. Several floors can be selected and edited together. Saving writes the mod's
"mines" by in-game floor number, joining neighbouring floors with the same changes into ranges."""

import copy

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QBrush, QColor
from PySide6.QtWidgets import (QAbstractItemView, QCheckBox, QComboBox, QDoubleSpinBox, QFormLayout,
                               QGridLayout, QGroupBox, QHBoxLayout, QHeaderView, QLabel, QMessageBox,
                               QPushButton, QScrollArea, QSpinBox, QSplitter, QTableWidget, QTableWidgetItem,
                               QTabWidget, QVBoxLayout, QWidget)

from apmod import mine_dat, patch
from .widgets import ItemPicker

MINES = {"A": "Watery Cave", "B": "Garmon Upper Mines", "C": "Garmon Lower Mine", "D": "Fugue Forest"}
FIELDS = sorted(mine_dat.EDITABLE)
EDITED = QColor(220, 170, 40, 80)
EMPTY = 0xFFFF

LAYOUT = [("map_size", "Floor size", 0, 255, "8-14; 14 gives a visibly larger floor"),
          ("visit_chance", "Visit chance %", 0, 65535, "A % rolled for each floor on entering the mine (what it decides: unknown)")]
OBJECTS = [("ore_rocks", "Ore rocks"), ("crystal_rocks", "Crystal rocks"), ("pitfalls", "Pitfalls"),
           ("water_jets", "Water jets"), ("stones", "Stones"), ("small_rocks", "Small rocks"),
           ("large_rocks", "Large rocks"), ("hali_trees_a", "Hali trees"), ("hali_trees_b", "Hali trees (B)"),
           ("unknown_18", "Unknown (no model)")]
PICKUPS = [("common_mushrooms", "Common Mushrooms"), ("mushrooms", "Mushrooms"), ("toadstools", "Toadstools"),
           ("fugue_mushrooms", "Fugue Mushrooms"), ("bananas", "Bananas"), ("bananas_b", "Bananas (2nd byte)"),
           ("pearl", "Pearl spot"), ("black_pearl", "Black Pearl spot")]


def load_base(files, mine):
    doc = mine_dat.parse((files / f"param/dungeon/DungeonTable_{mine}.dat").read_bytes(), mine)
    for f in doc["floors"]:
        f.pop("_raw", None)
    return doc


def floor_changes(a, b):
    return {k: copy.deepcopy(a[k]) for k in FIELDS if k in a and a[k] != b.get(k)}


def ranges(changes_by_floor):
    """{floor: changes} -> {"a-b": changes}, joining neighbouring floors with the same changes."""
    out, run = {}, None
    for f in sorted(changes_by_floor):
        ch = changes_by_floor[f]
        if run and run[1] == f - 1 and run[2] == ch:
            run = (run[0], f, ch)
            continue
        if run:
            out[f"{run[0]}" if run[0] == run[1] else f"{run[0]}-{run[1]}"] = run[2]
        run = (f, f, ch)
    if run:
        out[f"{run[0]}" if run[0] == run[1] else f"{run[0]}-{run[1]}"] = run[2]
    return out


class State:
    def __init__(self, bases, mod_mines, mod_name="mod"):
        self.bases = bases
        self.docs = {}
        for mine, base in bases.items():
            doc = copy.deepcopy(base)
            for k, ch in (mod_mines or {}).items():
                if k.upper() == mine:
                    patch.apply_mine(doc, ch, mod_name, mine)
            self.docs[mine] = doc

    def floor(self, mine, number):
        return next(f for f in self.docs[mine]["floors"] if f["floor"] == number)

    def base_floor(self, mine, number):
        return next(f for f in self.bases[mine]["floors"] if f["floor"] == number)

    def changed(self, mine, number):
        return floor_changes(self.floor(mine, number), self.base_floor(mine, number))

    def patch(self):
        out = {}
        for mine in sorted(self.docs):
            per = {f["floor"]: ch for f in self.docs[mine]["floors"] if (ch := self.changed(mine, f["floor"]))}
            if per:
                out[mine] = ranges(per)
        return out


class DropTable(QWidget):
    """A rock kind's drops: the chance of nothing, trap chance, and item + weight per slot."""
    changed = Signal(str, object)   # field, value (for one slot: (index, value))

    def __init__(self, data, kind, slots):
        super().__init__()
        self.kind, self.n = kind, slots
        lay = QVBoxLayout(self)
        top = QFormLayout()
        self.rate = QSpinBox()
        self.rate.setRange(0, 255)
        self.rate.setSuffix(" %")
        self.rate.setToolTip("Chance a broken rock gives nothing; otherwise it gives an item, picked by "
                             "the weights (0 = always an item)")
        self.trap = QSpinBox()
        self.trap.setRange(0, 255)
        self.trap.setSuffix(" %")
        self.trap.setToolTip("Chance a broken rock is a trap instead (which trap: the Traps tab)")
        top.addRow("Gives nothing", self.rate)
        top.addRow("Is a trap", self.trap)
        self.rate.valueChanged.connect(lambda v: self.changed.emit(f"{kind}_nothing", v))
        self.trap.valueChanged.connect(lambda v: self.changed.emit(f"{kind}_trap", v))
        lay.addLayout(top)
        self.sum = QLabel()
        lay.addWidget(self.sum)
        grid = QGridLayout()
        grid.addWidget(QLabel("Item"), 0, 0)
        grid.addWidget(QLabel("Weight %"), 0, 1)
        self.items, self.weights = [], []
        for k in range(slots):
            p = ItemPicker(data, empty="(empty)", shared=True)
            p.picked.connect(lambda v, k=k: self.changed.emit(f"{kind}_items", (k, EMPTY if v < 0 else v)))
            w = QSpinBox()
            w.setRange(0, 255)
            w.valueChanged.connect(lambda v, k=k: self.changed.emit(f"{kind}_weights", (k, v)))
            grid.addWidget(p, k + 1, 0)
            grid.addWidget(w, k + 1, 1)
            self.items.append(p)
            self.weights.append(w)
        grid.setColumnStretch(0, 1)
        lay.addLayout(grid)
        lay.addStretch(1)

    def show_floor(self, f):
        self.rate.setValue(f[f"{self.kind}_nothing"])
        self.trap.setValue(f[f"{self.kind}_trap"])
        for k in range(self.n):
            self.items[k].set_item(f[f"{self.kind}_items"][k])
            self.weights[k].setValue(f[f"{self.kind}_weights"][k])
        self.show_sum(f)

    def show_sum(self, f):
        total = sum(f[f"{self.kind}_weights"])
        self.sum.setText(f"Weights add up to {total}" + ("" if total in (0, 100) else " — they should add up to 100"))
        self.sum.setStyleSheet("" if total in (0, 100) else "color: #c03030;")


class MineEditor(QWidget):
    dirty = Signal(bool)

    COLS = ["Floor", "Kind", "Size", "Ore rocks", "Crystal rocks", "Pitfalls", "Water jets", "Mole"]

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.bases = {m: load_base(data.files, m) for m in MINES}
        self.state = State(self.bases, {})
        self._dirty = self._loading = False

        top = QHBoxLayout()
        top.addWidget(QLabel("Mine:"))
        self.mine_box = QComboBox()
        for m, name in MINES.items():
            self.mine_box.addItem(f"{m}  {name} ({len(self.bases[m]['floors'])} floors)", m)
        self.mine_box.currentIndexChanged.connect(self._fill)
        top.addWidget(self.mine_box, 1)
        top.addWidget(QLabel("Select several floors (Shift/Ctrl) to change them together."))

        self.table = QTableWidget(0, len(self.COLS))
        self.table.setHorizontalHeaderLabels(self.COLS)
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.ExtendedSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.verticalHeader().setVisible(False)
        self.table.horizontalHeader().setSectionResizeMode(QHeaderView.Stretch)
        self.table.itemSelectionChanged.connect(self._rows_picked)

        self.d_head = QLabel()
        self.d_head.setWordWrap(True)
        self.tabs = QTabWidget()
        # floor tab
        floor_w = QWidget()
        fl = QHBoxLayout(floor_w)
        col1 = QFormLayout()
        self.spins = {}
        for key, label, lo, hi, tip in LAYOUT:
            sp = QSpinBox()
            sp.setRange(lo, hi)
            sp.setToolTip(tip)
            col1.addRow(label, sp)
            self.spins[key] = sp
        self.darkness = QDoubleSpinBox()
        self.darkness.setRange(0, 1)
        self.darkness.setDecimals(3)
        self.darkness.setSingleStep(0.01)
        self.darkness.setToolTip("0.04-0.10 in the game, darker deeper down; 0.5 leaves a small circle of light")
        col1.addRow("Darkness", self.darkness)
        self.travel = (QSpinBox(), QSpinBox())
        for sp in self.travel:
            sp.setRange(0, 255)
        col1.addRow("Pitfall/jet: 1-2 floors", self.travel[0])
        col1.addRow("Pitfall/jet: 3-5 floors", self.travel[1])
        self.mole = QCheckBox("A mole appears")
        col1.addRow("", self.mole)
        col2 = QFormLayout()
        for key, label in OBJECTS:
            sp = QSpinBox()
            sp.setRange(0, 255)
            col2.addRow(label, sp)
            self.spins[key] = sp
        col3 = QFormLayout()
        for key, label in PICKUPS:
            sp = QSpinBox()
            sp.setRange(0, 255)
            col3.addRow(label, sp)
            self.spins[key] = sp
        for title, form in (("Floor", col1), ("Objects (how many)", col2), ("Pickups", col3)):
            g = QGroupBox(title)
            g.setLayout(form)
            fl.addWidget(g)
        for key, sp in self.spins.items():
            sp.valueChanged.connect(lambda v, key=key: self._edit(key, v))
        self.darkness.valueChanged.connect(lambda v: self._edit("darkness", round(v, 3)))
        self.travel[0].valueChanged.connect(lambda v: self._edit_pair("travel_distance", 0, v))
        self.travel[1].valueChanged.connect(lambda v: self._edit_pair("travel_distance", 1, v))
        self.mole.toggled.connect(lambda on: self._edit("mole", 1 if on else 0))
        self.floor_tab = floor_w
        self.tabs.addTab(floor_w, "Floor")
        # drops
        self.drops = {}
        for kind, label, n in (("rock", "Ore rock drops", 16), ("crystal", "Crystal rock drops", 16)):
            dt = DropTable(data, kind, n)
            dt.changed.connect(self._drop)
            sc = QScrollArea()
            sc.setWidgetResizable(True)
            sc.setWidget(dt)
            self.tabs.addTab(sc, label)
            self.drops[kind] = dt
        # traps
        trap_w = QWidget()
        tl = QFormLayout(trap_w)
        self.trap_sum = QLabel()
        tl.addRow(self.trap_sum)
        self.traps = []
        for k, name in enumerate(mine_dat.TRAPS_BY_SLOT):
            sp = QSpinBox()
            sp.setRange(0, 255)
            sp.valueChanged.connect(lambda v, k=k: self._drop("trap_weights", (k, v)))
            tl.addRow(f"{k}: {name}", sp)
            self.traps.append(sp)
        tl.addRow(QLabel("Which gas a trapped rock releases (both rock kinds share these weights)."))
        self.tabs.addTab(trap_w, "Traps")

        det = QWidget()
        dl = QVBoxLayout(det)
        dl.setContentsMargins(0, 0, 0, 0)
        hl = QHBoxLayout()
        hl.addWidget(self.d_head, 1)
        self.b_undo = QPushButton("Undo changes to the selected floors")
        self.b_undo.clicked.connect(self._undo)
        hl.addWidget(self.b_undo)
        dl.addLayout(hl)
        dl.addWidget(self.tabs, 1)
        self.details = det

        split = QSplitter(Qt.Vertical)
        split.addWidget(self.table)
        split.addWidget(det)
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
        mines = (mod.doc.get("mines") if mod else None) or {}
        try:
            self.state = State(self.bases, mines, mod.name if mod else "mod")
        except (patch.PatchError, ValueError, KeyError) as e:
            self.state, self.error = State(self.bases, {}), str(e)
        if mines and not self.error:
            first = sorted(k.upper() for k in mines)[0]
            self.mine_box.blockSignals(True)
            self.mine_box.setCurrentIndex(max(self.mine_box.findData(first), 0))
            self.mine_box.blockSignals(False)
        others = [m.name for m in all_mods if m is not mod and m.enabled and m.doc.get("mines")]
        note = ("Also changing mines: " + ", ".join(others) + ".") if others else ""
        if self.error:
            note = f"This mod's mine changes don't apply: {self.error}"
        self.note.setText(note)
        self._fill()
        self._set_dirty(False)

    def mine(self):
        return self.mine_box.currentData()

    def _floors(self):
        return sorted(self.state.docs[self.mine()]["floors"], key=lambda f: f["floor"])

    def _fill(self):
        self._loading = True
        floors = self._floors()
        self.table.setRowCount(len(floors))
        for i, f in enumerate(floors):
            self._fill_row(i, f)
        self._loading = False
        self.table.selectRow(0)
        self._rows_picked()

    def _fill_row(self, i, f):
        ch = self.state.changed(self.mine(), f["floor"])
        cells = [f"{f['floor']}F", "fixed (hand-made)" if f["fixed"] else "random", str(f["map_size"]),
                 str(f["ore_rocks"]), str(f["crystal_rocks"]), str(f["pitfalls"]), str(f["water_jets"]),
                 "yes" if f["mole"] else ""]
        keys = [None, None, "map_size", "ore_rocks", "crystal_rocks", "pitfalls", "water_jets", "mole"]
        for c, text in enumerate(cells):
            it = QTableWidgetItem(text)
            it.setTextAlignment(Qt.AlignCenter)
            if keys[c] in ch or (c == 0 and ch):
                it.setBackground(EDITED)
            if f["fixed"]:
                it.setForeground(QBrush(QColor(140, 140, 140)))
            self.table.setItem(i, c, it)

    def selected(self):
        floors = self._floors()
        rows = sorted({ix.row() for ix in self.table.selectionModel().selectedRows()}) if self.table.selectionModel() else []
        return [floors[r] for r in rows]

    def _rows_picked(self):
        sel = self.selected()
        self.details.setEnabled(bool(sel))
        if not sel:
            return
        f = sel[0]
        self._loading = True
        nums = [s["floor"] for s in sel]
        head = f"<b>{MINES[self.mine()]}, floor {nums[0]}</b>" if len(sel) == 1 else \
            f"<b>{len(sel)} floors</b> ({', '.join(map(str, nums[:12]))}{'…' if len(nums) > 12 else ''}): " \
            f"showing floor {nums[0]}; a change sets that value on every selected floor"
        if all(s["fixed"] for s in sel):
            head += " — hand-made floors: only rock drops and traps apply"
        self.d_head.setText(head)
        self.floor_tab.setEnabled(not all(s["fixed"] for s in sel))
        for key, sp in self.spins.items():
            sp.setValue(int(f[key]))
        self.darkness.setValue(f["darkness"])
        self.travel[0].setValue(f["travel_distance"][0])
        self.travel[1].setValue(f["travel_distance"][1])
        self.mole.setChecked(bool(f["mole"]))
        for dt in self.drops.values():
            dt.show_floor(f)
        for k, sp in enumerate(self.traps):
            sp.setValue(f["trap_weights"][k])
        self._trap_sum(f)
        self.b_undo.setEnabled(any(self.state.changed(self.mine(), s["floor"]) for s in sel))
        self._loading = False

    def _trap_sum(self, f):
        total = sum(f["trap_weights"])
        self.trap_sum.setText(f"Weights add up to {total}" + ("" if total in (0, 100) else " — they should add up to 100"))
        self.trap_sum.setStyleSheet("" if total in (0, 100) else "color: #c03030;")

    # ---- editing (every selected floor)
    def _apply(self, fn):
        if self._loading:
            return
        sel = self.selected()
        if not sel:
            return
        for f in sel:
            fn(f)
        floors = self._floors()
        for f in sel:
            self._fill_row(floors.index(f), f)
        self.b_undo.setEnabled(True)
        self._set_dirty(True)

    def _edit(self, key, value):
        self._apply(lambda f: f.__setitem__(key, value))

    def _edit_pair(self, key, k, value):
        def fn(f):
            pair = list(f[key])
            pair[k] = value
            f[key] = pair
        self._apply(fn)

    def _drop(self, key, value):
        if isinstance(value, tuple):
            k, v = value

            def fn(f):
                vals = list(f[key])
                vals[k] = v
                f[key] = vals
            self._apply(fn)
        else:
            self._apply(lambda f: f.__setitem__(key, value))
        sel = self.selected()
        if sel and not self._loading:
            for dt in self.drops.values():
                dt.show_sum(sel[0])
            self._trap_sum(sel[0])

    def _undo(self):
        mine = self.mine()
        for f in self.selected():
            base = self.state.base_floor(mine, f["floor"])
            f.update(copy.deepcopy(base))
        floors = self._floors()
        for i, f in enumerate(floors):
            self._fill_row(i, f)
        self._rows_picked()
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
            QMessageBox.warning(self, "Can't save", "This mod's mine changes don't apply:\n" + self.error)
            return False
        out = self.state.patch()
        if out:
            self.mod.doc["mines"] = out
        else:
            self.mod.doc.pop("mines", None)
        self.mod.save()
        self._set_dirty(False)
        return True
