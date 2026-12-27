"""An item's own look: a copy of a game model with its texture (or shape) replaced, written as an
"item_models" entry that only this item uses. The item it was copied from keeps the game's look."""

import copy
import re
from functools import lru_cache
from pathlib import Path

from PySide6.QtWidgets import (QDialog, QDialogButtonBox, QFileDialog, QFormLayout, QHBoxLayout, QLabel, QLineEdit,
                               QMessageBox, QPushButton, QVBoxLayout)

from apmod import item_dat
from .model_textures import GAME_ART, TexturePanel, load_model
from .widgets import ItemPicker


# ---- logic (no Qt)

class ItemModels:
    """The game's item models: which file and which of its textures a model-table entry shows."""

    def __init__(self, files, doc):
        self.files, self.table = Path(files), doc["models"]
        self.groups = [sorted((self.files / "cg/3d/itm" / g).glob("*.cmp")) for g, _ in item_dat.MODEL_GROUPS]
        self.load = lru_cache(maxsize=64)(load_model)

    def entry(self, ref):
        """(model file, texture number) of a model-table entry, or (None, 0)."""
        if not 0 <= ref < len(self.table):
            return None, 0
        offset, level, group, _sparkle, _ = self.table[ref]
        pool = self.groups[group] if 0 <= group < len(self.groups) else []
        return (pool[offset], level) if offset < len(pool) else (None, 0)

    def path(self, stem):
        return self.files / "cg/3d/itm" / stem[:3].upper() / f"{stem.upper()}.cmp"


def slug(text):
    return re.sub(r"[^a-z0-9]+", "_", text.lower()).strip("_")


def model_name(mod_folder, item, taken):
    """A name for an item's model: the mod's folder is part of it, because two enabled mods can't both
    define the same name."""
    base = "_".join(p for p in (slug(Path(mod_folder).name), slug(item["name"]) or f"item{item['id']}") if p)
    name, n = base, 2
    while name in taken:
        name, n = f"{base}_{n}", n + 1
    return name


# ---- the dialog

class LookDialog(QDialog):
    """Choose the shape (any item's), and put your own PNG in place of its texture."""

    def __init__(self, editor, i, parent=None):
        super().__init__(parent or editor)
        self.ed, self.models, self.folder = editor, editor.item_models, Path(editor.mod.folder)
        item = editor.state.doc["items"][i]
        self.item = item
        self.name = item.get("model")
        self.spec = copy.deepcopy(editor.state.models.get(self.name) or {})
        self.ref = item["model_ref"]
        own = str(self.spec.get("copy_from", "")).upper()
        path, _ = self.models.entry(self.ref)
        if own and (path is None or path.stem != own):   # (written by hand: an item that shows that model)
            self.ref = next((it["model_ref"] for it in editor.base["items"]
                             if (self.models.entry(it["model_ref"])[0] or Path()).stem == own), self.ref)
        self.kept = {own: dict(self.spec.get("textures") or {})} if own else {}
        self.stem = None

        self.setWindowTitle(f"The look of {item['name'] or 'item ' + str(i)}")
        self.resize(760, 560)
        lay = QVBoxLayout(self)
        intro = QLabel("1. Export the marked texture.  2. Paint over the PNG in any image editor.  "
                       "3. Press \"Use a PNG\" and pick it.  Only this item changes, in the bag, in your hands "
                       "and as its icon.")
        intro.setWordWrap(True)
        lay.addWidget(intro)
        form = QFormLayout()
        self.shape = ItemPicker(editor.data)
        self.shape.setToolTip("The item whose 3D model this one uses")
        self.shape.set_item(self._shown_by(i))
        self.shape.picked.connect(self._shape_picked)
        form.addRow("Shaped like", self.shape)
        lay.addLayout(form)
        self.panel = TexturePanel()
        self.panel.built = True
        self.panel.export_prefix = (slug(item["name"]) or f"item{i}") + "_"
        lay.addWidget(self.panel, 1)
        row = QHBoxLayout()
        self.glb = QLineEdit(self.spec.get("model", ""))
        self.glb.setPlaceholderText("(optional, advanced) a .glb in the mod's folder in place of the shape")
        b = QPushButton("Choose…")
        b.clicked.connect(self._pick_glb)
        row.addWidget(QLabel("Own shape"))
        row.addWidget(self.glb, 1)
        row.addWidget(b)
        lay.addLayout(row)
        users = [u for u in editor.state.users(self.name) if u != i] if self.name else []
        note = QLabel((f"<b>Items {', '.join(map(str, users))} use this look too, and change with it.</b><br>" if users else "")
                      + GAME_ART)
        note.setWordWrap(True)
        lay.addWidget(note)
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(self.accept)
        bb.rejected.connect(self.reject)
        lay.addWidget(bb)
        self._load()

    def _shown_by(self, i):
        """An item of the game's with this look, to name the shape by: the one copied, itself, or the first."""
        items = self.ed.base["items"]
        for k in (self.ed.state.copy_from.get(i), i):
            if k is not None and items[k]["model_ref"] == self.ref:
                return k
        return next((it["id"] for it in items if it["model_ref"] == self.ref), i)

    def _shape_picked(self, k):
        if k is None or not 0 <= k < len(self.ed.base["items"]):
            return
        self.kept[self.stem] = self.panel.value()
        self.ref = self.ed.base["items"][k]["model_ref"]
        self._load()

    def _load(self):
        path, level = self.models.entry(self.ref)
        self.stem = path.stem if path else None
        images, names = [], []
        try:
            if path is None:
                raise ValueError("this item has no model")
            images, names = self.models.load(path)
        except (OSError, ValueError) as e:
            QMessageBox.warning(self, "Can't read the model", str(e))
        # (another model's textures have other names: each shape keeps its own)
        labels = {}
        for it in self.ed.base["items"]:   # whose each texture is
            p, k = self.models.entry(it["model_ref"])
            if p == path and k not in labels and it["name"].isascii() and it["name"]:
                labels[k] = it["name"]
        labels[level] = "this item shows this one"
        self.panel.set_model(images, names, self.kept.get(self.stem), self.folder, labels, start=level)

    def _pick_glb(self):
        path, _ = QFileDialog.getOpenFileName(self, "Shape", str(self.folder), "glTF binary (*.glb)")
        if path:
            try:
                self.glb.setText(Path(path).resolve().relative_to(self.folder.resolve()).as_posix())
            except ValueError:
                QMessageBox.information(self, "Outside the mod", "Put the .glb in the mod's folder first.")

    def result_look(self):
        """(model-table entry, the "item_models" entry or None when it's just a game model)."""
        textures, glb = self.panel.value(), self.glb.text().strip()
        if not textures and not glb:
            return self.ref, None
        spec = {"copy_from": self.stem}
        if glb:
            spec["model"] = glb
        if textures:
            spec["textures"] = textures
        for k, v in self.spec.items():   # fields this dialog doesn't know about
            if k not in ("copy_from", "model", "textures"):
                spec[k] = v
        return self.ref, spec
