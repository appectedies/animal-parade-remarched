"""The "Mod settings" tab: the options a mod offers its players (mod.json "settings", see
apmod/mod_settings.py) and this computer's choices for them (the mod folder's settings.json, the
same file the game's Mods tab writes).

The declarations are part of the mod.json and are saved with it. The choices are written to
settings.json at once, as the game does; the game rebuilds the mods when it next starts (Play), or
use Build mods.
"""

import copy
import re

from PySide6.QtCore import Qt, Signal, QTimer
from PySide6.QtWidgets import (QAbstractItemView, QCheckBox, QComboBox, QDoubleSpinBox, QFormLayout, QGroupBox,
                               QHBoxLayout, QHeaderView, QLabel, QLineEdit, QListWidget, QListWidgetItem,
                               QMessageBox, QPlainTextEdit, QPushButton, QScrollArea, QSizePolicy, QSpinBox, QSplitter,
                               QStackedWidget, QTableWidget, QTableWidgetItem, QVBoxLayout, QWidget)

from apmod import mod_settings as ms

ID_RE = re.compile(r"^[A-Za-z0-9_.-]+$")
TYPES = [("bool", "On / off"), ("int", "Whole number"), ("float", "Number with decimals"), ("choice", "Choice from a list")]
BIG = 2_000_000_000
LIMITS = ("min", "max", "step")


def references(doc):
    """Every setting id the mod's sections use ({"$setting"}, "${id}", "$if"), one entry per use."""
    out = []

    def walk(node):
        if isinstance(node, dict):
            if set(node) == {"$setting"} and isinstance(node["$setting"], str):
                out.append(node["$setting"])
                return
            c = node.get("$if")
            if isinstance(c, str):
                out.append(c)
            elif isinstance(c, dict) and isinstance(c.get("setting"), str):
                out.append(c["setting"])
            for k, v in node.items():
                if k != "$if":
                    walk(v)
        elif isinstance(node, list):
            for v in node:
                walk(v)
        elif isinstance(node, str) and "${" in node:
            out.extend(ms._REF.findall(node))

    for k, v in doc.items():
        if k not in ("settings", "resolved_settings"):
            walk(v)
    return out


def renamed(node, old, new):
    """node with the setting old's uses changed to new."""
    if isinstance(node, dict):
        out = {}
        for k, v in node.items():
            if k == "$setting" and len(node) == 1 and v == old:
                out[k] = new
            elif k == "$if" and v == old:
                out[k] = new
            elif k == "$if" and isinstance(v, dict) and v.get("setting") == old:
                out[k] = {**v, "setting": new}
            else:
                out[k] = renamed(v, old, new)
        return out
    if isinstance(node, list):
        return [renamed(v, old, new) for v in node]
    if isinstance(node, str) and "${" in node:
        return node.replace("${" + old + "}", "${" + new + "}")
    return node


def _num_spin(decimals):
    s = QDoubleSpinBox()
    s.setRange(-BIG, BIG)
    s.setDecimals(decimals)
    return s


class ModSettingsEditor(QWidget):
    dirty = Signal(bool)
    choices_changed = Signal()   # settings.json was written

    def __init__(self, parent=None):
        super().__init__(parent)
        self.mod, self.decls, self.stored, self.renames = None, [], {}, []
        self._dirty = self._loading = False
        self._save_timer = QTimer(self, singleShot=True, interval=300, timeout=self._save_stored)

        lay = QVBoxLayout(self)
        intro = QLabel("Settings are options players change in the game's Mods tab (Settings under the mod). "
                       "Use one anywhere in the mod.json: <code>{\"$setting\": \"id\"}</code> for its value, "
                       "<code>${id}</code> inside text, or <code>\"$if\": \"id\"</code> in an object to keep that "
                       "object only when the setting is on (also <code>{\"setting\": \"id\", \"is\": …}</code> "
                       "with is, not, in, &lt;, &lt;=, &gt;, &gt;=).")
        intro.setWordWrap(True)
        intro.setTextFormat(Qt.RichText)
        lay.addWidget(intro)
        split = QSplitter(Qt.Horizontal)
        lay.addWidget(split, 1)
        self.problems = QLabel()
        self.problems.setWordWrap(True)
        self.problems.setTextFormat(Qt.RichText)
        lay.addWidget(self.problems)

        # ---- the list
        left = QWidget()
        ll = QVBoxLayout(left)
        ll.setContentsMargins(0, 0, 0, 0)
        ll.addWidget(QLabel("This mod's settings (in the order players see them)"))
        self.list = QListWidget()
        self.list.currentRowChanged.connect(self._picked)
        ll.addWidget(self.list, 1)
        row = QHBoxLayout()
        for text, fn in (("Add", self._add), ("Remove", self._remove), ("Up", lambda: self._move(-1)),
                         ("Down", lambda: self._move(1))):
            b = QPushButton(text)
            b.clicked.connect(fn)
            row.addWidget(b)
        ll.addLayout(row)
        split.addWidget(left)

        # ---- one setting
        self.form_box = QGroupBox("Setting")
        form = QFormLayout(self.form_box)
        self.f_id = QLineEdit()
        self.f_id.setToolTip("How the mod.json refers to it: letters, digits, _ . -. Renaming it renames its "
                             "uses in this mod when you save.")
        self.f_id.editingFinished.connect(self._id_done)
        form.addRow("ID", self.f_id)
        self.f_label = QLineEdit()
        self.f_label.setPlaceholderText("What players see (the ID when empty)")
        self.f_label.textEdited.connect(self._changed)
        form.addRow("Label", self.f_label)
        self.f_type = QComboBox()
        for t, label in TYPES:
            self.f_type.addItem(label, t)
        self.f_type.currentIndexChanged.connect(self._type_changed)
        form.addRow("Type", self.f_type)
        self.f_desc = QPlainTextEdit()
        self.f_desc.setFixedHeight(64)
        self.f_desc.setPlaceholderText("Shown under it in the Mods tab (optional)")
        self.f_desc.textChanged.connect(self._changed)
        form.addRow("Description", self.f_desc)

        self.f_limits = {}
        for k, label, tip in (("min", "Lowest", "The smallest value players can pick"),
                              ("max", "Highest", "The largest value players can pick"),
                              ("step", "Step", "How much the slider moves at a time")):
            w = QWidget()
            h = QHBoxLayout(w)
            h.setContentsMargins(0, 0, 0, 0)
            on = QCheckBox()
            on.setToolTip(tip)
            sp = _num_spin(4)
            sp.setEnabled(False)
            on.toggled.connect(sp.setEnabled)
            on.toggled.connect(self._changed)
            sp.valueChanged.connect(self._changed)
            h.addWidget(on)
            h.addWidget(sp, 1)
            form.addRow(label, w)
            self.f_limits[k] = (w, on, sp)

        self.opt_box = QWidget()
        ol = QVBoxLayout(self.opt_box)
        ol.setContentsMargins(0, 0, 0, 0)
        self.f_opts = QTableWidget(0, 2)
        self.f_opts.setHorizontalHeaderLabels(["Value (in the mod.json)", "Label (players see)"])
        self.f_opts.horizontalHeader().setSectionResizeMode(QHeaderView.Stretch)
        self.f_opts.verticalHeader().setVisible(False)
        self.f_opts.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.f_opts.setMinimumHeight(110)
        self.f_opts.itemChanged.connect(self._changed)
        ol.addWidget(self.f_opts)
        row = QHBoxLayout()
        b = QPushButton("Add option")
        b.clicked.connect(self._add_option)
        row.addWidget(b)
        b = QPushButton("Remove option")
        b.clicked.connect(self._remove_option)
        row.addWidget(b)
        row.addStretch(1)
        ol.addLayout(row)
        form.addRow("Options", self.opt_box)

        self.f_default = QStackedWidget()
        self.d_bool = QCheckBox("On")
        self.d_int = QSpinBox()
        self.d_float = _num_spin(4)
        self.d_choice = QComboBox()
        for w in (self.d_bool, self.d_int, self.d_float, self.d_choice):
            self.f_default.addWidget(w)
        self.d_bool.toggled.connect(self._changed)
        self.d_int.valueChanged.connect(self._changed)
        self.d_float.valueChanged.connect(self._changed)
        self.d_choice.currentIndexChanged.connect(self._changed)
        self.f_default.setSizePolicy(QSizePolicy.Preferred, QSizePolicy.Maximum)
        form.addRow("Default", self.f_default)
        self.f_uses = QLabel()
        self.f_uses.setWordWrap(True)
        self.f_uses.setTextInteractionFlags(Qt.TextSelectableByMouse)
        form.addRow("Used", self.f_uses)
        self.form = form
        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        holder = QWidget()
        hl = QVBoxLayout(holder)
        hl.setContentsMargins(0, 0, 0, 0)
        hl.addWidget(self.form_box)
        hl.addStretch(1)
        scroll.setWidget(holder)
        split.addWidget(scroll)

        # ---- this computer's choices
        right = QGroupBox("Your choices")
        rl = QVBoxLayout(right)
        note = QLabel("What this computer plays with (the mod folder's settings.json, which the game's Mods tab "
                      "also changes). Saved at once; the game rebuilds the mods when it starts, or use Build mods.")
        note.setWordWrap(True)
        rl.addWidget(note)
        self.choices = QWidget()
        self.choices_form = QFormLayout(self.choices)
        rl.addWidget(self.choices)
        rl.addStretch(1)
        row = QHBoxLayout()
        self.b_reset = QPushButton("Reset to defaults")
        self.b_reset.clicked.connect(self._reset_choices)
        row.addWidget(self.b_reset)
        self.saved_note = QLabel()
        row.addWidget(self.saved_note, 1)
        rl.addLayout(row)
        split.addWidget(right)
        split.setSizes([220, 480, 300])
        self.setEnabled(False)

    # ---- loading
    def set_mod(self, mod, all_mods=()):
        self._save_timer.stop()
        self.mod = mod
        ok = mod is not None and not mod.error
        self.setEnabled(ok)
        raw = mod.doc.get("settings") if ok else None
        self.decls = copy.deepcopy(raw) if isinstance(raw, list) else []
        self.stored = ms.load_stored(mod.folder) if ok else {}
        self.renames = []
        self._fill_list(0)
        self._set_dirty(False)

    def _fill_list(self, select):
        self._loading = True
        self.list.clear()
        for d in self.decls:
            usable = isinstance(d, dict) and isinstance(d.get("id"), str) and d.get("type") in ms.TYPES
            text = (d.get("label") or d.get("id") or "(no id)") if isinstance(d, dict) else "(not a setting)"
            it = QListWidgetItem(text if usable else f"{text}  (can't be used)")
            self.list.addItem(it)
        self._loading = False
        if self.decls:
            self.list.setCurrentRow(min(max(select, 0), len(self.decls) - 1))
        self._picked(self.list.currentRow())
        self._fill_choices()
        self._check()

    def _cur(self):
        i = self.list.currentRow()
        return self.decls[i] if 0 <= i < len(self.decls) and isinstance(self.decls[i], dict) else None

    def _picked(self, _row):
        if self._loading:
            return
        d = self._cur()
        self.form_box.setEnabled(d is not None)
        self._loading = True
        if d is None:
            self.f_id.clear()
            self.f_label.clear()
            self.f_desc.clear()
            self.f_uses.clear()
            self._loading = False
            return
        if d.get("type") not in ms.TYPES:
            d["type"] = "bool"
        t = d["type"]
        self.f_id.setText(str(d.get("id", "")))
        self.f_label.setText(str(d.get("label", "")))
        self.f_type.setCurrentIndex([x for x, _ in TYPES].index(t))
        self.f_desc.setPlainText(str(d.get("description", "")))
        num = t in ("int", "float")
        for k, (w, on, sp) in self.f_limits.items():
            self.form.setRowVisible(w, num)
            v = d.get(k)
            has = num and isinstance(v, (int, float)) and not isinstance(v, bool)
            sp.setDecimals(0 if t == "int" else 4)
            on.setChecked(has)
            sp.setValue(v if has else (1 if k == "step" else 0))
        self.form.setRowVisible(self.opt_box, t == "choice")
        self.f_opts.setRowCount(0)
        for o in d.get("options", []) if t == "choice" and isinstance(d.get("options"), list) else []:
            val, label = (o.get("value"), o.get("label", "")) if isinstance(o, dict) else (o, "")
            self._option_row(val, label)
        self.f_default.setCurrentIndex([x for x, _ in TYPES].index(t))
        self._apply_ranges(d)
        default = ms.default_of(d)
        if t == "bool":
            self.d_bool.setChecked(bool(default))
        elif t == "int":
            self.d_int.setValue(int(default))
        elif t == "float":
            self.d_float.setValue(float(default))
        else:
            self.d_choice.setCurrentIndex(max(self.d_choice.findData(default), 0) if default is not None else -1)
        self._loading = False
        self._show_uses(d)

    def _option_row(self, value, label):
        r = self.f_opts.rowCount()
        self.f_opts.insertRow(r)
        it = QTableWidgetItem(ms.text_of(value) if value is not None else "")
        it.setData(Qt.UserRole, value)   # kept as it was (a number stays a number) while its text doesn't change
        self.f_opts.setItem(r, 0, it)
        self.f_opts.setItem(r, 1, QTableWidgetItem(str(label or "")))

    def _options(self):
        out = []
        for r in range(self.f_opts.rowCount()):
            vi, li = self.f_opts.item(r, 0), self.f_opts.item(r, 1)
            text = vi.text().strip() if vi else ""
            if not text:
                continue
            orig = vi.data(Qt.UserRole)
            value = orig if orig is not None and ms.text_of(orig) == text else text
            label = li.text().strip() if li else ""
            out.append({"value": value, "label": label} if label else {"value": value})
        return out

    def _apply_ranges(self, d):
        """The default's widget follows the lowest/highest and the options."""
        t = d["type"]
        lo, hi = d.get("min"), d.get("max")
        if t == "int":
            self.d_int.blockSignals(True)
            self.d_int.setRange(int(lo) if isinstance(lo, (int, float)) else -BIG, int(hi) if isinstance(hi, (int, float)) else BIG)
            self.d_int.setSingleStep(max(int(d.get("step") or 1), 1))
            self.d_int.blockSignals(False)
        elif t == "float":
            self.d_float.blockSignals(True)
            self.d_float.setRange(lo if isinstance(lo, (int, float)) else -BIG, hi if isinstance(hi, (int, float)) else BIG)
            self.d_float.setSingleStep(d.get("step") or 0.1)
            self.d_float.blockSignals(False)
        elif t == "choice":
            keep = self.d_choice.currentData()
            self.d_choice.blockSignals(True)
            self.d_choice.clear()
            for o in d.get("options", []):
                v = o.get("value") if isinstance(o, dict) else o
                label = o.get("label") if isinstance(o, dict) else None
                self.d_choice.addItem(f"{label} ({ms.text_of(v)})" if label else ms.text_of(v), v)
            i = self.d_choice.findData(keep if keep is not None else d.get("default"))
            self.d_choice.setCurrentIndex(i if i >= 0 else (0 if self.d_choice.count() else -1))
            self.d_choice.blockSignals(False)

    def _show_uses(self, d):
        refs = references(self._doc_now())
        n = refs.count(d.get("id"))
        sid = d.get("id", "")
        self.f_uses.setText((f"{n} place{'s' if n != 1 else ''} in this mod" if n else "Not used in this mod yet")
                            + f".\nIts value: {{\"$setting\": \"{sid}\"}}\nIn text: ${{{sid}}}\n"
                              f"Only when on: \"$if\": \"{sid}\"")

    # ---- editing
    def _store_form(self, d):
        t = self.f_type.currentData()
        d["type"] = t
        label = self.f_label.text().strip()
        if label:
            d["label"] = label
        else:
            d.pop("label", None)
        desc = self.f_desc.toPlainText().strip()
        if desc:
            d["description"] = desc
        else:
            d.pop("description", None)
        for k, (_w, on, sp) in self.f_limits.items():
            if t in ("int", "float") and on.isChecked():
                d[k] = int(round(sp.value())) if t == "int" else sp.value()
            else:
                d.pop(k, None)
        if t == "choice":
            d["options"] = self._options()
        else:
            d.pop("options", None)
        self._apply_ranges(d)
        if t == "bool":
            d["default"] = self.d_bool.isChecked()
        elif t == "int":
            d["default"] = self.d_int.value()
        elif t == "float":
            d["default"] = self.d_float.value()
        else:
            v = self.d_choice.currentData()
            if self.d_choice.currentIndex() >= 0:
                d["default"] = v
            else:
                d.pop("default", None)

    def _changed(self, *_):
        if self._loading:
            return
        d = self._cur()
        if d is None:
            return
        self._loading = True
        self._store_form(d)
        self._loading = False
        it = self.list.currentItem()
        if it is not None:
            it.setText(d.get("label") or d.get("id"))
        self._fill_choices()
        self._check()
        self._set_dirty(True)

    def _type_changed(self, _i):
        if self._loading:
            return
        d = self._cur()
        if d is None:
            return
        t = self.f_type.currentData()
        if t == d.get("type"):
            return
        old = d.get("default")
        d["type"] = t
        d.pop("default", None)
        for k in LIMITS:
            if t not in ("int", "float"):
                d.pop(k, None)
        if t != "choice":
            d.pop("options", None)
        elif not d.get("options"):
            d["options"] = [{"value": "a", "label": "A"}, {"value": "b", "label": "B"}]
        if t in ("int", "float") and isinstance(old, (int, float)) and not isinstance(old, bool):
            d["default"] = int(old) if t == "int" else float(old)
        self._picked(self.list.currentRow())
        self._changed()

    def _id_done(self):
        d = self._cur()
        if d is None or self._loading:
            return
        old, new = d.get("id"), self.f_id.text().strip()
        if new == old:
            return
        others = {x.get("id") for x in self.decls if isinstance(x, dict) and x is not d}
        why = ("letters, digits, _ . and - only" if not ID_RE.match(new) else
               "another setting has it" if new in others else "")
        if why:
            QMessageBox.warning(self, "Setting ID", f"\"{new}\" can't be its ID: {why}.")
            self.f_id.setText(old or "")
            return
        d["id"] = new
        if isinstance(old, str) and old:
            self.renames.append((old, new))
            if old in self.stored:
                self.stored[new] = self.stored.pop(old)
                self._save_stored()
        self._changed()
        self._show_uses(d)

    def _new_id(self):
        ids = {d.get("id") for d in self.decls if isinstance(d, dict)}
        n = 1
        while f"setting{n}" in ids:
            n += 1
        return f"setting{n}"

    def _add(self):
        sid = self._new_id()
        self.decls.append({"id": sid, "label": "New setting", "type": "bool", "default": False})
        self._fill_list(len(self.decls) - 1)
        self._set_dirty(True)
        self.f_id.setFocus()
        self.f_id.selectAll()

    def _remove(self):
        i = self.list.currentRow()
        if not 0 <= i < len(self.decls):
            return
        d = self.decls[i]
        sid = d.get("id") if isinstance(d, dict) else None
        n = references(self._doc_now()).count(sid) if sid else 0
        if n and QMessageBox.question(self, "Remove setting",
                                      f"\"{sid}\" is used in {n} place{'s' if n != 1 else ''} in this mod. Remove it "
                                      "anyway? Those uses stay and are listed as problems until you change them."
                                      ) != QMessageBox.Yes:
            return
        del self.decls[i]
        self._fill_list(i)
        self._set_dirty(True)

    def _move(self, by):
        i = self.list.currentRow()
        j = i + by
        if not (0 <= i < len(self.decls) and 0 <= j < len(self.decls)):
            return
        self.decls[i], self.decls[j] = self.decls[j], self.decls[i]
        self._fill_list(j)
        self._set_dirty(True)

    def _add_option(self):
        d = self._cur()
        if d is None:
            return
        have = {ms.text_of(o.get("value") if isinstance(o, dict) else o) for o in d.get("options", [])}
        n = 1
        while f"option{n}" in have:
            n += 1
        self._loading = True
        self._option_row(f"option{n}", f"Option {n}")
        self._loading = False
        self._changed()
        self.f_opts.setCurrentCell(self.f_opts.rowCount() - 1, 0)
        self.f_opts.editItem(self.f_opts.item(self.f_opts.rowCount() - 1, 0))

    def _remove_option(self):
        r = self.f_opts.currentRow()
        if r >= 0:
            self.f_opts.removeRow(r)
            self._changed()

    # ---- the player's choices
    def _decl_doc(self):
        return {"settings": self.decls}

    def _fill_choices(self):
        while self.choices_form.rowCount():
            self.choices_form.removeRow(0)
        usable = ms.declared(self._decl_doc())
        vals = ms.values(self._decl_doc(), self.stored)
        self.b_reset.setEnabled(bool(usable))
        if not usable:
            self.choices_form.addRow(QLabel("This mod has no settings."))
            return
        for s in usable:
            sid, t, v = s["id"], s["type"], vals[s["id"]]
            if t == "bool":
                w = QCheckBox()
                w.setChecked(bool(v))
                w.toggled.connect(lambda on, sid=sid: self._choose(sid, on))
            elif t == "choice":
                w = QComboBox()
                for o in s.get("options", []):
                    ov = o.get("value") if isinstance(o, dict) else o
                    w.addItem((o.get("label") if isinstance(o, dict) else None) or ms.text_of(ov), ov)
                w.setCurrentIndex(max(w.findData(v), 0))
                w.currentIndexChanged.connect(lambda _i, w=w, sid=sid: self._choose(sid, w.currentData()))
            else:
                lo, hi, step = s.get("min"), s.get("max"), s.get("step")
                if t == "int":
                    w = QSpinBox()
                    w.setRange(int(lo) if isinstance(lo, (int, float)) else -BIG, int(hi) if isinstance(hi, (int, float)) else BIG)
                    w.setSingleStep(max(int(step or 1), 1))
                else:
                    w = _num_spin(4)
                    w.setRange(lo if isinstance(lo, (int, float)) else -BIG, hi if isinstance(hi, (int, float)) else BIG)
                    w.setSingleStep(step or 0.1)
                w.setValue(v)
                w.valueChanged.connect(lambda x, sid=sid: self._choose(sid, x))
            tip = s.get("description", "")
            default = ms.default_of(s)
            w.setToolTip((tip + "\n" if tip else "") + f"Default: {ms.text_of(default)}")
            label = QLabel(s.get("label") or sid)
            label.setToolTip(w.toolTip())
            self.choices_form.addRow(label, w)

    def _choose(self, sid, value):
        self.stored[sid] = value
        self._save_timer.start()

    def _save_stored(self):
        if self.mod is None or self.mod.error:
            return
        try:
            ms.save_stored(self.mod.folder, self.stored)
            self.saved_note.setText("Saved to settings.json")
            self.choices_changed.emit()
        except OSError as e:
            self.saved_note.setText(f"Couldn't save settings.json: {e}")
        QTimer.singleShot(3000, lambda: self.saved_note.setText(""))

    def _reset_choices(self):
        self._save_timer.stop()
        ids = {s["id"] for s in ms.declared(self._decl_doc())}
        self.stored = {k: v for k, v in self.stored.items() if k not in ids}
        self._save_stored()
        self._fill_choices()

    # ---- checking and saving
    def _doc_now(self):
        """The mod.json as it will be saved (renames applied)."""
        doc = dict(self.mod.doc) if self.mod else {}
        for old, new in self.renames:
            doc = {k: (v if k == "settings" else renamed(v, old, new)) for k, v in doc.items()}
        doc["settings"] = self.decls
        return doc

    def _check(self):
        if self.mod is None or self.mod.error:
            self.problems.setText("")
            return
        out, seen = [], set()
        for i, d in enumerate(self.decls):
            if not isinstance(d, dict) or not isinstance(d.get("id"), str) or d.get("type") not in ms.TYPES:
                out.append(f"setting {i + 1} has no usable id or type, so the game ignores it")
                continue
            if d["id"] in seen:
                out.append(f"two settings are called \"{d['id']}\"")
            seen.add(d["id"])
            if d["type"] == "choice" and not ms.option_values(d):
                out.append(f"\"{d['id']}\" is a choice with no options")
            lo, hi = d.get("min"), d.get("max")
            if isinstance(lo, (int, float)) and isinstance(hi, (int, float)) and lo > hi:
                out.append(f"\"{d['id']}\": its lowest is above its highest")
        errors = []
        doc = self._doc_now()
        vals = ms.values(doc, self.stored)
        for k, v in doc.items():
            if k != "settings":
                ms._resolve(v, vals, errors)
        out += list(dict.fromkeys(errors))
        self.problems.setText(("<b>Problems:</b> " + "; ".join(out)) if out else "")

    def _set_dirty(self, on):
        self._dirty = on
        self.dirty.emit(on)

    def is_dirty(self):
        return self._dirty

    def save(self):
        """Called after the other editors have put their sections back (renames reach them too)."""
        if self.mod is None or not self._dirty:
            return True
        for old, new in self.renames:
            for k in list(self.mod.doc):
                if k != "settings":
                    self.mod.doc[k] = renamed(self.mod.doc[k], old, new)
        self.renames = []
        if self.decls:
            self.mod.doc["settings"] = copy.deepcopy(self.decls)
        else:
            self.mod.doc.pop("settings", None)
        self.mod.save()
        self._set_dirty(False)
        return True
