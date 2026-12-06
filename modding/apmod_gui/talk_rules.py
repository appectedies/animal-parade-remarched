"""The rule editor for "talk_rules" (apmod/talk_rules.py): when a villager says one of their talk lines."""

import copy

from PySide6.QtWidgets import (QCheckBox, QComboBox, QDialog, QDialogButtonBox, QFormLayout, QGridLayout,
                               QHBoxLayout, QLabel, QLineEdit, QSpinBox, QVBoxLayout, QWidget)

from apmod import talk_rules as tr
from apmod.talk_triggers import MAIN_FLAG
from .widgets import ItemPicker

SEASONS = ["spring", "summer", "autumn", "winter"]
WEEKDAYS = ["monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday"]
WEATHER = [("Sunny", ["clear", "sunny"]), ("Cloudy", ["cloudy"]), ("Rain", ["rain"]),
           ("Thunderstorm", ["thunderstorm"]), ("Typhoon", ["typhoon"]), ("Snow", ["snow"]),
           ("Heavy snow", ["heavy_snow"])]
HOW = [("Once a day", "day"), ("Once per area visit", "visit"), ("Any time", "any"), ("Once ever", "once")]


def _boxes(names, labels=None):
    w = QWidget()
    lay = QHBoxLayout(w)
    lay.setContentsMargins(0, 0, 0, 0)
    boxes = {}
    for i, n in enumerate(names):
        b = QCheckBox((labels or names)[i].capitalize() if not labels else labels[i])
        b.setChecked(True)
        lay.addWidget(b)
        boxes[n] = b
    lay.addStretch(1)
    return w, boxes


def _optional_spin(lo, hi, text):
    w = QWidget()
    lay = QHBoxLayout(w)
    lay.setContentsMargins(0, 0, 0, 0)
    on = QCheckBox(text)
    spin = QSpinBox()
    spin.setRange(lo, hi)
    spin.setEnabled(False)
    on.toggled.connect(spin.setEnabled)
    lay.addWidget(on)
    lay.addWidget(spin)
    lay.addStretch(1)
    return w, on, spin


class RuleDialog(QDialog):
    """Edit one rule. Conditions the form doesn't show are kept as they are."""

    def __init__(self, data, rule, villager, villager_name, line, parent=None):
        super().__init__(parent)
        self.setWindowTitle(f"When {villager_name} says line {line}")
        self.data, self.rule, self.villager, self.line = data, copy.deepcopy(rule), villager, line
        lay = QVBoxLayout(self)
        intro = QLabel("The game checks your rules after gifts and carried animals, before festivals, story "
                       "lines and everything else. The first rule that passes and wins its chance roll is "
                       "said. Rules run in the native port only (not in Dolphin).")
        intro.setWordWrap(True)
        lay.addWidget(intro)
        form = QFormLayout()
        lay.addLayout(form)

        self.who = QComboBox()
        self.who.addItem(f"{villager_name} only", "this")
        self.who.addItem("Everyone who has this line (the same number in every talk file)", "any")
        self.who.addItem("These villagers (talk numbers)…", "list")
        self.who_list = QLineEdit()
        self.who_list.setPlaceholderText("e.g. 17, 18, 23")
        self.who.currentIndexChanged.connect(lambda: self.who_list.setVisible(self.who.currentData() == "list"))
        row = QHBoxLayout()
        row.addWidget(self.who, 1)
        row.addWidget(self.who_list)
        form.addRow("Who", row)
        self.slot = QComboBox()
        self.slot.addItem("Main line", "main")
        self.slot.addItem("Greeting (said first)", "greeting")
        form.addRow("Said as", self.slot)
        self.chance = QSpinBox()
        self.chance.setRange(0, 100)
        self.chance.setSuffix(" %")
        form.addRow("Chance", self.chance)
        self.how = QComboBox()
        for label, v in HOW:
            self.how.addItem(label, v)
        self.how.setToolTip("Once ever keeps a story flag for this rule (added to the mod's flags; the build "
                            "gives it a number)")
        form.addRow("How often", self.how)

        w, self.h_on, self.h_from = _optional_spin(0, 23, "From")
        self.h_to = QSpinBox()
        self.h_to.setRange(0, 23)
        self.h_to.setValue(23)
        self.h_to.setEnabled(False)
        self.h_on.toggled.connect(self.h_to.setEnabled)
        w.layout().insertWidget(3, QLabel("to"))
        w.layout().insertWidget(4, self.h_to)
        w.layout().insertWidget(5, QLabel("o'clock (both included)"))
        form.addRow("Hours", w)
        w, self.seasons = _boxes(SEASONS)
        form.addRow("Seasons", w)
        w, self.weekdays = _boxes(WEEKDAYS, [d[:3].capitalize() for d in WEEKDAYS])
        form.addRow("Days", w)
        w, self.weather = _boxes([label for label, _ in WEATHER], [label for label, _ in WEATHER])
        form.addRow("Weather", w)
        w, self.hmin_on, self.hmin = _optional_spin(0, 10, "At least")
        w2, self.hmax_on, self.hmax = _optional_spin(0, 10, "at most")
        w.layout().insertWidget(2, w2)
        form.addRow("Hearts", w)
        self.spouse = QComboBox()
        for label, v in (("Doesn't matter", None), ("Only when they're your spouse", 1),
                         ("Only when they're not your spouse", 0)):
            self.spouse.addItem(label, v)
        form.addRow("Your spouse", self.spouse)
        self.married = QComboBox()
        for label, v in (("Doesn't matter", None), ("Only when you're married", 1), ("Only when you're single", 0)):
            self.married.addItem(label, v)
        form.addRow("You", self.married)
        w, self.s_from_on, self.s_from = _optional_spin(0, 200, "From main event")
        w2, self.s_to_on, self.s_to = _optional_spin(0, 200, "until main event")
        w.layout().insertWidget(2, w2)
        w.setToolTip("The main story's progress (story flag 1472 + the event number; the Dialogue tab's story "
                     "lines show the game's own ranges)")
        form.addRow("Story", w)
        w = QWidget()
        hl = QHBoxLayout(w)
        hl.setContentsMargins(0, 0, 0, 0)
        self.held_on = QCheckBox("Only when you're holding")
        self.held = ItemPicker(data)
        self.held.setEnabled(False)
        self.held_on.toggled.connect(self.held.setEnabled)
        hl.addWidget(self.held_on)
        hl.addWidget(self.held, 1)
        form.addRow("Item", w)
        self.extra = QLabel()
        self.extra.setWordWrap(True)
        lay.addWidget(self.extra)
        self.problem = QLabel()
        self.problem.setStyleSheet("color: #c03030;")
        lay.addWidget(self.problem)
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(self._ok)
        bb.rejected.connect(self.reject)
        lay.addWidget(bb)
        self._load()

    # ---- rule -> form
    def _load(self):
        r = self.rule
        who = r.get("who", self.villager)
        if who == "any":
            self.who.setCurrentIndex(1)
        elif who == self.villager or who == [self.villager]:
            self.who.setCurrentIndex(0)
        else:
            self.who.setCurrentIndex(2)
            self.who_list.setText(", ".join(map(str, who if isinstance(who, list) else [who])))
        self.who_list.setVisible(self.who.currentData() == "list")
        self.slot.setCurrentIndex(max(self.slot.findData(r.get("slot", "main")), 0))
        self.chance.setValue(r.get("chance", 100))
        self.how.setCurrentIndex(max(self.how.findData(r.get("how_often", "day")), 0))
        self.extra_conds = []
        for c in r.get("conditions", []):
            if not self._read(c):
                self.extra_conds.append(c)
        n = len(self.extra_conds)
        self.extra.setText(f"Plus {n} more condition{'s' if n > 1 else ''} written in mod.json (kept as "
                           f"{'they are' if n > 1 else 'it is'})." if n else "")

    def _read(self, c):
        ops = {k: v for k, v in c.items() if k in tr.OPS}
        w, t, f = c.get("world"), c.get("talk"), c.get("flag")
        if w == "hour" and set(ops) <= {">=", "<="} and len(ops) == 1:
            self.h_on.setChecked(True)
            (self.h_from if ">=" in ops else self.h_to).setValue(int(next(iter(ops.values()))))
            return True
        lists = {"season": self.seasons, "weekday": self.weekdays}
        if w in lists and len(ops) == 1 and set(ops) <= {"is", "not"}:
            op, v = next(iter(ops.items()))
            want = [str(x).lower() for x in (v if isinstance(v, list) else [v])]
            if not all(x in lists[w] for x in want):
                return False
            for name, box in lists[w].items():
                box.setChecked((name in want) == (op == "is"))
            return True
        if w == "weather" and len(ops) == 1 and set(ops) <= {"is", "not"}:
            op, v = next(iter(ops.items()))
            want = [str(x).lower() for x in (v if isinstance(v, list) else [v])]
            for label, names in WEATHER:
                self.weather[label].setChecked(any(n in want for n in names) == (op == "is"))
            return True
        if t == "hearts" and len(ops) == 1 and set(ops) <= {">=", "<="}:
            on, spin = (self.hmin_on, self.hmin) if ">=" in ops else (self.hmax_on, self.hmax)
            on.setChecked(True)
            spin.setValue(int(next(iter(ops.values()))))
            return True
        if t in ("spouse", "married") and list(ops) == ["is"] and ops["is"] in (0, 1):
            box = self.spouse if t == "spouse" else self.married
            box.setCurrentIndex(box.findData(ops["is"]))
            return True
        if t == "held_item" and list(ops) == ["is"] and isinstance(ops["is"], int):
            self.held_on.setChecked(True)
            self.held.set_item(ops["is"])
            return True
        if isinstance(f, int) and f >= MAIN_FLAG and len(ops) == 1:
            if ops.get("not") == 0:
                self.s_from_on.setChecked(True)
                self.s_from.setValue(f - MAIN_FLAG)
                return True
            if ops.get("is") == 0:
                self.s_to_on.setChecked(True)
                self.s_to.setValue(f - MAIN_FLAG)
                return True
        return False

    # ---- form -> rule
    def result_rule(self):
        r = {}
        mode = self.who.currentData()
        if mode == "this":
            r["who"] = self.villager
        elif mode == "any":
            r["who"] = "any"
        else:
            nums = [int(x) for x in self.who_list.text().replace(",", " ").split() if x.strip().isdigit()]
            r["who"] = nums[0] if len(nums) == 1 else nums
        r["line"] = self.line
        if self.slot.currentData() != "main":
            r["slot"] = self.slot.currentData()
        r["chance"] = self.chance.value()
        r["how_often"] = self.how.currentData()
        if r["how_often"] == "once":
            r["flag"] = self.rule.get("flag") or None   # (filled in by the editor)
        conds = []
        if self.h_on.isChecked():
            if self.h_from.value() > 0:
                conds.append({"world": "hour", ">=": self.h_from.value()})
            if self.h_to.value() < 23:
                conds.append({"world": "hour", "<=": self.h_to.value()})
        def pick(key, on, off):
            # the shorter way to say it: "is" the ticked ones or "not" the others
            if off:
                conds.append({"world": key, "is": on} if len(on) <= len(off) else {"world": key, "not": off})
        for key, boxes in (("season", self.seasons), ("weekday", self.weekdays)):
            pick(key, [n for n, b in boxes.items() if b.isChecked()], [n for n, b in boxes.items() if not b.isChecked()])
        pick("weather", [n for label, names in WEATHER if self.weather[label].isChecked() for n in names],
             [n for label, names in WEATHER if not self.weather[label].isChecked() for n in names])
        if self.hmin_on.isChecked():
            conds.append({"talk": "hearts", ">=": self.hmin.value()})
        if self.hmax_on.isChecked():
            conds.append({"talk": "hearts", "<=": self.hmax.value()})
        for key, box in (("spouse", self.spouse), ("married", self.married)):
            if box.currentData() is not None:
                conds.append({"talk": key, "is": box.currentData()})
        if self.s_from_on.isChecked():
            conds.append({"flag": MAIN_FLAG + self.s_from.value(), "not": 0})
        if self.s_to_on.isChecked():
            conds.append({"flag": MAIN_FLAG + self.s_to.value(), "is": 0})
        if self.held_on.isChecked() and self.held.item_id() is not None:
            conds.append({"talk": "held_item", "is": self.held.item_id()})
        conds += self.extra_conds
        if conds:
            r["conditions"] = conds
        return r

    def _ok(self):
        r = self.result_rule()
        if self.who.currentData() == "list" and not r["who"]:
            self.problem.setText("Give at least one talk number.")
            return
        for boxes, what in ((self.seasons, "season"), (self.weekdays, "day"), (self.weather, "kind of weather")):
            if not any(b.isChecked() for b in boxes.values()):
                self.problem.setText(f"Pick at least one {what}.")
                return
        self.accept()
