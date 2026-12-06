"""Cutscene editor: build a villager scene step by step (lines, motions, faces, effects, gifts,
affection, choices) without writing a script. Each cutscene is saved as cutscenes/<id>.json in the
mod's folder; saving also writes cutscenes/<id>.opal and the mod.json's named event, flags and
messages (apmod/cutscene.py)."""

import copy
import json
from pathlib import Path

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QAction, QBrush, QColor
from PySide6.QtWidgets import (QCheckBox, QComboBox, QDoubleSpinBox, QFormLayout, QGroupBox, QHBoxLayout,
                               QInputDialog, QLabel, QLineEdit, QListWidget, QListWidgetItem, QMenu,
                               QMessageBox, QPlainTextEdit, QPushButton, QScrollArea, QSpinBox, QSplitter,
                               QStackedWidget, QToolButton, QTreeWidget, QTreeWidgetItem, QVBoxLayout, QWidget)

from apmod import cutscene, motions
from .dialogue import preview_html, text_problems
from .widgets import ItemPicker

STEP_TYPES = [("say", "Line (the villager says)"), ("narration", "Narration (no speaker)"),
              ("motion", "Motion"), ("face", "Face"), ("effect", "Effect over the head"),
              ("turn", "Turn to face the other"), ("wait", "Wait"), ("give", "Give an item"),
              ("affection", "Change affection"), ("choice", "Choice (2-3 answers)")]
SEASONS = [(None, "Any season"), ("spring", "Spring"), ("summer", "Summer"), ("fall", "Fall"), ("winter", "Winter")]


def _who_label(who, vname):
    return {"villager": vname, "player": "You", "narration": "Narration"}.get(who, who)


class CutsceneEditor(QWidget):
    dirty = Signal(bool)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.scenes = {}          # id -> cutscene
        self.cur = None           # current id
        self.deleted = set()
        self._dirty = self._loading = False
        self.known = None         # script commands seen in the game's own scripts (for checking)

        # ---- list of cutscenes
        left = QWidget()
        ll = QVBoxLayout(left)
        ll.setContentsMargins(0, 0, 0, 0)
        ll.addWidget(QLabel("Cutscenes in this mod"))
        self.list = QListWidget()
        self.list.currentRowChanged.connect(self._scene_picked)
        ll.addWidget(self.list, 1)
        row = QHBoxLayout()
        b = QPushButton("New…")
        b.clicked.connect(self._new)
        row.addWidget(b)
        self.b_dup = QPushButton("Copy…")
        self.b_dup.clicked.connect(self._duplicate)
        row.addWidget(self.b_dup)
        self.b_del = QPushButton("Delete")
        self.b_del.clicked.connect(self._delete)
        row.addWidget(self.b_del)
        ll.addLayout(row)
        self.other = QLabel()
        self.other.setWordWrap(True)
        self.other.setStyleSheet("color: palette(mid);")
        ll.addWidget(self.other)

        # ---- settings
        sett = QGroupBox("When it plays")
        f = QFormLayout(sett)
        self.s_title = QLineEdit()
        self.s_villager = QComboBox()
        for n, name in sorted(data.villagers().items()):
            if not name.startswith("("):
                self.s_villager.addItem(f"{name} ({n})", n)
        self.s_staging = QComboBox()
        self.s_staging.addItem("Talk to them (anywhere)", "talk")
        self.s_staging.addItem("Step out of your house (they're waiting at the door)", "house")
        hours = QHBoxLayout()
        self.s_h0, self.s_h1 = QSpinBox(), QSpinBox()
        for sp, v in ((self.s_h0, 0), (self.s_h1, 24)):
            sp.setRange(0, 24)
            sp.setSuffix(":00")
            hours.addWidget(sp)
        hours.insertWidget(1, QLabel("to"))
        hours.addStretch(1)
        self.s_hearts = QDoubleSpinBox()
        self.s_hearts.setRange(0, 10)
        self.s_hearts.setSingleStep(0.5)
        self.s_hearts.setDecimals(1)
        self.s_hearts.setSuffix(" hearts or more")
        self.s_season = QComboBox()
        for key, label in SEASONS:
            self.s_season.addItem(label, key)
        after = QHBoxLayout()
        self.s_after = QComboBox()
        self.s_answer = QComboBox()
        after.addWidget(self.s_after, 2)
        after.addWidget(self.s_answer, 1)
        self.s_once = QCheckBox("Only once")
        f.addRow("Title", self.s_title)
        f.addRow("Villager", self.s_villager)
        f.addRow("Starts when you", self.s_staging)
        f.addRow("Between", hours)
        f.addRow("Affection", self.s_hearts)
        f.addRow("Season", self.s_season)
        f.addRow("After", after)
        f.addRow("", self.s_once)
        for w in (self.s_villager, self.s_staging, self.s_season, self.s_after, self.s_answer):
            w.currentIndexChanged.connect(self._settings_edited)
        for w in (self.s_h0, self.s_h1):
            w.valueChanged.connect(self._settings_edited)
        self.s_hearts.valueChanged.connect(self._settings_edited)
        self.s_once.toggled.connect(self._settings_edited)
        self.s_title.textEdited.connect(self._settings_edited)

        # ---- steps
        steps = QGroupBox("Steps")
        sl = QVBoxLayout(steps)
        self.tree = QTreeWidget()
        self.tree.setHeaderHidden(True)
        self.tree.currentItemChanged.connect(lambda *_: self._step_picked())
        sl.addWidget(self.tree, 1)
        row = QHBoxLayout()
        add = QToolButton()
        add.setText("Add step")
        add.setPopupMode(QToolButton.InstantPopup)
        menu = QMenu(add)
        for key, label in STEP_TYPES:
            a = QAction(label, menu)
            a.triggered.connect(lambda _=False, k=key: self._add_step(k))
            menu.addAction(a)
        add.setMenu(menu)
        row.addWidget(add)
        for text, fn in (("Delete", self._del_step), ("Up", lambda: self._move(-1)), ("Down", lambda: self._move(1))):
            b = QPushButton(text)
            b.clicked.connect(fn)
            row.addWidget(b)
        self.b_answer = QPushButton("Add answer")
        self.b_answer.clicked.connect(self._add_answer)
        row.addWidget(self.b_answer)
        row.addStretch(1)
        sl.addLayout(row)

        mid = QSplitter(Qt.Vertical)
        mid.addWidget(sett)
        mid.addWidget(steps)
        mid.setStretchFactor(1, 2)

        # ---- step editor
        right = QWidget()
        rl = QVBoxLayout(right)
        rl.setContentsMargins(0, 0, 0, 0)
        self.step_title = QLabel()
        rl.addWidget(self.step_title)
        self.pages = QStackedWidget()
        self.editors = {}
        self._build_editors()
        rl.addWidget(self.pages)
        self.preview = QLabel()
        self.preview.setTextFormat(Qt.RichText)
        self.preview.setWordWrap(True)
        self.preview.setAlignment(Qt.AlignTop)
        self.warn = QLabel()
        self.warn.setWordWrap(True)
        self.warn.setStyleSheet("color: #c03030;")
        rl.addWidget(self.warn)
        sc = QScrollArea()
        sc.setWidgetResizable(True)
        sc.setWidget(self.preview)
        rl.addWidget(sc, 1)
        self.check = QLabel()
        self.check.setWordWrap(True)
        rl.addWidget(self.check)
        self.b_script = QPushButton("Show the script")
        self.b_script.setCheckable(True)
        self.script = QPlainTextEdit()
        self.script.setReadOnly(True)
        self.script.setVisible(False)
        self.b_script.toggled.connect(lambda on: (self.script.setVisible(on), on and self._show_script()))
        rl.addWidget(self.b_script)
        rl.addWidget(self.script, 2)

        split = QSplitter(Qt.Horizontal)
        split.addWidget(left)
        split.addWidget(mid)
        split.addWidget(right)
        split.setSizes([240, 560, 520])
        self.body = split
        lay = QVBoxLayout(self)
        lay.addWidget(split, 1)
        hint = QLabel("Cutscenes are new events: Save, then Build mods (or start the game) to play them. "
                      "Talk cutscenes start when you talk to the villager while its conditions hold.")
        hint.setWordWrap(True)
        hint.setStyleSheet("color: palette(mid);")
        lay.addWidget(hint)
        self.setEnabled(False)

    # ---- step editor pages
    def _build_editors(self):
        def page(name, rows):
            w = QWidget()
            f = QFormLayout(w)
            for label, widget in rows:
                f.addRow(label, widget)
            self.pages.addWidget(w)
            self.editors[name] = w
            return w

        def who_box(with_player=True):
            b = QComboBox()
            b.addItem("Villager", "villager")
            if with_player:
                b.addItem("You (the player)", "player")
            b.currentIndexChanged.connect(lambda: self._edit("who", b.currentData()))
            return b

        page("none", [("", QLabel("Pick a step, or add one."))])
        self.e_text = QPlainTextEdit()
        self.e_text.setFixedHeight(110)
        self.e_text.textChanged.connect(lambda: self._edit("text", self.e_text.toPlainText()))
        page("say", [("Text", self.e_text), ("", QLabel("%A% is your name. A new line: Enter; a new page: %g%."))])
        self.e_motion_who = who_box()
        self.e_motion = QComboBox()
        for n, name in sorted({**motions.VILLAGER_MOTIONS, **motions.PLAYER_MOTIONS}.items()):
            self.e_motion.addItem(f"{n}: {name}", n)
        self.e_motion.currentIndexChanged.connect(lambda: self._edit("motion", self.e_motion.currentData()))
        page("motion", [("Who", self.e_motion_who), ("Motion", self.e_motion),
                        ("", QLabel("Motions were named from Hamilton and the player; 402-404 are Hamilton's own."))])
        self.e_face_who = who_box()
        self.e_face = QComboBox()
        for n, name in sorted(motions.FACES.items()):
            self.e_face.addItem(f"{n}: {name}", n)
        self.e_face.currentIndexChanged.connect(lambda: self._edit("face", self.e_face.currentData()))
        page("face", [("Who", self.e_face_who), ("Face", self.e_face)])
        self.e_effect_who = who_box()
        self.e_effect = QComboBox()
        for n, name in sorted(motions.EFFECTS.items()):
            self.e_effect.addItem(f"{n}: {name}", n)
        self.e_effect.currentIndexChanged.connect(lambda: self._edit("effect", self.e_effect.currentData()))
        page("effect", [("Over", self.e_effect_who), ("Effect", self.e_effect)])
        self.e_turn_who = who_box()
        page("turn", [("Who turns", self.e_turn_who)])
        self.e_wait = QDoubleSpinBox()
        self.e_wait.setRange(0.1, 10)
        self.e_wait.setSuffix(" s")
        self.e_wait.valueChanged.connect(lambda v: self._edit("seconds", round(v, 2)))
        page("wait", [("Seconds", self.e_wait)])
        self.e_item = ItemPicker(self.data)
        self.e_item.picked.connect(lambda v: self._edit("item", v))
        self.e_count = QSpinBox()
        self.e_count.setRange(1, 99)
        self.e_count.valueChanged.connect(lambda v: self._edit("count", v))
        self.e_handover = QCheckBox("Hand it over like the game does (jingle, sparkle, you hold it up)")
        self.e_handover.toggled.connect(lambda on: self._edit("handover", on))
        page("give", [("Item", self.e_item), ("How many", self.e_count), ("", self.e_handover),
                      ("", QLabel("A \"You got …!\" message follows. A full rucksack gets the game's own "
                                  "throw-away screen after the cutscene."))])
        self.e_points = QSpinBox()
        self.e_points.setRange(-1000, 1000)
        self.e_points.setSingleStep(25)
        self.e_points.setSuffix(" points (100 = one heart)")
        self.e_points.valueChanged.connect(lambda v: self._edit("points", v))
        page("affection", [("Change", self.e_points)])
        self.e_question = QPlainTextEdit()
        self.e_question.setFixedHeight(70)
        self.e_question.textChanged.connect(lambda: self._edit("question", self.e_question.toPlainText()))
        page("choice", [("Question", self.e_question),
                        ("", QLabel("Each answer has its own steps: pick an answer in the list to\nchange its "
                                    "text, and add steps under it. Which answer was picked is\nremembered "
                                    "for later cutscenes (\"After … answer n\")."))])
        self.e_answer = QLineEdit()
        self.e_answer.setMaxLength(40)
        self.e_answer.textEdited.connect(lambda t: self._edit("text", t))
        page("answer", [("Answer", self.e_answer)])

    # ---- loading
    def set_mod(self, mod, all_mods=()):
        self.mod = mod
        self.setEnabled(mod is not None and not mod.error)
        self.scenes, self.deleted = {}, set()
        folder = mod.folder / "cutscenes" if mod else None
        if folder and folder.is_dir():
            for p in sorted(folder.glob("*.json")):
                try:
                    c = json.loads(p.read_text(encoding="utf-8"))
                    self.scenes[c["id"]] = c
                except (OSError, ValueError, KeyError):
                    pass
        others = [k for k in ((mod.doc.get("events") or {}) if mod else {}) if k not in self.scenes]
        self.other.setText(("This mod also has hand-written events (" + ", ".join(others[:6]) +
                            "); edit their scripts in a text editor.") if others else "")
        self._fill_list()
        self._set_dirty(False)

    def _fill_list(self, select=None):
        self._loading = True
        self.list.clear()
        for cid, c in self.scenes.items():
            it = QListWidgetItem(c.get("title") or cid)
            it.setData(Qt.UserRole, cid)
            it.setToolTip(cid)
            self.list.addItem(it)
        self._loading = False
        ids = list(self.scenes)
        row = ids.index(select) if select in ids else (0 if ids else -1)
        self.list.setCurrentRow(row)
        if row < 0:
            self._scene_picked(-1)

    def scene(self):
        return self.scenes.get(self.cur)

    def _scene_picked(self, row):
        if self._loading:
            return
        it = self.list.item(row) if row >= 0 else None
        self.cur = it.data(Qt.UserRole) if it else None
        c = self.scene()
        self.body.widget(1).setEnabled(c is not None)
        self.body.widget(2).setEnabled(c is not None)
        self.b_dup.setEnabled(c is not None)
        self.b_del.setEnabled(c is not None)
        if c is None:
            self.tree.clear()
            return
        self._loading = True
        self.s_title.setText(c.get("title", ""))
        i = self.s_villager.findData(int(c.get("villager", 17)))
        self.s_villager.setCurrentIndex(max(i, 0))
        self.s_staging.setCurrentIndex(max(self.s_staging.findData(c.get("staging", "talk")), 0))
        h = list(c.get("hours") or [0, 24])
        self.s_h0.setValue(h[0])
        self.s_h1.setValue(h[1])
        self.s_hearts.setValue(float(c.get("hearts") or 0))
        self.s_season.setCurrentIndex(max(self.s_season.findData(c.get("season")), 0))
        self.s_after.clear()
        self.s_after.addItem("(no other cutscene needed)", None)
        for cid, o in self.scenes.items():
            if cid != self.cur:
                self.s_after.addItem(f"\"{o.get('title') or cid}\" has played", cid)
        self.s_after.setCurrentIndex(max(self.s_after.findData(c.get("after")), 0))
        self._fill_answers(c)
        self.s_once.setChecked(bool(c.get("once", True)))
        self._loading = False
        self._fill_tree()
        self._check()

    def _fill_answers(self, c):
        self.s_answer.clear()
        self.s_answer.addItem("with any answer", None)
        other = self.scenes.get(c.get("after")) if c.get("after") else None
        if other is not None:
            first = next((s for s in cutscene.walk(other["steps"]) if s["type"] == "choice"), None)
            if first is not None:
                for k, a in enumerate(first.get("answers", []), 1):
                    self.s_answer.addItem(f"answered \"{a.get('text', '')}\"", k)
        self.s_answer.setEnabled(self.s_answer.count() > 1)
        self.s_answer.setCurrentIndex(max(self.s_answer.findData(c.get("after_answer")), 0))

    # ---- the steps tree; an item's data is its path: (i,) or (i, "a", k) or (i, "a", k, j, ...)
    def _vname(self):
        return self.data.villagers().get(int(self.scene()["villager"]), "Villager")

    def _label(self, s):
        t, v = s["type"], self._vname()
        who = _who_label(s.get("who", "villager"), v)
        short = lambda x: (x.replace("\n", " ")[:60] + ("…" if len(x) > 60 else ""))
        if t == "say":
            return (f"Narration: {short(s.get('text', ''))}" if s.get("who") == "narration"
                    else f"{v}: {short(s.get('text', ''))}")
        if t == "motion":
            return f"Motion ({who}): {s['motion']} {motions.motion_name(s['motion'])}"
        if t == "face":
            return f"Face ({who}): {motions.face_name(s['face'])}"
        if t == "effect":
            return f"Effect over {who}: {motions.effect_name(s['effect']) or s['effect']}"
        if t == "turn":
            return f"{who} turns to face the other"
        if t == "wait":
            return f"Wait {s.get('seconds', 1):g} s"
        if t == "give":
            return f"Give {s.get('count', 1)} × {self.data.item_name(s.get('item', -1))}"
        if t == "affection":
            p = int(s.get("points", 0))
            return f"Affection {'+' if p >= 0 else ''}{p}"
        if t == "choice":
            return f"Choice: {short(s.get('question', ''))}"
        return t

    def _fill_tree(self, select=None):
        self.tree.clear()

        def add(parent, steps, path):
            for i, s in enumerate(steps):
                p = path + (i,)
                it = QTreeWidgetItem(parent, [self._label(s)])
                it.setData(0, Qt.UserRole, p)
                if s["type"] == "choice":
                    it.setExpanded(True)
                    for k, a in enumerate(s.get("answers", [])):
                        ai = QTreeWidgetItem(it, [f"Answer {k + 1}: {a.get('text', '')}"])
                        ai.setData(0, Qt.UserRole, p + ("a", k))
                        ai.setForeground(0, QBrush(QColor(60, 110, 170)))
                        add(ai, a.get("steps", []), p + ("a", k))
                        ai.setExpanded(True)
                    it.setExpanded(True)
                if p == select:
                    self.tree.setCurrentItem(it)
        add(self.tree.invisibleRootItem(), self.scene()["steps"], ())
        if select is not None and not self.tree.currentItem():
            for it in self.tree.findItems("*", Qt.MatchWildcard | Qt.MatchRecursive):
                if it.data(0, Qt.UserRole) == select:
                    self.tree.setCurrentItem(it)
        self._step_picked()

    def _resolve(self, path):
        """(the list holding the step, index, the step) for a path; for an answer: (answers, k, answer)."""
        steps = self.scene()["steps"]
        i = 0
        holder, idx, obj = None, None, None
        while i < len(path):
            if path[i] == "a":
                holder, idx = obj["answers"], path[i + 1]
                obj = holder[idx]
                steps = obj.setdefault("steps", [])
                i += 2
            else:
                holder, idx = steps, path[i]
                obj = steps[idx]
                i += 1
        return holder, idx, obj

    def current_path(self):
        it = self.tree.currentItem()
        return it.data(0, Qt.UserRole) if it else None

    def _step_picked(self):
        path = self.current_path()
        self._loading = True
        is_answer = bool(path) and len(path) >= 2 and path[-2] == "a"
        self.b_answer.setEnabled(False)
        if not path:
            self.pages.setCurrentWidget(self.editors["none"])
            self.step_title.setText("")
            self.preview.setText("")
            self.warn.setText("")
            self._loading = False
            return
        _, _, s = self._resolve(path)
        if is_answer:
            self.pages.setCurrentWidget(self.editors["answer"])
            self.e_answer.setText(s.get("text", ""))
            self.step_title.setText(f"<b>Answer {path[-1] + 1}</b> (add steps to run when it's picked)")
            self.preview.setText("")
            self.warn.setText("")
            self._loading = False
            return
        t = s["type"]
        self.step_title.setText(f"<b>{dict(STEP_TYPES).get(t, t)}</b>")
        key = "say" if t == "say" else t
        self.pages.setCurrentWidget(self.editors[key])
        if t == "say":
            self.e_text.setPlainText(s.get("text", ""))
            self.step_title.setText("<b>Narration</b>" if s.get("who") == "narration" else f"<b>{self._vname()} says</b>")
        elif t == "motion":
            self.e_motion_who.setCurrentIndex(self.e_motion_who.findData(s.get("who", "villager")))
            self.e_motion.setCurrentIndex(max(self.e_motion.findData(s["motion"]), 0))
        elif t == "face":
            self.e_face_who.setCurrentIndex(self.e_face_who.findData(s.get("who", "villager")))
            self.e_face.setCurrentIndex(max(self.e_face.findData(s["face"]), 0))
        elif t == "effect":
            self.e_effect_who.setCurrentIndex(self.e_effect_who.findData(s.get("who", "villager")))
            self.e_effect.setCurrentIndex(max(self.e_effect.findData(s["effect"]), 0))
        elif t == "turn":
            self.e_turn_who.setCurrentIndex(self.e_turn_who.findData(s.get("who", "villager")))
        elif t == "wait":
            self.e_wait.setValue(float(s.get("seconds", 1)))
        elif t == "give":
            self.e_item.set_item(s.get("item", -1))
            self.e_count.setValue(int(s.get("count", 1)))
            self.e_handover.setChecked(bool(s.get("handover", True)))
        elif t == "affection":
            self.e_points.setValue(int(s.get("points", 0)))
        elif t == "choice":
            self.e_question.setPlainText(s.get("question", ""))
            self.b_answer.setEnabled(len(s.get("answers", [])) < 3)
        self._show_preview(s)
        self._loading = False

    def _show_preview(self, s):
        text = ""
        if s["type"] == "say":
            text = s.get("text", "")
        elif s["type"] == "choice":
            text = s.get("question", "") + "\n" + "\n".join("▸ " + a.get("text", "") for a in s.get("answers", []))
        self.preview.setText(preview_html(text, self.data) if text else "")
        probs = text_problems(text) if text else []
        self.warn.setText(("Check: " + "; ".join(probs) + ".") if probs else "")

    # ---- editing
    def _edit(self, field, value):
        if self._loading or self.scene() is None:
            return
        path = self.current_path()
        if not path:
            return
        _, _, s = self._resolve(path)
        s[field] = value
        it = self.tree.currentItem()
        if len(path) >= 2 and path[-2] == "a":
            it.setText(0, f"Answer {path[-1] + 1}: {s.get('text', '')}")
        else:
            it.setText(0, self._label(s))
            self._show_preview(s)
        self._changed()

    def _settings_edited(self, *_):
        if self._loading or self.scene() is None:
            return
        c = self.scene()
        c["title"] = self.s_title.text().strip() or c["id"]
        c["villager"] = self.s_villager.currentData()
        c["staging"] = self.s_staging.currentData()
        c["hours"] = [self.s_h0.value(), self.s_h1.value()]
        c["hearts"] = self.s_hearts.value()
        c["season"] = self.s_season.currentData()
        after = self.s_after.currentData()
        if after != c.get("after"):
            c["after"] = after
            c["after_answer"] = None
            self._loading = True
            self._fill_answers(c)
            self._loading = False
        else:
            c["after_answer"] = self.s_answer.currentData()
        c["once"] = self.s_once.isChecked()
        self.list.currentItem().setText(c["title"])
        for it in self.tree.findItems("*", Qt.MatchWildcard | Qt.MatchRecursive):
            p = it.data(0, Qt.UserRole)
            if p and not (len(p) >= 2 and p[-2] == "a"):
                it.setText(0, self._label(self._resolve(p)[2]))
        self._changed()

    def _new_step(self, kind):
        if kind == "say":
            return {"type": "say", "who": "villager", "text": ""}
        if kind == "narration":
            return {"type": "say", "who": "narration", "text": ""}
        return {"motion": {"type": "motion", "who": "villager", "motion": 153},
                "face": {"type": "face", "who": "villager", "face": 1},
                "effect": {"type": "effect", "who": "villager", "effect": 104},
                "turn": {"type": "turn", "who": "villager"},
                "wait": {"type": "wait", "seconds": 1},
                "give": {"type": "give", "item": 825, "count": 1, "handover": True},
                "affection": {"type": "affection", "points": 100},
                "choice": {"type": "choice", "question": "",
                           "answers": [{"text": "Yes", "steps": []}, {"text": "No", "steps": []}]}}[kind]

    def _add_step(self, kind):
        if self.scene() is None:
            return
        path = self.current_path()
        step = self._new_step(kind)
        if not path:
            steps, at, base = self.scene()["steps"], len(self.scene()["steps"]), ()
        elif len(path) >= 2 and path[-2] == "a":          # into an answer: at its end
            _, _, ans = self._resolve(path)
            steps, at, base = ans.setdefault("steps", []), len(ans.get("steps", [])), path
        else:                                              # after the selected step
            steps, idx, _ = self._resolve(path)
            at, base = idx + 1, path[:-1]
        steps.insert(at, step)
        self._fill_tree(select=base + (at,))
        self._changed()

    def _add_answer(self):
        path = self.current_path()
        if not path:
            return
        _, _, s = self._resolve(path)
        if s.get("type") == "choice" and len(s.get("answers", [])) < 3:
            s["answers"].append({"text": "Maybe", "steps": []})
            self._fill_tree(select=path)
            self._changed()

    def _del_step(self):
        path = self.current_path()
        if not path:
            return
        holder, idx, s = self._resolve(path)
        if len(path) >= 2 and path[-2] == "a":
            if len(holder) <= 2:
                QMessageBox.information(self, "Answers", "A choice needs at least two answers.")
                return
        del holder[idx]
        self._fill_tree(select=path[:-1] + (max(0, idx - 1),) if holder else None)
        self._changed()

    def _move(self, d):
        path = self.current_path()
        if not path:
            return
        holder, idx, _ = self._resolve(path)
        j = idx + d
        if not 0 <= j < len(holder):
            return
        holder[idx], holder[j] = holder[j], holder[idx]
        self._fill_tree(select=path[:-1] + (j,))
        self._changed()

    # ---- scenes
    def _ask_id(self, title, suggestion=""):
        cid, ok = QInputDialog.getText(self, title, "A short name (letters, digits and _), used for the event,\n"
                                       "its flags and messages:", text=suggestion)
        cid = (cid or "").strip()
        if not ok or not cid:
            return None
        if not cutscene.ID.match(cid):
            QMessageBox.information(self, "Name", "Use letters, digits and _, starting with a letter.")
            return None
        taken = set(self.scenes) | set((self.mod.doc.get("events") or {}))
        if cid in taken:
            QMessageBox.information(self, "Name", "This mod already has an event with that name.")
            return None
        return cid

    def _new(self):
        if self.mod is None:
            return
        cid = self._ask_id("New cutscene")
        if not cid:
            return
        self.scenes[cid] = cutscene.new(cid)
        self.deleted.discard(cid)
        self._fill_list(select=cid)
        self._changed()

    def _duplicate(self):
        c = self.scene()
        if c is None:
            return
        cid = self._ask_id("Copy cutscene", c["id"] + "_2")
        if not cid:
            return
        n = copy.deepcopy(c)
        n["id"], n["title"] = cid, (c.get("title") or c["id"]) + " (copy)"
        self.scenes[cid] = n
        self._fill_list(select=cid)
        self._changed()

    def _delete(self):
        c = self.scene()
        if c is None:
            return
        if QMessageBox.question(self, "Delete", f"Delete the cutscene \"{c.get('title') or c['id']}\"? "
                                "(Its files are moved to the trash when you save.)") != QMessageBox.Yes:
            return
        del self.scenes[c["id"]]
        self.deleted.add(c["id"])
        self._fill_list()
        self._changed()

    # ---- checking and saving
    def _known(self):
        if self.known is None:
            from apmod import opal
            try:
                self.known = opal.usage(self.data.files / "script")
            except OSError:
                self.known = {}
        return self.known

    def _check(self):
        c = self.scene()
        if c is None:
            self.check.setText("")
            return
        probs = cutscene.problems(c, self._known())
        self.check.setText(("<b>Fix before saving:</b> " + " ".join(probs)) if probs else "Ready to save.")
        self.check.setStyleSheet("color: #c03030;" if probs else "color: #2e7d32;")
        if self.script.isVisible():
            self._show_script()

    def _show_script(self):
        c = self.scene()
        if c is not None:
            self.script.setPlainText(cutscene.generate(c)[0])

    def _changed(self):
        self._check()
        self._set_dirty(True)

    def _set_dirty(self, on):
        self._dirty = on
        self.dirty.emit(on)

    def is_dirty(self):
        return self._dirty

    def save(self):
        if self.mod is None or not self._dirty:
            return True
        bad = {cid: cutscene.problems(c, self._known()) for cid, c in self.scenes.items()}
        bad = {k: v for k, v in bad.items() if v}
        if bad:
            QMessageBox.warning(self, "Cutscenes", "\n".join(f"{self.scenes[k].get('title') or k}: {' '.join(v)}"
                                                           for k, v in bad.items()))
            return False
        folder = self.mod.folder / "cutscenes"
        folder.mkdir(exist_ok=True)
        from PySide6.QtCore import QFile
        for cid in self.deleted:
            cutscene.remove(self.mod.doc, cid)
            for ext in (".json", ".opal"):
                p = folder / (cid + ext)
                if p.exists():
                    QFile.moveToTrash(str(p))
        self.deleted.clear()
        for cid, c in self.scenes.items():
            script, msgs, ans = cutscene.generate(c)
            (folder / f"{cid}.json").write_text(json.dumps(c, indent=1, ensure_ascii=False) + "\n", encoding="utf-8")
            (folder / f"{cid}.opal").write_text(script, encoding="utf-8")
            cutscene.apply(self.mod.doc, c, ans, msgs)
        self.mod.save()
        self._set_dirty(False)
        return True
