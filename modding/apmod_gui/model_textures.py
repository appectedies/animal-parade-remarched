"""A model's textures with previews: export the game's picture, use a PNG in its place (kept in the
mod's folder), or go back to the game's. Shared by the furniture models dialog and the House themes tab."""

import shutil
from pathlib import Path

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QColor, QImage, QPixmap
from PySide6.QtWidgets import (QAbstractItemView, QFileDialog, QHBoxLayout, QHeaderView, QLabel, QMessageBox,
                               QPushButton, QTableWidget, QTableWidgetItem, QVBoxLayout, QWidget)

EDITED = QColor(220, 170, 40, 80)
GAME_ART = ("PNGs you export hold art from your copy of the game, so don't share them: if you share the "
            "mod, include a make_*.py script that makes them from the player's own copy (as the test mods do).")


def to_pixmap(rgba, size=160):
    import numpy as np
    a = np.ascontiguousarray(rgba, dtype=np.uint8)
    h, w = a.shape[:2]
    img = QImage(a.data, w, h, 4 * w, QImage.Format_RGBA8888).copy()
    return QPixmap.fromImage(img).scaled(size, size, Qt.KeepAspectRatio, Qt.SmoothTransformation)


def load_model(path):
    """(images, names) of a model file: names fall back to the texture's number."""
    from apmod import model as M
    m = M.load(Path(path).read_bytes())
    images = m.get("textures") or []
    names = m.get("texture_names") or []
    return images, [names[k] if k < len(names) and names[k] else str(k) for k in range(len(images))]


def game_size(w, h, original=None):
    """The size to give a w x h picture so the game's own texture format takes it (powers of two up to
    1024): as it is when it fits, else the original texture's shape, just big enough to keep the detail."""
    if (w, h) == original or all(v in (8, 16, 32, 64, 128, 256, 512, 1024) for v in (w, h)):
        return w, h
    ow, oh = original or (8, 8)
    while (ow < w or oh < h) and max(ow, oh) * 2 <= 1024:
        ow, oh = ow * 2, oh * 2
    return ow, oh


class TexturePanel(QWidget):
    changed = Signal()
    files = Path(".")      # the game's files (set when they load): where "game:…" textures come from
    built = False          # the PNGs are built into game files (Dolphin too): sizes must be powers of two
    export_prefix = ""     # put before exported files' names

    def __init__(self, parent=None, first_column="Texture"):
        super().__init__(parent)
        self.folder = Path(".")
        self.images, self.names, self.labels, self.textures = [], [], {}, {}
        lay = QHBoxLayout(self)
        lay.setContentsMargins(0, 0, 0, 0)
        self.table = QTableWidget(0, 3)
        self.table.setHorizontalHeaderLabels([first_column, "Size", "Uses"])
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SingleSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.verticalHeader().setVisible(False)
        h = self.table.horizontalHeader()
        h.setSectionResizeMode(0, QHeaderView.ResizeToContents)
        h.setSectionResizeMode(1, QHeaderView.ResizeToContents)
        h.setSectionResizeMode(2, QHeaderView.Stretch)
        self.table.itemSelectionChanged.connect(self._picked)
        lay.addWidget(self.table, 1)
        side = QVBoxLayout()
        self.preview = QLabel()
        self.preview.setFixedSize(170, 170)
        self.preview.setAlignment(Qt.AlignCenter)
        self.preview.setStyleSheet("background: #808080;")
        side.addWidget(self.preview)
        self.b_export = QPushButton("Export the game's texture…")
        self.b_export.setToolTip("Save this texture as a PNG to paint over (it's art from your copy of the game)")
        self.b_export.clicked.connect(self._export)
        self.b_all = QPushButton("Export all…")
        self.b_all.setToolTip("Save every texture of this model as PNGs into a folder")
        self.b_all.clicked.connect(self._export_all)
        self.b_use = QPushButton("Use a PNG…")
        self.b_use.clicked.connect(self._use)
        self.b_reset = QPushButton("Back to the game's")
        self.b_reset.clicked.connect(self._reset)
        for b in (self.b_export, self.b_all, self.b_use, self.b_reset):
            side.addWidget(b)
        side.addStretch(1)
        lay.addLayout(side)

    # ---- contents
    def set_model(self, images, names, textures, folder, labels=None, start=None):
        """images/names: the game model's textures; textures: {name: PNG path in the mod's folder};
        start: the texture to select."""
        self.images, self.names = images, names
        self.textures = dict(textures or {})
        self.folder = Path(folder)
        self.labels = labels or {}
        self._fill(start)

    def value(self):
        return dict(self.textures)

    def _fill(self, keep=None):
        self.table.setRowCount(len(self.images))
        for k, img in enumerate(self.images):
            label = self.labels.get(k, "")
            cells = [f"{k}  {self.names[k]}" + (f"  ({label})" if label else ""),
                     "?" if img is None else f"{img.shape[1]}x{img.shape[0]}",
                     self.textures.get(self.names[k], "the game's")]
            for c, text in enumerate(cells):
                it = QTableWidgetItem(text)
                if self.names[k] in self.textures:
                    it.setBackground(EDITED)
                self.table.setItem(k, c, it)
        if self.images:
            self.table.selectRow(keep if keep is not None and keep < len(self.images) else 0)
        self._picked()

    def current(self):
        rows = self.table.selectionModel().selectedRows() if self.table.selectionModel() else []
        return rows[0].row() if rows else None

    def _picked(self):
        k = self.current()
        for b in (self.b_export, self.b_use, self.b_reset):
            b.setEnabled(k is not None)
        self.b_all.setEnabled(bool(self.images))
        self.preview.clear()
        if k is None:
            return
        self.b_reset.setEnabled(self.names[k] in self.textures)
        img = self.images[k]
        png = self.textures.get(self.names[k])
        if png:
            from apmod.model_write import load_texture
            try:
                img = load_texture(self.files, self.folder, png)
            except (OSError, ValueError):
                self.preview.setText(f"missing:\n{png}")
                return
        if img is not None:
            self.preview.setPixmap(to_pixmap(img))

    # ---- actions
    def _export(self):
        k = self.current()
        if k is None or self.images[k] is None:
            return
        from PIL import Image
        safe = self.names[k].replace(":", "_").replace("/", "_")
        path, _ = QFileDialog.getSaveFileName(self, "Export texture", str(self.folder / f"{self.export_prefix}{safe}.png"),
                                              "PNG images (*.png)")
        if path:
            Image.fromarray(self.images[k], "RGBA").save(path)

    def _export_all(self):
        from PIL import Image
        d = QFileDialog.getExistingDirectory(self, "Export every texture into", str(self.folder))
        if not d:
            return
        n = 0
        for name, img in zip(self.names, self.images):
            if img is not None:
                Image.fromarray(img, "RGBA").save(Path(d) / (name.replace(":", "_").replace("/", "_") + ".png"))
                n += 1
        QMessageBox.information(self, "Exported", f"Saved {n} textures to {d}.\n\n{GAME_ART}")

    def _use(self):
        k = self.current()
        if k is None:
            return
        path, _ = QFileDialog.getOpenFileName(self, "Texture", str(self.folder), "PNG images (*.png)")
        if not path:
            return
        p = Path(path).resolve()
        if self.built:
            p = self._sized(p, self.images[k])
            if p is None:
                return
        try:
            rel = p.relative_to(self.folder.resolve())
        except ValueError:   # keep the mod's files together: copy it into the mod's folder
            rel = Path(p.name)
            if (self.folder / rel).exists() and (self.folder / rel).resolve() != p:
                if QMessageBox.question(self, "Replace?", f"The mod's folder already has {rel}. Replace it?") \
                        != QMessageBox.Yes:
                    return
            shutil.copyfile(p, self.folder / rel)
        self.textures[self.names[k]] = rel.as_posix()
        self._fill(k)
        self.changed.emit()

    def _sized(self, p, original):
        """p, or a resized copy in the mod's folder when the game can't take its size; None: don't use it."""
        from PIL import Image
        try:
            with Image.open(p) as im:
                im = im.convert("RGBA")
        except OSError:
            QMessageBox.warning(self, "Not an image", f"{p.name} couldn't be read as an image.")
            return None
        size = game_size(*im.size, None if original is None else (original.shape[1], original.shape[0]))
        if im.size == size:
            return p
        out = self.folder / f"{p.stem}_{size[0]}x{size[1]}.png"
        if QMessageBox.question(self, "Resize it?", f"{p.name} is {im.width}x{im.height}. The game needs widths and "
                                f"heights of 8, 16, 32, 64, 128, 256, 512 or 1024.\n\nUse a copy resized to "
                                f"{size[0]}x{size[1]} ({out.name})? Your picture stays as it is.") != QMessageBox.Yes:
            return None
        im.resize(size, Image.LANCZOS).save(out)
        return out.resolve()

    def _reset(self):
        k = self.current()
        if k is not None and self.textures.pop(self.names[k], None) is not None:
            self._fill(k)
            self.changed.emit()
