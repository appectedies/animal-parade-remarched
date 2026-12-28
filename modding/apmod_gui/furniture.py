"""Furniture editor: the localized prop/prp.dat (name, description, size, kind, model and style) as the
mod leaves it, and the mod's own furniture models (a game model with new textures). Saving writes the
mod's "furniture" entries (only what differs from the disc, or from the piece a new one copies with
"copy_from") and its "furniture_models"."""

import copy
import re
from pathlib import Path

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QBrush, QColor
from PySide6.QtWidgets import (QAbstractItemView, QCheckBox, QComboBox, QDialog, QDialogButtonBox,
                               QFileDialog, QFormLayout, QGroupBox, QHBoxLayout, QHeaderView, QLabel,
                               QLineEdit, QMessageBox, QPlainTextEdit, QPushButton, QScrollArea, QSpinBox,
                               QSplitter, QTableWidget, QTableWidgetItem, QVBoxLayout, QWidget)

from apmod import patch, prp_dat
from .model_textures import GAME_ART, TexturePanel, load_model
from .widgets import FurniturePicker

NAME_MAX = prp_dat.NAME_LEN // 2 - 1      # 31 characters
DESC_MAX = prp_dat.DESC_LEN // 2 - 1      # 127
FIELDS = ["name", "description"] + list(prp_dat.FIELDS) + ["model", "variant"]
EDITED = QColor(220, 170, 40, 80)
NEW = QColor(80, 170, 90, 70)
KIND_NAMES = {-1: "none (seats, tables, stoves, makers)", 7: "phone", 8: "calendar", 9: "bookshelf",
              14: "picture frame", 29: "kitchen utensil", 30: "dyeing pot", 31: "cabinet / dresser",
              32: "TV", 36: "bed", 43: "shelf / fridge / box"}
PLACEMENTS = {-1: "-1 (not listed)", 0: "0 (storage)", 1: "1 (kitchen)", 2: "2 (chairs)", 3: "3 (electronics)", 4: "4 (other)"}
MODEL_NAME = re.compile(r"^[A-Za-z0-9_]{1,40}$")


def is_free(base_entry):
    """The spare slots carry the placeholder name 予備 ("spare")."""
    return not base_entry["name"] or base_entry["name"].startswith("予備")


def short_name(name):
    """"Cabinet(S): Normal" -> ("Cabinet(S)", "Normal")."""
    a, _, b = name.partition(": ")
    return a, b


# ---- logic (no Qt)

class State:
    """The furniture table as the mod leaves it, which pieces copy which, and the mod's models."""

    def __init__(self, base_doc, mod_furniture, mod_models, mod_name="mod"):
        self.base = base_doc
        self.doc = copy.deepcopy(base_doc)
        patch.apply_furniture(self.doc, mod_furniture or {}, mod_name)
        self.copy_from = {int(k): int(v["copy_from"]) for k, v in (mod_furniture or {}).items()
                          if isinstance(v, dict) and "copy_from" in v}
        self.models = copy.deepcopy(mod_models or {})

    def reference(self, i):
        src = self.copy_from.get(i)
        ref = copy.deepcopy(self.base["furniture"][src if src is not None else i])
        ref["index"] = i
        return ref

    def make_copy(self, i, src):
        e = copy.deepcopy(self.base["furniture"][src])
        e["index"] = i
        self.doc["furniture"][i] = e
        self.copy_from[i] = src

    def undo(self, i):
        self.doc["furniture"][i] = copy.deepcopy(self.base["furniture"][i])
        self.copy_from.pop(i, None)

    def changed(self, i):
        ref, e = self.reference(i), self.doc["furniture"][i]
        fields = {f for f in FIELDS if e.get(f) != ref.get(f)}
        if i in self.copy_from:
            fields.add("copy_from")
        return fields

    def users(self, model_name):
        return [e["index"] for e in self.doc["furniture"] if e.get("model") == model_name]

    def patch(self):
        out = {}
        for e in self.doc["furniture"]:
            i = e["index"]
            ch = self.changed(i)
            if not ch:
                continue
            entry = {}
            if i in self.copy_from:
                entry["copy_from"] = self.copy_from[i]
            entry.update({f: e[f] for f in FIELDS if f in ch})
            out[str(i)] = entry
        return out


# ---- a furniture model: a game model with some textures replaced

class ModelDialog(QDialog):
    """Make or change one of the mod's furniture models. PNGs are kept in the mod's folder."""

    def __init__(self, editor, name="", spec=None, parent=None):
        super().__init__(parent or editor)
        self.ed, self.folder = editor, Path(editor.mod.folder)
        self.spec = copy.deepcopy(spec or {"copy_from": "PRP000"})
        self.setWindowTitle("Furniture model")
        self.resize(720, 560)
        lay = QVBoxLayout(self)
        form = QFormLayout()
        self.name = QLineEdit(name)
        self.name.setPlaceholderText("e.g. blue_cabinet")
        self.name.setToolTip("The name furniture uses to pick this model (letters, digits and _)")
        form.addRow("Name", self.name)
        self.source = QComboBox()
        for k, path in enumerate(editor.model_files):
            self.source.addItem(editor.game_model_label(k), path.stem)
        src = str(self.spec.get("copy_from", "PRP000"))
        if src.isdigit():   # a furniture number: its model
            k = editor.base["furniture"][int(src)]["model"]
            src = editor.model_files[k].stem if 0 <= k < len(editor.model_files) else "PRP000"
        self.source.setCurrentIndex(max(0, self.source.findData(src.upper())))
        self.source.currentIndexChanged.connect(lambda: self._source_changed(keep=False))
        form.addRow("Starts from", self.source)
        lay.addLayout(form)
        self.panel = TexturePanel(first_column="Texture (style)")
        lay.addWidget(self.panel, 1)

        glb = QHBoxLayout()
        self.glb = QLineEdit(self.spec.get("model", ""))
        self.glb.setPlaceholderText("(optional) a .glb in the mod's folder to replace the shape")
        b = QPushButton("Choose…")
        b.clicked.connect(self._pick_glb)
        glb.addWidget(QLabel("Shape"))
        glb.addWidget(self.glb, 1)
        glb.addWidget(b)
        lay.addLayout(glb)

        note = QLabel("A model's textures are its styles: furniture with style 0 shows texture 0, and so on. "
                      + GAME_ART)
        note.setWordWrap(True)
        lay.addWidget(note)
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(self._ok)
        bb.rejected.connect(self.reject)
        lay.addWidget(bb)
        self._source_changed(keep=True)

    def source_stem(self):
        return self.source.currentData()

    def _source_changed(self, keep):
        path = self.ed.files / "cg/3d/prp" / f"{self.source_stem()}.pBin"
        try:
            images, names = load_model(path)
        except (OSError, ValueError) as e:
            images, names = [], []
            QMessageBox.warning(self, "Can't read the model", f"{path.name}: {e}")
        k = self.ed.model_files.index(path) if path in self.ed.model_files else -1
        # another model's textures have other names, so a new source starts from its own
        textures = self.spec.get("textures", {}) if keep else {}
        self.panel.set_model(images, names, textures, self.folder, self.ed.styles_of(k))

    def _pick_glb(self):
        path, _ = QFileDialog.getOpenFileName(self, "Shape", str(self.folder), "glTF binary (*.glb)")
        if path:
            try:
                self.glb.setText(Path(path).resolve().relative_to(self.folder.resolve()).as_posix())
            except ValueError:
                QMessageBox.information(self, "Outside the mod", "Put the .glb in the mod's folder first.")

    def _ok(self):
        if not MODEL_NAME.match(self.name.text()):
            QMessageBox.warning(self, "Name", "Give the model a name of letters, digits and _ (e.g. blue_cabinet).")
            return
        self.accept()

    def result_spec(self):
        spec = {"copy_from": self.source_stem()}
        if self.glb.text().strip():
            spec["model"] = self.glb.text().strip()
        textures = self.panel.value()
        if textures:
            spec["textures"] = textures
        for k, v in self.spec.items():   # fields this dialog doesn't know about
            if k not in ("copy_from", "model", "textures"):
                spec[k] = v
        return self.name.text(), spec


# ---- the editor

class FurnitureEditor(QWidget):
    dirty = Signal(bool)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.files = data.files
        self.base = copy.deepcopy(data.furniture_doc())
        self.model_files = data.furniture_model_files()
        self.state = State(self.base, {}, {})
        self._dirty = self._loading = False
        self.error = ""

        top = QHBoxLayout()
        self.filter = QLineEdit()
        self.filter.setPlaceholderText("Filter by name, description or number")
        self.filter.textChanged.connect(self._apply_filter)
        self.kind_filter = QComboBox()
        self.kind_filter.addItem("All kinds", None)
        for k in sorted({e["kind"] for e in self.base["furniture"] if not is_free(e)}):
            self.kind_filter.addItem(self.kind_label(k), k)
        self.kind_filter.addItem("Spare slots (for new furniture)", "free")
        self.kind_filter.currentIndexChanged.connect(self._apply_filter)
        self.only_changed = QCheckBox("Only this mod's")
        self.only_changed.toggled.connect(self._apply_filter)
        top.addWidget(self.filter, 1)
        top.addWidget(self.kind_filter)
        top.addWidget(self.only_changed)

        self.table = QTableWidget(0, 5)
        self.table.setHorizontalHeaderLabels(["No.", "Name", "Size", "Kind", "Model / style"])
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SingleSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.verticalHeader().setVisible(False)
        h = self.table.horizontalHeader()
        h.setSectionResizeMode(1, QHeaderView.Stretch)
        for c in (0, 2, 3, 4):
            h.setSectionResizeMode(c, QHeaderView.ResizeToContents)
        self.table.itemSelectionChanged.connect(self._row_picked)

        # details
        left = QWidget()
        form = QFormLayout(left)
        form.setContentsMargins(0, 0, 0, 0)
        self.d_head = QLabel()
        self.d_head.setWordWrap(True)
        self.d_name = QLineEdit()
        self.d_name.setMaxLength(NAME_MAX)
        self.d_desc = QPlainTextEdit()
        self.d_desc.setFixedHeight(64)
        self.d_desc_count = QLabel()
        size = QHBoxLayout()
        self.d_width, self.d_depth = QSpinBox(), QSpinBox()
        for sp, f in ((self.d_width, "width"), (self.d_depth, "depth")):
            sp.setRange(1, 8)
            sp.valueChanged.connect(lambda v, f=f: self._edit(f, v))
        size.addWidget(self.d_width)
        size.addWidget(QLabel("x"))
        size.addWidget(self.d_depth)
        size.addWidget(QLabel("squares of the room's grid"))
        size.addStretch(1)
        self.d_kind = QComboBox()
        for k in sorted({e["kind"] for e in self.base["furniture"]}):
            self.d_kind.addItem(self.kind_label(k), k)
        self.d_kind.setToolTip("What it does when you use it")
        self.d_kind.currentIndexChanged.connect(lambda: self._edit("kind", self.d_kind.currentData()))
        self.d_subkind = QSpinBox()
        self.d_subkind.setRange(-1, 255)
        self.d_subkind.setToolTip("Which of its kind: the utensil, the TV's grade, the picture")
        self.d_subkind.valueChanged.connect(lambda v: self._edit("subkind", v))
        self.d_capacity = QSpinBox()
        self.d_capacity.setRange(0, 255)
        self.d_capacity.setToolTip("How much it holds (shelves and fridges 5/10/15, the toolbox 30)")
        self.d_capacity.valueChanged.connect(lambda v: self._edit("capacity", v))
        self.d_model = QComboBox()
        self.d_model.setToolTip("The model it shows: one of the game's, or one of this mod's")
        self.d_model.currentIndexChanged.connect(self._model_picked)
        self.d_variant = QComboBox()
        self.d_variant.setToolTip("The style within the model (its texture number)")
        self.d_variant.currentIndexChanged.connect(
            lambda: self.d_variant.currentData() is not None and self._edit("variant", self.d_variant.currentData()))
        form.addRow(self.d_head)
        form.addRow("Name", self.d_name)
        dbox = QWidget()
        dv = QVBoxLayout(dbox)
        dv.setContentsMargins(0, 0, 0, 0)
        dv.setSpacing(2)
        dv.addWidget(self.d_desc)
        dv.addWidget(self.d_desc_count)
        form.addRow("Description", dbox)
        form.addRow("Size", size)
        form.addRow("Kind", self.d_kind)
        form.addRow("Which", self.d_subkind)
        form.addRow("Holds", self.d_capacity)
        form.addRow("Model", self.d_model)
        form.addRow("Style", self.d_variant)
        self.adv_toggle = QCheckBox("Show advanced fields")
        adv = QWidget()
        af = QFormLayout(adv)
        af.setContentsMargins(0, 0, 0, 0)
        self.d_adv = {}
        for f, lo, hi, tip in [("placement", -1, 255, "The tab it is on when rearranging the house: 0 storage, 1 kitchen, "
                                                     "2 chairs, 3 electronics, 4 other; -1 on none"),
                               ("flags", 0, 0xFFFF, "Bit field: 0x40 on most, 0x50 wall pieces, 0x60 utensils, "
                                                    "0x4F beds (not decoded)"),
                               ("unk5", -1, 255, "-1, 0 or 3 (not decoded)"), ("unk8", -1, 255, "0 (not decoded)")]:
            sp = QSpinBox()
            sp.setRange(lo, hi)
            sp.setToolTip(tip)
            if f == "flags":
                sp.setDisplayIntegerBase(16)
                sp.setPrefix("0x")
            sp.valueChanged.connect(lambda v, f=f: self._edit(f, v))
            af.addRow(f, sp)
            self.d_adv[f] = sp
        adv.setVisible(False)
        self.adv_toggle.toggled.connect(adv.setVisible)
        form.addRow("", self.adv_toggle)
        form.addRow(adv)
        row = QHBoxLayout()
        self.b_copy = QPushButton("Make a copy of another piece…")
        self.b_copy.setToolTip("Turn this slot into a copy of another piece (all its fields, model and style)")
        self.b_copy.clicked.connect(self._copy)
        self.b_undo = QPushButton("Undo changes to this piece")
        self.b_undo.clicked.connect(self._undo)
        row.addWidget(self.b_copy)
        row.addWidget(self.b_undo)
        row.addStretch(1)
        form.addRow(row)
        self.d_name.textEdited.connect(lambda t: self._edit("name", t))
        self.d_desc.textChanged.connect(self._desc_changed)
        self.d_width.setToolTip("Width on the room's grid")
        self.d_depth.setToolTip("Depth on the room's grid")

        # the mod's models
        mbox = QGroupBox("This mod's furniture models")
        ml = QVBoxLayout(mbox)
        self.models = QTableWidget(0, 3)
        self.models.setHorizontalHeaderLabels(["Name", "Starts from", "Used by"])
        self.models.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.models.setSelectionMode(QAbstractItemView.SingleSelection)
        self.models.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.models.verticalHeader().setVisible(False)
        mh = self.models.horizontalHeader()
        mh.setSectionResizeMode(0, QHeaderView.ResizeToContents)
        mh.setSectionResizeMode(1, QHeaderView.ResizeToContents)
        mh.setSectionResizeMode(2, QHeaderView.Stretch)
        self.models.doubleClicked.connect(lambda: self._edit_model())
        ml.addWidget(self.models)
        mrow = QHBoxLayout()
        b_new = QPushButton("New model…")
        b_new.setToolTip("Start from the selected piece's model and give it new textures")
        b_new.clicked.connect(self._new_model)
        b_edit = QPushButton("Change…")
        b_edit.clicked.connect(lambda: self._edit_model())
        b_del = QPushButton("Remove")
        b_del.clicked.connect(self._remove_model)
        for b in (b_new, b_edit, b_del):
            mrow.addWidget(b)
        mrow.addStretch(1)
        ml.addLayout(mrow)
        hint = QLabel("To sell a piece, add it to shop 013 (Carpenter: furniture) in the Shops tab; "
                      "the phone order (056) can follow it.")
        hint.setWordWrap(True)
        ml.addWidget(hint)

        det = QWidget()
        dl = QHBoxLayout(det)
        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        holder = QWidget()
        hl = QVBoxLayout(holder)
        hl.setContentsMargins(0, 0, 0, 0)
        hl.addWidget(left)
        hl.addStretch(1)
        scroll.setWidget(holder)
        scroll.setFrameShape(QScrollArea.NoFrame)
        dl.addWidget(scroll, 3)
        dl.addWidget(mbox, 2)
        self.details = left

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

    # ---- labels
    def kind_label(self, k):
        if k in KIND_NAMES:
            return f"{k}  {KIND_NAMES[k]}"
        ex = sorted({short_name(e["name"])[0] for e in self.base["furniture"] if e["kind"] == k and not is_free(e)})
        return f"{k}" + (f"  ({', '.join(ex[:2])}…)" if ex else "")

    def game_model_label(self, k):
        users = sorted({short_name(e["name"])[0] for e in self.base["furniture"]
                        if e["model"] == k and not is_free(e)})
        stem = self.model_files[k].stem if 0 <= k < len(self.model_files) else f"model {k}"
        return f"{stem}  " + (", ".join(users[:3]) if users else "(not used)")

    def styles_of(self, k):
        """{variant: style name} for game model k, from the furniture that uses it."""
        out = {}
        for e in self.base["furniture"]:
            if e["model"] == k and not is_free(e):
                out.setdefault(e["variant"], short_name(e["name"])[1] or short_name(e["name"])[0])
        return out

    def model_text(self, e):
        m = e.get("model")
        if isinstance(m, str):
            return f"{m} (mod) / {e['variant']}"
        stem = self.model_files[m].stem if 0 <= m < len(self.model_files) else str(m)
        style = self.styles_of(m).get(e["variant"], "")
        return f"{stem} / {e['variant']}" + (f" {style}" if style else "")

    # ---- loading
    def set_mod(self, mod, all_mods=()):
        self.mod = mod
        self.setEnabled(mod is not None and not mod.error)
        self.error = ""
        doc = mod.doc if mod else {}
        try:
            self.state = State(self.base, doc.get("furniture") or {}, doc.get("furniture_models") or {},
                               mod.name if mod else "mod")
        except (patch.PatchError, ValueError, TypeError) as e:
            self.state, self.error = State(self.base, {}, {}), str(e)
        others = [m.name for m in all_mods if m is not mod and m.enabled and m.doc.get("furniture")]
        note = ("Also changing furniture: " + ", ".join(others) + " (the higher priority wins).") if others else ""
        if self.error:
            note = f"This mod's furniture doesn't apply: {self.error}"
        self.note.setText(note)
        self._fill()
        self._set_dirty(False)

    def _fill(self):
        self._loading = True
        n = len(self.state.doc["furniture"])
        self.table.setRowCount(n)
        for i in range(n):
            self._fill_row(i)
        self._loading = False
        self._fill_models()
        self._apply_filter()
        self._row_picked()

    def _fill_row(self, i):
        e = self.state.doc["furniture"][i]
        ch = self.state.changed(i)
        free = is_free(self.base["furniture"][i]) and not ch
        new = i in self.state.copy_from or (is_free(self.base["furniture"][i]) and ch)
        cells = [str(i), "(spare slot)" if free else e["name"], f"{e['width']}x{e['depth']}",
                 KIND_NAMES.get(e["kind"], str(e["kind"])).split(" (")[0], self.model_text(e)]
        cols = {1: {"name", "description"}, 2: {"width", "depth"}, 3: {"kind", "subkind", "capacity"},
                4: {"model", "variant"}}
        for c, text in enumerate(cells):
            cell = QTableWidgetItem(text)
            if c == 0:
                cell.setTextAlignment(Qt.AlignRight | Qt.AlignVCenter)
            if new:
                cell.setBackground(NEW)
            elif cols.get(c, set()) & ch or (c == 1 and ch - set().union(*cols.values())):
                cell.setBackground(EDITED)
            if free:
                cell.setForeground(QBrush(QColor(140, 140, 140)))
            self.table.setItem(i, c, cell)

    def _fill_models(self):
        models = self.state.models
        self.models.setRowCount(len(models))
        for r, (name, spec) in enumerate(sorted(models.items())):
            users = self.state.users(name)
            cells = [name, str(spec.get("copy_from", "?")),
                     ", ".join(f"{i} {self.state.doc['furniture'][i]['name']}" for i in users) or "(nothing yet)"]
            for c, text in enumerate(cells):
                it = QTableWidgetItem(text)
                it.setData(Qt.UserRole, name)
                self.models.setItem(r, c, it)

    def _apply_filter(self):
        t = self.filter.text().lower()
        kind = self.kind_filter.currentData()
        only = self.only_changed.isChecked()
        for i, e in enumerate(self.state.doc["furniture"]):
            free = is_free(self.base["furniture"][i]) and not self.state.changed(i)
            if kind == "free":
                show = free
            else:
                show = not free and (kind is None or kind == e["kind"])
            if only:
                show = bool(self.state.changed(i))
            if show and t:
                show = t == str(i) or t in e["name"].lower() or t in e["description"].lower()
            self.table.setRowHidden(i, not show)

    # ---- editing
    def current(self):
        sel = self.table.selectionModel().selectedRows() if self.table.selectionModel() else []
        return sel[0].row() if sel else None

    def _fill_model_combo(self, e):
        self.d_model.clear()
        for k in range(len(self.model_files)):
            self.d_model.addItem(self.game_model_label(k), k)
        for name in sorted(self.state.models):
            self.d_model.addItem(f"{name}  (this mod's model)", name)
        m = e.get("model")
        if self.d_model.findData(m) < 0:
            self.d_model.addItem(f"{m}  (not defined in this mod)" if isinstance(m, str) else str(m), m)
        self.d_model.setCurrentIndex(self.d_model.findData(m))
        self._fill_variants(e)

    def _fill_variants(self, e):
        self.d_variant.clear()
        m = e.get("model")
        if isinstance(m, str):
            spec = self.state.models.get(m, {})
            stem = str(spec.get("copy_from", ""))
            k = next((j for j, p in enumerate(self.model_files) if p.stem == stem.upper()), None)
        else:
            k = m
        styles = self.styles_of(k) if k is not None else {}
        for v in range(max([4, e["variant"]] + list(styles)) + 1):
            self.d_variant.addItem(f"{v}" + (f"  {styles[v]}" if v in styles else ""), v)
        self.d_variant.setCurrentIndex(self.d_variant.findData(e["variant"]))

    def _row_picked(self):
        i = self.current()
        self._loading = True
        self.details.setEnabled(i is not None)
        if i is not None:
            e = self.state.doc["furniture"][i]
            src = self.state.copy_from.get(i)
            head = f"<b>Furniture {i}</b>"
            if src is not None:
                head += f" — a copy of {self.base['furniture'][src]['name']} ({src})"
            elif is_free(self.base["furniture"][i]):
                head += " — a spare slot. Use \"Make a copy of another piece\" to start new furniture from one."
            self.d_head.setText(head)
            self.d_name.setText(e["name"])
            self.d_desc.setPlainText(e["description"])
            self._desc_count(e["description"])
            self.d_width.setValue(e["width"])
            self.d_depth.setValue(e["depth"])
            k = self.d_kind.findData(e["kind"])
            if k < 0:
                self.d_kind.addItem(str(e["kind"]), e["kind"])
                k = self.d_kind.count() - 1
            self.d_kind.setCurrentIndex(k)
            self.d_subkind.setValue(e["subkind"])
            self.d_capacity.setValue(e["capacity"])
            for f, sp in self.d_adv.items():
                sp.setValue(e[f])
            self._fill_model_combo(e)
            self.b_undo.setEnabled(bool(self.state.changed(i)))
        self._loading = False

    def _desc_count(self, text):
        n = len(text)
        self.d_desc_count.setText(f"{n} / {DESC_MAX} characters" + (" — too long" if n > DESC_MAX else ""))
        self.d_desc_count.setStyleSheet("color: #c03030;" if n > DESC_MAX else "")

    def _desc_changed(self):
        text = self.d_desc.toPlainText()
        self._desc_count(text)
        self._edit("description", text)

    def _model_picked(self):
        if self._loading:
            return
        i = self.current()
        m = self.d_model.currentData()
        if i is None or m is None:
            return
        self._edit("model", m)
        self._loading = True
        self._fill_variants(self.state.doc["furniture"][i])
        self._loading = False

    def _edit(self, field, value):
        if self._loading:
            return
        i = self.current()
        if i is None:
            return
        self.state.doc["furniture"][i][field] = value
        self.state.doc["furniture"][i].pop(f"_{field}_slot", None)
        self._changed(i)

    def _copy(self):
        i = self.current()
        if i is None:
            return
        dlg = QDialog(self)
        dlg.setWindowTitle("Copy a piece of furniture")
        form = QFormLayout(dlg)
        pick = FurniturePicker(self.data)
        pick.setMinimumWidth(320)
        form.addRow("Copy", pick)
        form.addRow(QLabel(f"Furniture {i} becomes a copy (name, description, size, kind, model and style);\n"
                           "then change what you like."))
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(dlg.accept)
        bb.rejected.connect(dlg.reject)
        form.addRow(bb)
        if dlg.exec() != QDialog.Accepted or pick.item_id() is None:
            return
        if not is_free(self.base["furniture"][i]) and QMessageBox.question(
                self, "Replace a piece?", f"Furniture {i} ({self.base['furniture'][i]['name']}) is used by the "
                "game. Replace it with a copy anyway?") != QMessageBox.Yes:
            return
        self.state.make_copy(i, pick.item_id())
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
        self.data.furniture_renamed.pop(i, None)
        if self.state.doc["furniture"][i]["name"] != self.base["furniture"][i]["name"]:
            self.data.furniture_renamed[i] = self.state.doc["furniture"][i]["name"]
        self._fill_models()
        self._set_dirty(True)

    # ---- the mod's models
    def _current_model(self):
        rows = self.models.selectionModel().selectedRows() if self.models.selectionModel() else []
        return self.models.item(rows[0].row(), 0).data(Qt.UserRole) if rows else None

    def _new_model(self):
        i = self.current()
        e = self.state.doc["furniture"][i] if i is not None else None
        spec = {"copy_from": "PRP000"}
        if e is not None:
            if isinstance(e.get("model"), str) and e["model"] in self.state.models:
                spec = {"copy_from": self.state.models[e["model"]].get("copy_from", "PRP000")}
            elif isinstance(e.get("model"), int) and 0 <= e["model"] < len(self.model_files):
                spec = {"copy_from": self.model_files[e["model"]].stem}
        dlg = ModelDialog(self, "", spec)
        if dlg.exec() != QDialog.Accepted:
            return
        name, spec = dlg.result_spec()
        if name in self.state.models:
            QMessageBox.warning(self, "Name taken", f"This mod already has a model called {name}.")
            return
        self.state.models[name] = spec
        if i is not None and QMessageBox.question(
                self, "Use it?", f"Show furniture {i} ({e['name']}) with {name}?") == QMessageBox.Yes:
            self.state.doc["furniture"][i]["model"] = name
            self._changed(i)
            self._row_picked()
        self._fill_models()
        self._set_dirty(True)

    def _edit_model(self):
        name = self._current_model()
        if name is None:
            return
        dlg = ModelDialog(self, name, self.state.models[name])
        if dlg.exec() != QDialog.Accepted:
            return
        new, spec = dlg.result_spec()
        if new != name and new in self.state.models:
            QMessageBox.warning(self, "Name taken", f"This mod already has a model called {new}.")
            return
        del self.state.models[name]
        self.state.models[new] = spec
        if new != name:
            for i in self.state.users(name):
                self.state.doc["furniture"][i]["model"] = new
                self._fill_row(i)
        self._fill_models()
        self._row_picked()
        self._set_dirty(True)

    def _remove_model(self):
        name = self._current_model()
        if name is None:
            return
        users = self.state.users(name)
        if users:
            QMessageBox.information(self, "Still used", f"{name} is used by furniture "
                                    + ", ".join(map(str, users)) + ". Give them another model first.")
            return
        del self.state.models[name]
        self._fill_models()
        self._row_picked()
        self._set_dirty(True)

    # ---- saving
    def _set_dirty(self, on):
        self._dirty = on
        self.dirty.emit(on)

    def is_dirty(self):
        return self._dirty

    def save(self):
        if self.mod is None or not self._dirty:
            return True
        if self.error:
            QMessageBox.warning(self, "Can't save", "This mod's furniture doesn't apply, so it wasn't changed:\n"
                                + self.error)
            return False
        bad = [i for i, e in enumerate(self.state.doc["furniture"]) if self.state.changed(i)
               and (len(e["description"]) > DESC_MAX or len(e["name"]) > NAME_MAX)]
        if bad:
            QMessageBox.warning(self, "Too long", "These pieces' name or description is too long for the game: "
                                + ", ".join(map(str, bad)))
            return False
        missing = sorted({e["model"] for e in self.state.doc["furniture"]
                          if isinstance(e.get("model"), str) and e["model"] not in self.state.models})
        if missing:
            QMessageBox.warning(self, "Missing models", "Furniture uses models this mod doesn't define: "
                                + ", ".join(missing))
            return False
        out = self.state.patch()
        for key, section in (("furniture", out), ("furniture_models", dict(sorted(self.state.models.items())))):
            if section:
                self.mod.doc[key] = section
            else:
                self.mod.doc.pop(key, None)
        self.mod.save()
        self._set_dirty(False)
        return True
