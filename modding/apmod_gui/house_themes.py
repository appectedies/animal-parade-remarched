"""House themes editor: restyle the carpenter's four house themes (Casual, Luxury, Country, Cute) at
House Lv. 2-4, outside and inside, by replacing their textures (and optionally the shape with a .glb).
Saving writes the mod's "house_themes" section (apmod/house_themes.py)."""

import copy
from pathlib import Path

import numpy as np
from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QColor
from PySide6.QtWidgets import (QAbstractItemView, QFileDialog, QHBoxLayout, QHeaderView, QLabel, QLineEdit,
                               QMessageBox, QPushButton, QSplitter, QTableWidget, QTableWidgetItem, QVBoxLayout,
                               QWidget)

from apmod import house_themes as H
from .model_textures import GAME_ART, TexturePanel, load_model

EDITED = QColor(220, 170, 40, 80)
PARTS = ("outside", "inside")


def normalize(section):
    """The mod's section with theme names in lower case and levels as strings (raises HouseThemeError)."""
    out = {}
    for tkey, levels in (section or {}).items():
        theme = H.THEMES[H.theme_number(tkey)]
        for lkey, parts in (levels or {}).items():
            for part, spec in (parts or {}).items():
                out.setdefault(theme, {}).setdefault(str(lkey), {})[part] = copy.deepcopy(spec)
    return out


def prune(section):
    """Drop empty specs, parts and levels; keep the themes' order."""
    out = {}
    for theme in H.THEMES:
        for level in map(str, H.LEVELS):
            for part in PARTS:
                spec = section.get(theme, {}).get(level, {}).get(part) or {}
                spec = {k: v for k, v in spec.items() if v}
                if spec:
                    out.setdefault(theme, {}).setdefault(level, {})[part] = spec
    return out


class HouseThemeEditor(QWidget):
    dirty = Signal(bool)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.files = Path(data.files)
        self.section = {}
        self.error = ""
        self._dirty = self._loading = False
        self._models = {}      # file -> (images, names)
        self._own = {}         # (level, part) -> {texture number: True if the themes' pictures differ}

        self.rows = [(t, lv, part) for lv in H.LEVELS for t in range(len(H.THEMES)) for part in PARTS]
        self.table = QTableWidget(len(self.rows), 4)
        self.table.setHorizontalHeaderLabels(["Theme", "House", "Part", "Changed"])
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SingleSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.verticalHeader().setVisible(False)
        h = self.table.horizontalHeader()
        for c in range(3):
            h.setSectionResizeMode(c, QHeaderView.ResizeToContents)
        h.setSectionResizeMode(3, QHeaderView.Stretch)
        self.table.itemSelectionChanged.connect(self._row_picked)

        right = QWidget()
        rl = QVBoxLayout(right)
        rl.setContentsMargins(0, 0, 0, 0)
        self.head = QLabel()
        self.head.setWordWrap(True)
        rl.addWidget(self.head)
        self.panel = TexturePanel()
        self.panel.changed.connect(self._textures_changed)
        rl.addWidget(self.panel, 1)
        glb = QHBoxLayout()
        self.glb = QLineEdit()
        self.glb.setPlaceholderText("(optional) a .glb in the mod's folder to replace the shape")
        self.glb.textEdited.connect(self._glb_changed)
        b = QPushButton("Choose…")
        b.clicked.connect(self._pick_glb)
        glb.addWidget(QLabel("Shape"))
        glb.addWidget(self.glb, 1)
        glb.addWidget(b)
        rl.addLayout(glb)
        row = QHBoxLayout()
        self.b_undo = QPushButton("Undo changes to this part")
        self.b_undo.clicked.connect(self._undo)
        row.addWidget(self.b_undo)
        row.addStretch(1)
        rl.addLayout(row)

        split = QSplitter(Qt.Horizontal)
        split.addWidget(self.table)
        split.addWidget(right)
        split.setStretchFactor(1, 3)
        split.setSizes([300, 900])
        lay = QVBoxLayout(self)
        intro = QLabel("The carpenter's remodels choose one of four themes. Each theme has its own model at "
                       "House Lv. 2, 3 and 4, outside and inside (Lv. 1, the starting house, is the same for every "
                       "theme). Textures marked \"theme's own\" are the ones that differ between the themes "
                       "(roof, walls, floors); the rest are shared pictures.")
        intro.setWordWrap(True)
        lay.addWidget(intro)
        lay.addWidget(split, 1)
        self.note = QLabel()
        self.note.setWordWrap(True)
        lay.addWidget(self.note)
        art = QLabel(GAME_ART)
        art.setWordWrap(True)
        lay.addWidget(art)
        self.setEnabled(False)

    # ---- loading
    def set_mod(self, mod, all_mods=()):
        self.mod = mod
        self.setEnabled(mod is not None and not mod.error)
        self.error = ""
        try:
            self.section = normalize((mod.doc.get("house_themes") if mod else None) or {})
        except H.HouseThemeError as e:
            self.section, self.error = {}, str(e)
        notes = []
        if self.error:
            notes.append(f"This mod's house themes don't apply: {self.error}")
        if mod is not None:
            direct = [rel for t in range(len(H.THEMES)) for lv in H.LEVELS for rel in H.files(t, lv).values()
                      if rel in (mod.doc.get("textures") or {}) or rel in (mod.doc.get("models") or {})]
            if direct:
                notes.append("This mod also changes " + ", ".join(Path(r).name for r in direct)
                             + " directly (\"textures\" / \"models\"); those apply first, then the ones here.")
        others = [m.name for m in all_mods if m is not mod and m.enabled and m.doc.get("house_themes")]
        if others:
            notes.append("Also restyling house themes: " + ", ".join(others) + " (the higher priority wins).")
        self.note.setText("\n".join(notes))
        self._fill()
        self._set_dirty(False)
        if self.table.currentRow() < 0:
            self.table.selectRow(0)
        else:
            self._row_picked()

    def _spec(self, t, lv, part, create=False):
        if create:
            return self.section.setdefault(H.THEMES[t], {}).setdefault(str(lv), {}).setdefault(part, {})
        return self.section.get(H.THEMES[t], {}).get(str(lv), {}).get(part, {})

    def _fill(self):
        for r, (t, lv, part) in enumerate(self.rows):
            self._fill_row(r)

    def _fill_row(self, r):
        t, lv, part = self.rows[r]
        spec = self._spec(t, lv, part)
        n = len(spec.get("textures") or {})
        what = ([f"{n} texture{'s' if n != 1 else ''}"] if n else []) + (["shape"] if spec.get("model") else [])
        cells = [H.THEMES[t].capitalize(), f"Lv. {lv}", part, ", ".join(what)]
        for c, text in enumerate(cells):
            it = QTableWidgetItem(text)
            if what:
                it.setBackground(EDITED)
            self.table.setItem(r, c, it)

    def current(self):
        sel = self.table.selectionModel().selectedRows() if self.table.selectionModel() else []
        return sel[0].row() if sel else None

    def _model(self, rel):
        if rel not in self._models:
            self._models[rel] = load_model(self.files / rel)
        return self._models[rel]

    def _own_textures(self, lv, part):
        """{texture number: "theme's own"} for the textures whose pictures differ between the themes."""
        key = (lv, part)
        if key not in self._own:
            models = [self._model(H.files(t, lv)[part]) for t in range(len(H.THEMES))]
            labels = {}
            images0, names0 = models[0]
            for k, name in enumerate(names0):
                pics = []
                for images, names in models:
                    if name in names and images[names.index(name)] is not None:
                        pics.append(images[names.index(name)])
                if len(pics) == len(models) and any(p.shape != pics[0].shape or not np.array_equal(p, pics[0])
                                                    for p in pics[1:]):
                    labels[k] = "theme's own"
            self._own[key] = labels
        return self._own[key]

    def _row_picked(self):
        r = self.current()
        self._loading = True
        enabled = r is not None and self.mod is not None
        self.panel.setEnabled(enabled)
        self.glb.setEnabled(enabled)
        if r is not None:
            t, lv, part = self.rows[r]
            rel = H.files(t, lv)[part]
            spec = self._spec(t, lv, part)
            self.head.setText(f"<b>{H.THEMES[t].capitalize()} house, Lv. {lv}, {part}</b> — {rel}")
            try:
                images, names = self._model(rel)
                labels = self._own_textures(lv, part)
            except (OSError, ValueError) as e:
                images, names, labels = [], [], {}
                self.head.setText(self.head.text() + f"<br>Can't read it: {e}")
            folder = self.mod.folder if self.mod is not None else "."
            self.panel.set_model(images, names, spec.get("textures") or {}, folder, labels)
            self.glb.setText(spec.get("model", ""))
            self.b_undo.setEnabled(bool(spec))
        self._loading = False

    # ---- editing
    def _textures_changed(self):
        r = self.current()
        if r is None or self._loading:
            return
        spec = self._spec(*self.rows[r], create=True)
        spec["textures"] = self.panel.value()
        self._changed(r)

    def _glb_changed(self, text):
        r = self.current()
        if r is None or self._loading:
            return
        self._spec(*self.rows[r], create=True)["model"] = text.strip()
        self._changed(r)

    def _pick_glb(self):
        r = self.current()
        if r is None or self.mod is None:
            return
        folder = Path(self.mod.folder)
        path, _ = QFileDialog.getOpenFileName(self, "Shape", str(folder), "glTF binary (*.glb)")
        if not path:
            return
        try:
            rel = Path(path).resolve().relative_to(folder.resolve()).as_posix()
        except ValueError:
            QMessageBox.information(self, "Outside the mod", "Put the .glb in the mod's folder first.")
            return
        self.glb.setText(rel)
        self._glb_changed(rel)

    def _undo(self):
        r = self.current()
        if r is None:
            return
        t, lv, part = self.rows[r]
        self.section.get(H.THEMES[t], {}).get(str(lv), {}).pop(part, None)
        self._changed(r)
        self._row_picked()

    def _changed(self, r):
        self._fill_row(r)
        self.b_undo.setEnabled(bool(prune({H.THEMES[self.rows[r][0]]: {str(self.rows[r][1]): {
            self.rows[r][2]: self._spec(*self.rows[r])}}})))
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
            QMessageBox.warning(self, "Can't save", "This mod's house themes don't apply, so they weren't changed:\n"
                                + self.error)
            return False
        out = prune(self.section)
        if out:
            self.mod.doc["house_themes"] = out
        else:
            self.mod.doc.pop("house_themes", None)
        self.mod.save()
        self._set_dirty(False)
        return True
