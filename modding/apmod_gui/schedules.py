"""Villager schedule editor (param/sche/SchA*.sca): where each villager goes, hour by hour, on each kind
of day. Saving writes the mod's "schedules" (apmod/schedule.py; the build checks the same rules and
prints the same warnings)."""

import copy
import re
from pathlib import Path

from PySide6.QtCore import Qt, QTimer, Signal
from PySide6.QtGui import QColor
from PySide6.QtWidgets import (QAbstractItemView, QComboBox, QHBoxLayout, QHeaderView, QLabel, QMenu,
                               QMessageBox, QPushButton, QSpinBox, QSplitter, QTableWidget, QTreeWidget,
                               QTreeWidgetItem, QVBoxLayout, QWidget)

from apmod import schedule

EDITED = QColor(220, 170, 40, 80)
PROBLEM = QColor(220, 60, 60, 70)
FILES = 183


def behaviour_text(b):
    return ", ".join(str(x) for x in b)


def parse_behaviour(text):
    try:
        v = [int(x) for x in text.replace(",", " ").split()]
    except ValueError:
        return None
    if len(v) == 1:
        v *= 3
    return v if len(v) == 3 else None


class ScheduleEditor(QWidget):
    dirty = Signal(bool)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        files = data.files
        self.map_names = schedule.map_names(files)
        self.users = schedule.schedule_users(files)
        self.spot_use = schedule.game_spots(files)
        self._routes, self._fields, self._base = {}, {}, {}
        self.edits = {}        # file number -> {day index: steps}
        self.keys = {}         # file number -> the key the mod uses for it ("17" or "SchA0141")
        self.error = ""
        self.note_others = ""
        self._dirty = self._loading = False

        # left: villagers and their schedule files
        self.tree = QTreeWidget()
        self.tree.setHeaderHidden(True)
        self.tree.currentItemChanged.connect(lambda *_: self._file_picked())
        left = QWidget()
        ll = QVBoxLayout(left)
        ll.setContentsMargins(0, 0, 0, 0)
        ll.addWidget(QLabel("Villagers and their schedule files"))
        ll.addWidget(self.tree)

        # right: one day of one file
        right = QWidget()
        rl = QVBoxLayout(right)
        rl.setContentsMargins(0, 0, 0, 0)
        self.title = QLabel()
        self.title.setWordWrap(True)
        rl.addWidget(self.title)
        top = QHBoxLayout()
        self.day = QComboBox()
        self.day.currentIndexChanged.connect(lambda *_: self._show_day())
        top.addWidget(QLabel("Day"))
        top.addWidget(self.day, 1)
        self.b_copy = QPushButton("Copy from…")
        self.b_copy.setToolTip("Replace this day's steps with another day type's")
        self.b_copy.clicked.connect(self._copy_menu)
        self.b_revert = QPushButton("Back to the game's day")
        self.b_revert.clicked.connect(self._revert)
        top.addWidget(self.b_copy)
        top.addWidget(self.b_revert)
        rl.addLayout(top)

        self.table = QTableWidget(0, 4)
        self.table.setHorizontalHeaderLabels(["From", "Map", "Spot", "Action"])
        self.table.verticalHeader().setVisible(False)
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SingleSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        h = self.table.horizontalHeader()
        h.setSectionResizeMode(0, QHeaderView.ResizeToContents)
        h.setSectionResizeMode(1, QHeaderView.Stretch)
        h.setSectionResizeMode(2, QHeaderView.Stretch)
        h.setSectionResizeMode(3, QHeaderView.ResizeToContents)
        rl.addWidget(self.table, 1)

        row = QHBoxLayout()
        b_add = QPushButton("Add step")
        b_add.setToolTip("A new step an hour after the selected one (or the last)")
        b_add.clicked.connect(self._add)
        b_del = QPushButton("Remove step")
        b_del.clicked.connect(self._remove)
        row.addWidget(b_add)
        row.addWidget(b_del)
        row.addStretch(1)
        rl.addLayout(row)
        help_ = QLabel("At each step's hour the villager walks to the spot and stays until the next step. "
                       "<b>Going outdoors</b>, the step before must be inside a building whose door has a "
                       "path to the spot; outdoors they can only walk along the paths between spots, never "
                       "straight to another area, and only your family goes onto your farm. Indoors they "
                       "can go anywhere. <b>Action</b>: what they do there (three numbers): 0, 1, 2 is the "
                       "usual; 11 at home; -1 stays put.")
        help_.setWordWrap(True)
        rl.addWidget(help_)
        self.problems = QLabel()
        self.problems.setWordWrap(True)
        self.problems.setStyleSheet("color: #c03030;")
        rl.addWidget(self.problems)
        self.note = QLabel()
        self.note.setWordWrap(True)
        rl.addWidget(self.note)

        split = QSplitter(Qt.Horizontal)
        split.addWidget(left)
        split.addWidget(right)
        split.setStretchFactor(1, 3)
        split.setSizes([300, 900])
        lay = QVBoxLayout(self)
        lay.addWidget(split)
        self._fill_tree()

    # ---- game data
    def base(self, f):
        if f not in self._base:
            path = self.data.files / f"param/sche/SchA{f:04d}.sca"
            self._base[f] = schedule.parse(path.read_bytes())["days"] if path.exists() else None
        return self._base[f]

    def field(self, n):
        if n not in self._fields:
            p = schedule.info_path(self.data.files, 0, n)
            self._fields[n] = schedule.field_routes(p.read_bytes()) if p.exists() else ({}, {})
        return self._fields[n]

    def spots(self, ctg, n):
        """Spots on a map: its routes' points, then the ones the game's schedules use there."""
        if (ctg, n) not in self._routes:
            p = schedule.info_path(self.data.files, ctg, n)
            try:
                pts = schedule.route_points(p.read_bytes()) if p is not None and p.exists() else set()
            except (ValueError, IndexError):
                pts = set()
            used = self.spot_use.get((ctg, n), {})
            # targets first (the route ends the game uses), then the rest of the waypoints
            tg = sorted(x for x in pts | set(used) if x.startswith("TG_"))
            self._routes[(ctg, n)] = tg + sorted(x for x in pts | set(used) if not x.startswith("TG_"))
        return self._routes[(ctg, n)]

    def map_label(self, m):
        ctg, n = m
        if n < 0:
            return "Nowhere (not on any map)"
        return f"{schedule.CATEGORIES.get(ctg, ctg)}: {self.map_names.get((ctg, n), f'map {n}')}"

    def villager(self, v):
        return self.data.villagers().get(v, f"villager {v}")

    # ---- the tree
    def _file_label(self, f, flag):
        when = "from the start" if flag is None else f"after story flag {flag}"
        return f"SchA{f:04d} ({when})"

    def _fill_tree(self):
        cur = self.current_file()
        self.tree.blockSignals(True)
        self.tree.clear()
        by_villager = {}
        for f, users in self.users.items():
            for v, flag in users:
                by_villager.setdefault(v, []).append((flag is not None, flag or 0, f, flag))
        select = None
        for v in sorted(by_villager):
            top = QTreeWidgetItem([f"{v:2}  {self.villager(v)}"])
            self.tree.addTopLevelItem(top)
            for _, _, f, flag in sorted(by_villager[v]):
                it = QTreeWidgetItem([self._file_label(f, flag)])
                it.setData(0, Qt.UserRole, f)
                top.addChild(it)
                if f in self.edits:
                    it.setBackground(0, EDITED)
                    top.setBackground(0, EDITED)
                if f == cur and select is None:
                    select = it
        others = QTreeWidgetItem(["Other schedule files"])
        self.tree.addTopLevelItem(others)
        for f in range(FILES):
            if f not in self.users and self.base(f) is not None:
                it = QTreeWidgetItem([f"SchA{f:04d}"])
                it.setData(0, Qt.UserRole, f)
                others.addChild(it)
                if f in self.edits:
                    it.setBackground(0, EDITED)
                if f == cur and select is None:
                    select = it
        self.tree.blockSignals(False)
        if select is None:
            first = self.tree.topLevelItem(0)
            select = first.child(0) if first else None
        if select is not None:
            select.parent().setExpanded(True)
            self.tree.setCurrentItem(select)
        self._file_picked()

    def current_file(self):
        it = self.tree.currentItem() if hasattr(self, "tree") else None
        return it.data(0, Qt.UserRole) if it is not None else None

    def _file_picked(self):
        f = self.current_file()
        if f is None:
            self.title.setText("Pick a villager's schedule file on the left.")
            self.table.setRowCount(0)
            return
        users = self.users.get(f, [])
        if users:
            parts = []
            for v, flag in users:
                later = [g for g, us in self.users.items() for w, fl in us if w == v and fl is not None and g != f]
                txt = f"{self.villager(v)} ({v})" + (" from the start" if flag is None else f" once story flag {flag} is set")
                if flag is None and later:
                    txt += "; later switches to " + ", ".join(f"SchA{g:04d}" for g in sorted(set(later)))
                parts.append(txt)
            self.title.setText(f"<b>SchA{f:04d}</b>: used by " + "; ".join(parts) + ".")
        else:
            self.title.setText(f"<b>SchA{f:04d}</b>: no villager uses this file from the start or by a "
                               "story flag (married villagers' files and the like are picked by the game "
                               "itself).")
        self._loading = True
        cur = max(self.day.currentIndex(), 0)
        self.day.clear()
        for i, d in enumerate(schedule.DAY_TYPES):
            self.day.addItem(schedule.DAY_LABELS.get(d, d) + ("  (changed)" if i in self.edits.get(f, {}) else ""), i)
        self.day.setCurrentIndex(cur)
        self._loading = False
        self._show_day()

    # ---- one day
    def steps(self, f=None, d=None):
        f = self.current_file() if f is None else f
        d = self.day.currentData() if d is None else d
        if f in self.edits and d in self.edits[f]:
            return self.edits[f][d]
        base = self.base(f)
        return base[d] if base and d is not None and d < len(base) else []

    def _show_day(self):
        if self._loading:
            return
        f, d = self.current_file(), self.day.currentData()
        if f is None or d is None:
            return
        self._loading = True
        steps = self.steps()
        problems = schedule.check(steps, self.field, festival=d >= 4)
        bad = set()
        for p in problems:
            for i, s in enumerate(steps):
                if p.startswith(f"{s['hour']}:00 {s['point']} "):
                    bad.add(i)
        self.table.setRowCount(len(steps))
        all_maps = sorted(self.map_names, key=lambda m: (m[0], m[1]))
        for i, s in enumerate(steps):
            hour = QSpinBox()
            hour.setRange(0, 23)
            hour.setSuffix(":00")
            hour.setValue(s["hour"])
            hour.editingFinished.connect(lambda i=i, w=hour: self._set(i, "hour", w.value()))
            self.table.setCellWidget(i, 0, hour)
            mp = QComboBox()
            maps = list(all_maps)
            if tuple(s["map"]) not in self.map_names:
                maps.append(tuple(s["map"]))
            for m in maps:
                mp.addItem(self.map_label(m), list(m))
            mp.setCurrentIndex(maps.index(tuple(s["map"])))
            mp.currentIndexChanged.connect(lambda _j, i=i, w=mp: self._set(i, "map", w.currentData()))
            self.table.setCellWidget(i, 1, mp)
            sp = QComboBox()
            sp.setEditable(True)
            sp.setInsertPolicy(QComboBox.NoInsert)
            names = self.spots(*s["map"]) if s["map"][1] >= 0 else []
            for n in names:
                sp.addItem(n)
            if s["point"] not in names:
                sp.addItem(s["point"])
            sp.setCurrentText(s["point"])
            sp.setToolTip("Spots on this map: its paths' points, and the ones the game's own schedules use "
                          "there. You can type another name (up to 15 letters).")
            sp.lineEdit().setMaxLength(15)
            sp.activated.connect(lambda _j, i=i, w=sp: self._set(i, "point", w.currentText()))
            sp.lineEdit().editingFinished.connect(lambda i=i, w=sp: self._set(i, "point", w.currentText()))
            self.table.setCellWidget(i, 2, sp)
            act = QComboBox()
            act.setEditable(True)
            act.setInsertPolicy(QComboBox.NoInsert)
            for b in schedule.COMMON_BEHAVIOURS:
                act.addItem(behaviour_text(b))
            act.setCurrentText(behaviour_text(s.get("behaviour", [0, 1, 2])))
            act.setToolTip("Three numbers (one number means all three the same)")
            act.activated.connect(lambda _j, i=i, w=act: self._set_action(i, w))
            act.lineEdit().editingFinished.connect(lambda i=i, w=act: self._set_action(i, w))
            self.table.setCellWidget(i, 3, act)
            for c in range(4):
                self.table.cellWidget(i, c).setStyleSheet("background: rgba(220, 60, 60, 70);" if i in bad else "")
        self.problems.setText("<br>".join(self._named(p) for p in problems))
        edited = d in self.edits.get(f, {})
        self.b_revert.setEnabled(edited)
        self.day.setItemText(self.day.currentIndex(), schedule.DAY_LABELS.get(schedule.DAY_TYPES[d], "")
                             + ("  (changed)" if edited else ""))
        notes = (["Festival days: the festival's own stalls are spots too, so spot names aren't checked."]
                 if d >= 4 else []) + ([self.note_others] if self.note_others else [])
        self.note.setText(" ".join(notes))
        self._loading = False

    def _named(self, problem):
        """A check() message with buildings and fields named ("building 10" -> "Celesta Church")."""
        problem = re.sub(r"buildings? (\d+(?:, \d+)*)", lambda m: ", ".join(
            self.map_names.get((1, int(n)), f"building {n}") for n in m.group(1).split(", ")), problem)
        return re.sub(r"\(field (\d+)\)", lambda m: f"({self.map_names.get((0, int(m.group(1))), 'field ' + m.group(1))})",
                      problem)

    # ---- editing
    def _changed(self, f, d, steps):
        steps.sort(key=lambda s: s["hour"])
        base = self.base(f)
        if base is not None and steps == base[d]:
            self.edits.get(f, {}).pop(d, None)
            if not self.edits.get(f):
                self.edits.pop(f, None)
        else:
            self.edits.setdefault(f, {})[d] = steps
        self._set_dirty(True)
        QTimer.singleShot(0, self._refresh)   # (not while the widget that changed is still signalling)

    def _refresh(self):
        f = self.current_file()
        for i in range(self.tree.topLevelItemCount()):
            top = self.tree.topLevelItem(i)
            any_ = False
            for k in range(top.childCount()):
                it = top.child(k)
                on = it.data(0, Qt.UserRole) in self.edits
                it.setBackground(0, EDITED if on else QColor(0, 0, 0, 0))
                any_ |= on
            if top.text(0) != "Other schedule files":
                top.setBackground(0, EDITED if any_ else QColor(0, 0, 0, 0))
        if f is not None:
            for i, _ in enumerate(schedule.DAY_TYPES):
                self.day.setItemText(i, schedule.DAY_LABELS.get(schedule.DAY_TYPES[i], "")
                                     + ("  (changed)" if i in self.edits.get(f, {}) else ""))
        self._show_day()

    def _editable(self):
        return copy.deepcopy(self.steps())

    def _set(self, i, key, value):
        if self._loading or value is None:
            return
        steps = self._editable()
        if i >= len(steps):
            return
        if key == "point":
            value = value.strip()
            if not value or not value.isascii():
                QTimer.singleShot(0, self._show_day)
                return
        if steps[i][key] == value:
            return
        steps[i][key] = value
        if key == "map":
            names = self.spots(*value) if value[1] >= 0 else []
            if steps[i]["point"] not in names and names:
                steps[i]["point"] = names[0]
        self._changed(self.current_file(), self.day.currentData(), steps)

    def _set_action(self, i, w):
        if self._loading:
            return
        v = parse_behaviour(w.currentText())
        if v is None:
            QTimer.singleShot(0, self._show_day)
            return
        self._set(i, "behaviour", v)

    def _add(self):
        f, d = self.current_file(), self.day.currentData()
        if f is None or d is None:
            return
        steps = self._editable()
        r = self.table.currentRow()
        src = steps[r] if 0 <= r < len(steps) else (steps[-1] if steps else None)
        if src is None:
            new = {"hour": 6, "map": [1, 0], "point": (self.spots(1, 0) or ["TG_"])[0], "behaviour": [0, 1, 2]}
        else:
            new = copy.deepcopy(src)
            new["hour"] = min(src["hour"] + 1, 23)
        steps.append(new)
        self._changed(f, d, steps)

    def _remove(self):
        f, d = self.current_file(), self.day.currentData()
        r = self.table.currentRow()
        steps = self._editable()
        if f is None or not (0 <= r < len(steps)):
            return
        del steps[r]
        self._changed(f, d, steps)

    def _copy_menu(self):
        f, d = self.current_file(), self.day.currentData()
        if f is None:
            return
        menu = QMenu(self)
        for i, name in enumerate(schedule.DAY_TYPES):
            if i != d:
                a = menu.addAction(schedule.DAY_LABELS.get(name, name))
                a.triggered.connect(lambda _=False, i=i: self._changed(f, d, copy.deepcopy(self.steps(f, i))))
        menu.exec(self.b_copy.mapToGlobal(self.b_copy.rect().bottomLeft()))

    def _revert(self):
        f, d = self.current_file(), self.day.currentData()
        if f is None:
            return
        self._changed(f, d, copy.deepcopy(self.base(f)[d]))

    # ---- mods
    def set_mod(self, mod, all_mods=()):
        self.mod = mod
        self.setEnabled(mod is not None and not mod.error)
        self.edits, self.keys, self.error = {}, {}, ""
        try:
            for key, days in ((mod.doc.get("schedules") or {}) if mod else {}).items():
                f = int(key[4:]) if key.startswith("SchA") else schedule.talk_to_file(int(key))
                self.keys[f] = key
                for day, steps in days.items():
                    d = schedule.DAY_TYPES.index(day)
                    self.edits.setdefault(f, {})[d] = [
                        {"hour": s["hour"], "map": list(s["map"]), "point": s["point"],
                         "behaviour": list(s.get("behaviour", [0, 1, 2]))} for s in steps]
        except (ValueError, KeyError, TypeError) as e:
            self.edits, self.error = {}, f"this mod's schedules can't be read: {e}"
        others = [m.name for m in all_mods if m is not mod and m.enabled and m.doc.get("schedules")]
        self.note_others = ("Also changing schedules: " + ", ".join(others) + ".") if others else ""
        self._fill_tree()
        if self.error:
            self.problems.setText(self.error)
        self._set_dirty(False)

    def _key(self, f):
        if f in self.keys:
            return self.keys[f]
        for v, flag in self.users.get(f, []):
            if flag is None:
                return str(v)
        return f"SchA{f:04d}"

    def _set_dirty(self, on):
        self._dirty = on
        self.dirty.emit(on)

    def is_dirty(self):
        return self._dirty

    def save(self):
        if self.mod is None or not self._dirty:
            return True
        if self.error:
            QMessageBox.warning(self, "Can't save", self.error)
            return False
        out = {}
        for f in sorted(self.edits):
            days = {}
            for d in sorted(self.edits[f]):
                days[schedule.DAY_TYPES[d]] = [
                    {"hour": s["hour"], "map": list(s["map"]), "point": s["point"],
                     **({"behaviour": list(s["behaviour"])} if list(s.get("behaviour", [0, 1, 2])) != [0, 1, 2] else {})}
                    for s in self.edits[f][d]]
            if days:
                out[self._key(f)] = days
        if out:
            self.mod.doc["schedules"] = out
        else:
            self.mod.doc.pop("schedules", None)
        self.mod.save()
        self._set_dirty(False)
        return True
