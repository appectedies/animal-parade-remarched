"""Fishing editor (apmod/fishing_dat.py): what each fishing area holds, the fish themselves (when they
bite, how big, how often), and the boxes on the maps that say which area the water is. Saving
writes the mod's "fishing" section (fish, areas, boxes, new_boxes) with only what differs from the
game."""

import copy

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QColor
from PySide6.QtWidgets import (QAbstractItemView, QCheckBox, QComboBox, QDoubleSpinBox, QFormLayout, QGridLayout,
                               QGroupBox, QHBoxLayout, QHeaderView, QLabel, QListWidget, QListWidgetItem,
                               QMessageBox, QPushButton, QSpinBox, QSplitter, QTableWidget, QTableWidgetItem,
                               QTabWidget, QVBoxLayout, QWidget)

from apmod import fishing_dat as fd
from apmod.schedule import map_names
from .widgets import ItemPicker

EDITED = QColor(220, 170, 40, 80)


def mkey(cat, n):
    """A map as combo-box data (Qt doesn't match Python tuples there)."""
    return f"{cat},{n}"


def unkey(k):
    cat, n = k.split(",")
    return int(cat), int(n)
NONE = QColor(0, 0, 0, 0)
SLOTS = 8
FISH_FIELDS = ("item", "weight", "class", "size", "fight_a", "fight_b", "f_c")
WHEN_KINDS = (("weather", fd.WEATHER), ("time", fd.TIMES), ("season", fd.SEASONS))
TIME_HOURS = {"morning": "5-7", "day": "8-14", "evening": "15-18", "night": "19-4"}
BOX_COLS = ["Map", "Box", "Area", "Centre x", "y", "z", "Size x", "y", "z", "Turn"]


def load_base(files):
    param = fd.parse_param((files / "param/fishing/fish_param.dat").read_bytes())
    table = fd.parse_table((files / "param/fishing/fish_table.dat").read_bytes())
    return param, table, fd.areas(files)


class State:
    """The game's fishing with one mod's "fishing" applied. Areas keep None for an empty slot."""

    def __init__(self, base, section, mod_name="mod"):
        self.base_param, self.base_table, self.base_boxes = base
        self.param = copy.deepcopy(self.base_param)
        self.table = copy.deepcopy(self.base_table)
        fd.apply_fishing(self.param, self.table, section or {}, mod_name)
        self.boxes = copy.deepcopy(self.base_boxes)
        by_name = {b["name"]: b for b in self.boxes}
        for name, ch in ((section or {}).get("boxes") or {}).items():
            if name not in by_name:
                raise fd.FishingError(f"box {name}: no such box")
            b = by_name[name]
            for k, v in ch.items():
                if k == "yaw":
                    b["yaw"] = float(v)
                elif k in ("centre", "size"):
                    b[k] = [float(x) for x in v]
                elif k == "row":
                    b["row"] = int(v)
                else:
                    raise fd.FishingError(f"box {name}: unknown field {k!r}")
        self.new_boxes = []
        for nb in (section or {}).get("new_boxes") or []:
            cat, n = (0, nb["map"]) if "map" in nb else (2, nb["mine"])
            self.new_boxes.append({"category": cat, "map": n, "name": nb.get("name", ""), "row": int(nb["row"]),
                                   "centre": [float(x) for x in nb["centre"]],
                                   "size": [float(x) for x in nb["size"]], "yaw": float(nb.get("yaw", 0))})

    # ---- what differs from the game
    def fish_changes(self, k):
        a, b = self.param["fish"][k], self.base_param["fish"][k]
        ch = {f: copy.deepcopy(a[f]) for f in FISH_FIELDS if a[f] != b[f]}
        when = {kind: list(a["when"][kind]) for kind, _ in WHEN_KINDS if a["when"][kind] != b["when"][kind]}
        if when:
            ch["when"] = when
        return ch

    def area_slots(self, r):
        """The area's fish, empty slots closed up (what gets saved)."""
        return [x for x in self.table["areas"][r] if x is not None]

    def area_changed(self, r):
        return self.table["areas"][r] != self.base_table["areas"][r]

    def box_changes(self, i):
        a, b = self.boxes[i], self.base_boxes[i]
        return {k: a[k] for k in ("row", "centre", "size", "yaw") if a[k] != b[k]}

    def section(self):
        out = {}
        fish = {str(k): ch for k in range(len(self.param["fish"])) if (ch := self.fish_changes(k))}
        areas = {str(r): self.area_slots(r) for r in range(len(self.table["areas"])) if self.area_changed(r)}
        boxes = {b["name"]: ch for i, b in enumerate(self.boxes) if (ch := self.box_changes(i))}
        new = []
        for b in self.new_boxes:
            nb = {"map" if b["category"] == 0 else "mine": b["map"], "row": b["row"], "centre": b["centre"],
                  "size": b["size"], "yaw": b["yaw"]}
            if b["name"]:
                nb["name"] = b["name"]
            new.append(nb)
        for key, v in (("fish", fish), ("areas", areas), ("boxes", boxes), ("new_boxes", new)):
            if v:
                out[key] = v
        return out


class FishingEditor(QWidget):
    dirty = Signal(bool)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.base = load_base(data.files)
        self.state = State(self.base, {})
        self.maps = {k: v for k, v in map_names(data.files).items() if k[0] in (0, 2)}
        self._dirty = self._loading = False
        self.error = ""

        tabs = QTabWidget()
        tabs.addTab(self._areas_page(), "Areas")
        tabs.addTab(self._fish_page(), "Fish")
        tabs.addTab(self._boxes_page(), "Where (boxes)")
        self.inner = tabs
        lay = QVBoxLayout(self)
        intro = QLabel("Each fishing area has 8 slots; a fish in two slots is twice as likely. Every 5 seconds "
                       "with the line in, the game adds up the weights of the area's fish that may bite then "
                       "(weather, time, season) and a fish bites when a roll of 0-100 is at most that total - so "
                       "the total is the bite chance. Which area the water is comes from boxes on the map.")
        intro.setWordWrap(True)
        lay.addWidget(intro)
        lay.addWidget(tabs, 1)
        self.note = QLabel()
        self.note.setWordWrap(True)
        lay.addWidget(self.note)
        self.setEnabled(False)

    # ---- names
    def fish_name(self, k):
        f = self.state.param["fish"][k]
        return f"{k}. {self.data.item_name(f['item'])}" if f["item"] >= 0 else f"{k}. (unused)"

    def map_name(self, cat, n):
        return self.maps.get((cat, n), f"{'Mine map' if cat == 2 else 'Map'} {n}")

    def area_where(self, r):
        where = {}
        for b in self.state.boxes + self.state.new_boxes:
            if b["row"] == r:
                key = self.map_name(b["category"], b["map"])
                where[key] = where.get(key, 0) + 1
        return "; ".join(f"{m} ({n} box{'es' if n > 1 else ''})" for m, n in where.items())

    def area_label(self, r):
        slots = self.state.area_slots(r)
        names = []
        for x in slots:
            n = self.data.item_name(self.state.param["fish"][x]["item"]) if self.state.param["fish"][x]["item"] >= 0 else "?"
            if n not in names:
                names.append(n)
        where = self.area_where(r)
        shown = ", ".join(names[:3]) + ("…" if len(names) > 3 else "")
        unused = all(x == fd.FILLER for x in self.state.table["areas"][r]) and not where
        return f"Area {r}: " + ("(unused)" if unused else shown) + (f"  - {where}" if where else "")

    # ---- areas page
    def _areas_page(self):
        self.areas = QListWidget()
        self.areas.currentRowChanged.connect(self._area_picked)
        box = QGroupBox("The area's slots")
        g = QGridLayout(box)
        self.slot_boxes = []
        for k in range(SLOTS):
            c = QComboBox()
            c.setMinimumWidth(220)
            c.currentIndexChanged.connect(lambda _i, k=k: self._slot(k))
            g.addWidget(QLabel(f"Slot {k + 1}"), k, 0)
            g.addWidget(c, k, 1)
            self.slot_boxes.append(c)
        self.area_info = QLabel()
        self.area_info.setWordWrap(True)
        self.area_info.setAlignment(Qt.AlignTop)
        self.area_info.setTextFormat(Qt.RichText)
        g.addWidget(self.area_info, 0, 2, SLOTS, 1)
        g.setColumnStretch(2, 1)
        row = QHBoxLayout()
        self.b_undo_area = QPushButton("Undo changes to this area")
        self.b_undo_area.clicked.connect(self._undo_area)
        row.addWidget(self.b_undo_area)
        row.addStretch(1)
        g.addLayout(row, SLOTS, 0, 1, 3)
        g.setRowStretch(SLOTS + 1, 1)
        left = QWidget()
        ll = QVBoxLayout(left)
        ll.setContentsMargins(0, 0, 0, 0)
        ll.addWidget(QLabel("Fishing areas (48-63 are free for new ones)"))
        ll.addWidget(self.areas)
        split = QSplitter(Qt.Horizontal)
        split.addWidget(left)
        split.addWidget(box)
        split.setSizes([420, 700])
        return split

    def _fill_slot_choices(self):
        for c in self.slot_boxes:
            c.blockSignals(True)
            keep = c.currentData()
            c.clear()
            c.addItem("(empty)", None)
            for k, f in enumerate(self.state.param["fish"]):
                if f["item"] >= 0:
                    c.addItem(self.fish_name(k), k)
            c.setCurrentIndex(max(c.findData(keep), 0))
            c.blockSignals(False)

    def _fill_areas(self):
        self._loading = True
        cur = self.areas.currentRow()
        self.areas.clear()
        for r in range(len(self.state.table["areas"])):
            it = QListWidgetItem(self.area_label(r))
            if self.state.area_changed(r):
                it.setBackground(EDITED)
            self.areas.addItem(it)
        self.areas.setCurrentRow(max(cur, 0))
        self._loading = False

    def _area_picked(self, r):
        if r < 0 or self._loading:
            return
        self._loading = True
        row = self.state.table["areas"][r]
        for k, c in enumerate(self.slot_boxes):
            x = row[k]
            i = c.findData(x) if x is not None else 0
            if i < 0:   # an unused fish (the game's own blank slots): shown as empty
                i = 0
            c.setCurrentIndex(i)
        self._show_area_info(r)
        self.b_undo_area.setEnabled(self.state.area_changed(r))
        self._loading = False

    def _show_area_info(self, r):
        fish = self.state.param["fish"]
        weights = {}
        for x in self.state.area_slots(r):
            if fish[x]["item"] >= 0:
                weights[x] = weights.get(x, 0) + fish[x]["weight"]
        total = sum(weights.values())
        lines = [f"<b>Bite chance</b> every 5 s when all of them may bite: {min(total, 100)}%"]
        if total:
            lines.append("<b>Which fish</b> (when all may bite):")
            for x, w in sorted(weights.items(), key=lambda kv: -kv[1]):
                limits = [f"{kind} {', '.join(fish[x]['when'][kind])}" for kind, names in WHEN_KINDS
                          if len(fish[x]["when"][kind]) < len(names)]
                lines.append(f"{100 * w / total:.0f}% {self.data.item_name(fish[x]['item'])}"
                             + (f" <i>(only {'; '.join(limits)})</i>" if limits else ""))
        where = self.area_where(r)
        lines.append("<b>Where:</b> " + (where or "no box uses this area yet (add one under Where)"))
        self.area_info.setText("<br>".join(lines))

    def _slot(self, _k):
        if self._loading:
            return
        r = self.areas.currentRow()
        if r < 0:
            return
        self.state.table["areas"][r] = [c.currentData() for c in self.slot_boxes]
        self._after_area(r)

    def _after_area(self, r):
        self._fill_areas()
        self.areas.setCurrentRow(r)
        self._area_picked(r)
        self._set_dirty(True)

    def _undo_area(self):
        r = self.areas.currentRow()
        if r >= 0:
            self.state.table["areas"][r] = list(self.state.base_table["areas"][r])
            self._after_area(r)

    # ---- fish page
    def _fish_page(self):
        self.fish = QListWidget()
        self.fish.currentRowChanged.connect(self._fish_picked)
        box = QGroupBox("The fish")
        form = QFormLayout(box)
        self.f_item = ItemPicker(self.data, empty="(none: an unused slot)")
        self.f_item.picked.connect(lambda _v: self._fish_edit())
        form.addRow("Item caught", self.f_item)
        self.f_weight = QSpinBox()
        self.f_weight.setRange(0, 127)
        self.f_weight.setToolTip("Its share of an area's picks, and of the area's bite chance")
        form.addRow("Weight", self.f_weight)
        self.f_class = QSpinBox()
        self.f_class.setRange(0, 3)
        self.f_class.setToolTip("0-3: the float's behaviour before a bite (0 small fish and junk, 3 the big ones)")
        form.addRow("Class", self.f_class)
        sz = QWidget()
        sl = QHBoxLayout(sz)
        sl.setContentsMargins(0, 0, 0, 0)
        self.f_smin, self.f_smax = QDoubleSpinBox(), QDoubleSpinBox()
        for s in (self.f_smin, self.f_smax):
            s.setRange(0, 6553.5)
            s.setDecimals(1)
            s.setSingleStep(1)
        sl.addWidget(self.f_smin)
        sl.addWidget(QLabel("to"))
        sl.addWidget(self.f_smax)
        sl.addStretch(1)
        form.addRow("Size", sz)
        self.f_fa, self.f_fb = QSpinBox(), QSpinBox()
        for s in (self.f_fa, self.f_fb):
            s.setRange(0, 65535)
        self.f_fa.setToolTip("Used while reeling in (the legendary fish have 500-900); stamina or strength, unconfirmed")
        self.f_fb.setToolTip("Used while reeling in (2-130); stamina or strength, unconfirmed")
        form.addRow("Fight A", self.f_fa)
        form.addRow("Fight B", self.f_fb)
        self.f_fc = QDoubleSpinBox()
        self.f_fc.setRange(0, 100)
        self.f_fc.setDecimals(2)
        self.f_fc.setSingleStep(0.1)
        self.f_fc.setToolTip("1.0-2.0 in the game; meaning unconfirmed")
        form.addRow("C (unknown)", self.f_fc)
        for s in (self.f_weight, self.f_class, self.f_fa, self.f_fb):
            s.valueChanged.connect(lambda _v: self._fish_edit())
        for s in (self.f_smin, self.f_smax, self.f_fc):
            s.valueChanged.connect(lambda _v: self._fish_edit())
        self.when_boxes = {}
        for kind, names in WHEN_KINDS:
            w = QWidget()
            wl = QHBoxLayout(w)
            wl.setContentsMargins(0, 0, 0, 0)
            for n in names:
                label = n.replace("_", " ").capitalize() + (f" ({TIME_HOURS[n]})" if kind == "time" else "")
                cb = QCheckBox(label)
                cb.toggled.connect(lambda _on: self._fish_edit())
                wl.addWidget(cb)
                self.when_boxes[kind, n] = cb
            wl.addStretch(1)
            form.addRow({"weather": "Bites in", "time": "At", "season": "In"}[kind], w)
        self.fish_used = QLabel()
        self.fish_used.setWordWrap(True)
        form.addRow("Used in", self.fish_used)
        row = QHBoxLayout()
        self.copy_from = QComboBox()
        self.copy_from.setMinimumWidth(200)
        self.b_copy = QPushButton("Copy from this fish")
        self.b_copy.setToolTip("Make this slot like that fish (then change the item: a new fish)")
        self.b_copy.clicked.connect(self._copy_fish)
        self.b_undo_fish = QPushButton("Undo changes to this fish")
        self.b_undo_fish.clicked.connect(self._undo_fish)
        row.addWidget(self.copy_from)
        row.addWidget(self.b_copy)
        row.addStretch(1)
        row.addWidget(self.b_undo_fish)
        form.addRow(row)
        left = QWidget()
        ll = QVBoxLayout(left)
        ll.setContentsMargins(0, 0, 0, 0)
        ll.addWidget(QLabel("Fish (52-63 are free for new ones)"))
        ll.addWidget(self.fish)
        split = QSplitter(Qt.Horizontal)
        split.addWidget(left)
        split.addWidget(box)
        split.setSizes([300, 820])
        return split

    def _fill_fish(self):
        self._loading = True
        cur = self.fish.currentRow()
        self.fish.clear()
        for k in range(len(self.state.param["fish"])):
            it = QListWidgetItem(self.fish_name(k))
            if self.state.fish_changes(k):
                it.setBackground(EDITED)
            self.fish.addItem(it)
        self.fish.setCurrentRow(max(cur, 0))
        self.copy_from.clear()
        for k, f in enumerate(self.state.param["fish"]):
            if f["item"] >= 0:
                self.copy_from.addItem(self.fish_name(k), k)
        self._loading = False

    def _fish_picked(self, k):
        if k < 0 or self._loading:
            return
        self._loading = True
        f = self.state.param["fish"][k]
        self.f_item.set_item(f["item"])
        self.f_weight.setValue(f["weight"])
        self.f_class.setValue(f["class"])
        self.f_smin.setValue(f["size"][0] / 10)
        self.f_smax.setValue(f["size"][1] / 10)
        self.f_fa.setValue(f["fight_a"])
        self.f_fb.setValue(f["fight_b"])
        self.f_fc.setValue(f["f_c"])
        for (kind, n), cb in self.when_boxes.items():
            cb.setChecked(n in f["when"][kind])
        used = [str(r) for r, row in enumerate(self.state.table["areas"]) if k in row]
        self.fish_used.setText(("areas " + ", ".join(used)) if used else "no area")
        self.b_undo_fish.setEnabled(bool(self.state.fish_changes(k)))
        self._loading = False

    def _fish_edit(self):
        if self._loading:
            return
        k = self.fish.currentRow()
        if k < 0:
            return
        f = self.state.param["fish"][k]
        item = self.f_item.item_id()
        f["item"] = -1 if item is None or item < 0 else item
        f["weight"] = self.f_weight.value()
        f["class"] = self.f_class.value()
        f["size"] = [round(self.f_smin.value() * 10), round(self.f_smax.value() * 10)]
        f["fight_a"], f["fight_b"] = self.f_fa.value(), self.f_fb.value()
        if abs(self.f_fc.value() - f["f_c"]) > 0.004:   # (a float32 shown to 2 places: unchanged stays exact)
            f["f_c"] = self.f_fc.value()
        for kind, names in WHEN_KINDS:
            f["when"][kind] = [n for n in names if self.when_boxes[kind, n].isChecked()]
        self._after_fish(k)

    def _after_fish(self, k):
        self._fill_fish()
        self.fish.setCurrentRow(k)
        self._fish_picked(k)
        self._fill_slot_choices()
        self._fill_areas()
        self._set_dirty(True)

    def _copy_fish(self):
        k, src = self.fish.currentRow(), self.copy_from.currentData()
        if k < 0 or src is None or src == k:
            return
        keep = self.state.param["fish"][k]["fish"]
        self.state.param["fish"][k] = {**copy.deepcopy(self.state.param["fish"][src]), "fish": keep}
        self._after_fish(k)

    def _undo_fish(self):
        k = self.fish.currentRow()
        if k >= 0:
            self.state.param["fish"][k] = copy.deepcopy(self.state.base_param["fish"][k])
            self._after_fish(k)

    # ---- boxes page
    def _boxes_page(self):
        w = QWidget()
        lay = QVBoxLayout(w)
        top = QHBoxLayout()
        top.addWidget(QLabel("Show"))
        self.box_filter = QComboBox()
        self.box_filter.currentIndexChanged.connect(lambda _i: self._fill_boxes())
        top.addWidget(self.box_filter, 1)
        lay.addLayout(top)
        note = QLabel("The game looks straight down from the float: of the boxes it is in, the highest wins (a "
                      "big low box covers a pond, small higher ones give its banks their own area). Centre and "
                      "size are in the map's units (size is the box's whole width); the turn is in radians. Double-click a number to change it.")
        note.setWordWrap(True)
        lay.addWidget(note)
        self.box_table = QTableWidget(0, len(BOX_COLS))
        self.box_table.setHorizontalHeaderLabels(BOX_COLS)
        self.box_table.verticalHeader().setVisible(False)
        self.box_table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.box_table.setSelectionMode(QAbstractItemView.SingleSelection)
        h = self.box_table.horizontalHeader()
        h.setSectionResizeMode(QHeaderView.ResizeToContents)
        h.setStretchLastSection(False)
        self.box_table.itemChanged.connect(self._box_cell)
        lay.addWidget(self.box_table, 1)
        row = QHBoxLayout()
        row.addWidget(QLabel("New box on"))
        self.new_map = QComboBox()
        for (cat, n), name in sorted(self.maps.items()):
            self.new_map.addItem(name, mkey(cat, n))
        row.addWidget(self.new_map)
        b = QPushButton("Add box")
        b.setToolTip("A new box, copied from the selected one when it is on that map")
        b.clicked.connect(self._add_box)
        row.addWidget(b)
        self.b_remove_box = QPushButton("Remove new box")
        self.b_remove_box.clicked.connect(self._remove_box)
        row.addWidget(self.b_remove_box)
        self.b_undo_box = QPushButton("Undo changes to this box")
        self.b_undo_box.clicked.connect(self._undo_box)
        row.addWidget(self.b_undo_box)
        row.addStretch(1)
        lay.addLayout(row)
        return w

    def _box_list(self):
        """[(box, index in boxes or None, index in new_boxes or None)] under the filter."""
        want = self.box_filter.currentData()
        out = [(b, i, None) for i, b in enumerate(self.state.boxes)]
        out += [(b, None, j) for j, b in enumerate(self.state.new_boxes)]
        return [t for t in out if want is None or mkey(t[0]["category"], t[0]["map"]) == want]

    def _fill_box_filter(self):
        self.box_filter.blockSignals(True)
        keep = self.box_filter.currentData()
        self.box_filter.clear()
        self.box_filter.addItem("All maps", None)
        seen = sorted({(b["category"], b["map"]) for b in self.state.boxes + self.state.new_boxes})
        for key in seen:
            self.box_filter.addItem(self.map_name(*key), mkey(*key))
        self.box_filter.setCurrentIndex(max(self.box_filter.findData(keep), 0))
        self.box_filter.blockSignals(False)

    def _fill_boxes(self):
        self._loading = True
        t = self.box_table
        rows = self._box_list()
        t.setRowCount(len(rows))
        for r, (b, i, j) in enumerate(rows):
            vals = [self.map_name(b["category"], b["map"]), b["name"] or "(new)", str(b["row"])]
            vals += [f"{x:g}" for x in b["centre"]] + [f"{x:g}" for x in b["size"]] + [f"{b['yaw']:g}"]
            changed = j is not None or bool(self.state.box_changes(i))
            for c, v in enumerate(vals):
                it = QTableWidgetItem(v)
                it.setData(Qt.UserRole, (i, j))
                if c < 2:
                    it.setFlags(it.flags() & ~Qt.ItemIsEditable)
                if changed:
                    it.setBackground(EDITED)
                t.setItem(r, c, it)
        self._loading = False

    def _box_of(self, i, j):
        return self.state.boxes[i] if i is not None else self.state.new_boxes[j]

    def _box_cell(self, it):
        if self._loading:
            return
        i, j = it.data(Qt.UserRole)
        b = self._box_of(i, j)
        c = it.column()
        try:
            v = float(it.text())
        except ValueError:
            v = None
        if c == 2:
            if v is None or v != int(v) or not 0 <= v < 64:
                QMessageBox.warning(self, "Area", "The area must be a number from 0 to 63.")
            else:
                b["row"] = int(v)
        elif v is None:
            QMessageBox.warning(self, "Box", f"\"{it.text()}\" isn't a number.")
        elif c in (3, 4, 5):
            b["centre"][c - 3] = v
        elif c in (6, 7, 8):
            b["size"][c - 6] = v
        elif c == 9:
            b["yaw"] = v
        self._after_box()

    def _after_box(self):
        r = self.box_table.currentRow()
        self._fill_box_filter()
        self._fill_boxes()
        if 0 <= r < self.box_table.rowCount():
            self.box_table.selectRow(r)
        self._fill_areas()
        self._set_dirty(True)

    def _selected_box(self):
        r = self.box_table.currentRow()
        it = self.box_table.item(r, 0) if r >= 0 else None
        return it.data(Qt.UserRole) if it else (None, None)

    def _add_box(self):
        cat, n = unkey(self.new_map.currentData())
        i, j = self._selected_box()
        src = self._box_of(i, j) if (i is not None or j is not None) else None
        if src is not None and (src["category"], src["map"]) == (cat, n):
            nb = {**copy.deepcopy(src), "name": ""}
            nb["centre"] = [src["centre"][0] + 2, src["centre"][1], src["centre"][2] + 2]
        else:
            nb = {"category": cat, "map": n, "name": "", "row": 48, "centre": [0.0, 0.0, 0.0],
                  "size": [4.0, 1.0, 4.0], "yaw": 0.0}
        self.state.new_boxes.append(nb)
        self.box_filter.blockSignals(True)
        self._fill_box_filter()
        self.box_filter.setCurrentIndex(max(self.box_filter.findData(mkey(cat, n)), 0))
        self.box_filter.blockSignals(False)
        self._fill_boxes()
        self.box_table.selectRow(self.box_table.rowCount() - 1)
        self._fill_areas()
        self._set_dirty(True)

    def _remove_box(self):
        i, j = self._selected_box()
        if j is None:
            QMessageBox.information(self, "Boxes", "Only boxes this mod added can be removed; move or re-point "
                                                   "the game's own instead.")
            return
        del self.state.new_boxes[j]
        self._after_box()

    def _undo_box(self):
        i, j = self._selected_box()
        if i is not None:
            self.state.boxes[i] = copy.deepcopy(self.state.base_boxes[i])
            self._after_box()

    # ---- loading and saving
    def set_mod(self, mod, all_mods=()):
        self.mod = mod
        self.setEnabled(mod is not None and not mod.error)
        self.error = ""
        try:
            self.state = State(self.base, (mod.doc.get("fishing") if mod else None) or {}, mod.name if mod else "mod")
        except (fd.FishingError, ValueError, KeyError, TypeError) as e:
            self.state, self.error = State(self.base, {}), str(e)
        others = [m.name for m in all_mods if m is not mod and m.enabled and m.doc.get("fishing")]
        note = ("Also changing fishing: " + ", ".join(others) + ". The later mod wins where both change "
                "the same thing.") if others else ""
        if self.error:
            note = f"This mod's fishing changes don't apply: {self.error}"
        self.note.setText(note)
        self._fill_fish()
        self._fill_slot_choices()
        self._fill_areas()
        self._area_picked(max(self.areas.currentRow(), 0))
        self._fish_picked(max(self.fish.currentRow(), 0))
        self._fill_box_filter()
        self._fill_boxes()
        self._set_dirty(False)

    def refresh_names(self):
        """Item names other tabs changed."""
        self._fill_fish()
        self._fill_slot_choices()
        self._fill_areas()
        self._area_picked(max(self.areas.currentRow(), 0))

    def _set_dirty(self, on):
        self._dirty = on
        self.dirty.emit(on)

    def is_dirty(self):
        return self._dirty

    def save(self):
        if self.mod is None or not self._dirty:
            return True
        if self.error:
            QMessageBox.warning(self, "Can't save", "This mod's fishing changes don't apply:\n" + self.error)
            return False
        problems = []
        for r in range(len(self.state.table["areas"])):
            if self.state.area_changed(r) and not self.state.area_slots(r):
                problems.append(f"area {r} has no fish (give it at least one)")
        for k, f in enumerate(self.state.param["fish"]):
            if f["size"][0] > f["size"][1]:
                problems.append(f"fish {k}: its smallest size is above its largest")
            if f["item"] < 0 and f["weight"] > 0 and self.state.fish_changes(k):
                problems.append(f"fish {k}: no item but a weight")
            used = any(k in row for row in self.state.table["areas"])
            if used and f["item"] >= 0 and not all(f["when"][kind] for kind, _ in WHEN_KINDS):
                problems.append(f"fish {k}: never bites (no weather, time or season ticked)")
        section = self.state.section()
        # the build's own checks on what would be saved
        try:
            p, t = copy.deepcopy(self.state.base_param), copy.deepcopy(self.state.base_table)
            fd.apply_fishing(p, t, section, self.mod.name)
            fd.finish(p, t)
        except fd.FishingError as e:
            problems.append(str(e))
        if problems:
            QMessageBox.warning(self, "Fishing", "Can't save yet:\n- " + "\n- ".join(problems))
            return False
        if section:
            self.mod.doc["fishing"] = section
        else:
            self.mod.doc.pop("fishing", None)
        self.mod.save()
        self._set_dirty(False)
        return True
