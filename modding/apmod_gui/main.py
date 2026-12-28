"""Animal Parade Mod Manager: the main window."""

import os
import re
import shutil
import sys
import traceback
import zipfile
from pathlib import Path

from PySide6.QtCore import Qt, QProcess, QProcessEnvironment, QThread, QUrl, QTimer
from PySide6.QtGui import QAction, QDesktopServices, QKeySequence, QFontDatabase, QColor, QBrush, QIcon, QPixmap, QTextCursor
from PySide6.QtWidgets import (QAbstractItemView, QApplication, QCheckBox, QDialog, QDialogButtonBox,
                               QFileDialog, QFormLayout, QHBoxLayout, QHeaderView, QLabel, QLineEdit,
                               QMainWindow, QMenu, QMessageBox, QPlainTextEdit, QPushButton, QScrollArea, QSpinBox, QSplitter,
                               QTableWidget, QTableWidgetItem, QTabWidget, QToolBar, QToolButton, QVBoxLayout, QWidget)

from . import dolphin, env as envmod, modfile, gamedata
from .mod_settings_editor import ModSettingsEditor, references
from apmod import mod_settings as ms

# what each mod.json section is, for the overview
SECTIONS = {
    "items": "Items", "shops": "Shops", "recipes": "Recipes", "recipe_groups": "Ingredient groups",
    "recipe_pages": "Recipe-book pages", "item_pages": "Item-book pages", "recipe_dishes": "Recipe registration",
    "crops": "Crops", "crop_models": "Crop models", "forage_tables": "Foraging", "forage_spots": "Foraging spots",
    "mines": "Mines", "identify": "Appraisal", "messages": "Dialogue", "talk_chances": "Talk chances",
    "event_triggers": "Event triggers", "event_conditions": "Event conditions", "events": "New events",
    "scripts": "Event scripts", "schedules": "Villager schedules", "models": "Models", "textures": "Model textures",
    "model_names": "Model names", "model_scale": "Model sizes", "item_models": "Item models", "images": "2D images",
    "archive_images": "Menu images", "texture_pack": "Texture pack", "code": "Code patches",
    "memory": "Memory patches", "flags": "Story flags", "talk_expressions": "Talk expressions",
    "talk_how_often": "Talk line how-often", "talk_rules": "Talk rules", "seed_mixes": "Seed mixes",
    "settings": "Settings players can change",
    "fishing": "Fishing", "furniture": "Furniture", "furniture_models": "Furniture models",
    "house_themes": "House themes", "clothes": "Clothes", "accessories": "Accessories",
    "accessory_models": "Accessory models", "event_vars": "Event variables", "script": "Lua script",
}
# what only the native port (Animal Parade Remarched) runs: Dolphin plays the game without it
PORT_ONLY = {"talk_rules", "seed_mixes", "texture_pack", "script"}
EDITABLE_HERE = {"items", "shops", "recipes", "recipe_pages", "recipe_dishes", "crops", "forage_tables",
                 "forage_spots", "mines", "identify", "messages", "talk_chances", "talk_expressions", "talk_how_often",
                 "talk_rules", "seed_mixes", "texture_pack", "schedules", "settings", "fishing",
                 "item_models", "furniture", "furniture_models", "house_themes", "clothes", "textures",
                 "accessories", "accessory_models"}
META = {"name", "description", "enabled", "priority", "author", "version"}
# the sections each editor reads and writes (an editor whose sections use mod settings is read-only)
EDITOR_SECTIONS = {
    "items": ("items", "item_models"), "shops": ("shops",), "recipes": ("recipes", "recipe_groups", "recipe_pages", "recipe_dishes"),
    "crops": ("crops", "seed_mixes"), "forage": ("forage_tables", "forage_spots"), "fishing": ("fishing",),
    "furniture": ("furniture", "furniture_models"), "house_themes": ("house_themes",),
    "clothes": ("clothes", "textures", "accessories", "accessory_models"), "mines": ("mines",),
    "appraisal": ("identify", "mines"), "cutscenes": ("events",), "schedules": ("schedules",),
    "dialogue": ("messages", "talk_chances", "talk_expressions", "talk_how_often", "talk_rules", "flags"),
    "textures": ("texture_pack",),
}


class ShownMod:
    """A mod as an editor shows it when the editor's sections use the mod's settings ({"$setting"},
    "${id}", "$if"): with this computer's choices applied, and never saved (the editors would write
    the values in place of the settings)."""

    def __init__(self, m):
        self.folder, self.file, self.error = m.folder, m.file, m.error
        self.name, self.enabled, self.priority = m.name, m.enabled, m.priority
        self.doc = ms.apply(m.doc, m.folder)
        self.doc.pop("resolved_settings", None)

    def reload(self):
        pass

    def save(self):
        pass

    def set_key(self, key, value):
        pass


def _count(v):
    return len(v) if isinstance(v, (list, dict)) else 1


class SettingsDialog(QDialog):
    FIELDS = [("game_files", "Game files", "The extracted disc's files/ folder (the one holding param_la/)", True),
              ("mods", "Mods folder", "Where each mod is a folder with a mod.json", True),
              ("builder", "apmod.py", "The mod builder", False),
              ("dolphin", "Build into", "The folder above Load/Riivolution (Dolphin's user folder); "
                                        "the game reads the patch from there", True),
              ("game_binary", "Game", "The port's AnimalParade program (for the Play button)", False),
              ("game_config", "Game config", "The port's config.toml", False)]

    def __init__(self, env, parent=None):
        super().__init__(parent)
        self.setWindowTitle("Settings")
        self.resize(720, 0)
        self.env = env
        form = QFormLayout(self)
        self.edits = {}
        for key, label, tip, is_dir in self.FIELDS:
            row = QHBoxLayout()
            e = QLineEdit(getattr(env, key))
            e.setToolTip(tip)
            b = QPushButton("Browse…")
            b.clicked.connect(lambda _=False, e=e, d=is_dir, t=label: self._browse(e, d, t))
            row.addWidget(e, 1)
            row.addWidget(b)
            form.addRow(label, row)
            self.edits[key] = e
        note = QLabel("Found automatically from the game's config.toml; change one only to use another place.")
        note.setWordWrap(True)
        form.addRow(note)
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(self.accept)
        bb.rejected.connect(self.reject)
        form.addRow(bb)

    def _browse(self, edit, is_dir, title):
        if is_dir:
            p = QFileDialog.getExistingDirectory(self, title, edit.text())
        else:
            p, _ = QFileDialog.getOpenFileName(self, title, edit.text())
        if p:
            edit.setText(p)

    def apply(self):
        for key, e in self.edits.items():
            setattr(self.env, key, e.text().strip())
        self.env.save()


class NewModDialog(QDialog):
    def __init__(self, parent=None):
        super().__init__(parent)
        self.setWindowTitle("New mod")
        form = QFormLayout(self)
        self.name = QLineEdit()
        self.folder = QLineEdit()
        self.desc = QPlainTextEdit()
        self.desc.setFixedHeight(80)
        self.name.textEdited.connect(lambda t: self.folder.setText(re.sub(r"[^a-z0-9]+", "-", t.lower()).strip("-")))
        form.addRow("Name", self.name)
        form.addRow("Folder", self.folder)
        form.addRow("Description", self.desc)
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(self.accept)
        bb.rejected.connect(self.reject)
        form.addRow(bb)


class Overview(QWidget):
    def __init__(self, win):
        super().__init__()
        self.win, self.mod = win, None
        lay = QVBoxLayout(self)
        form = QFormLayout()
        self.name = QLineEdit()
        self.desc = QPlainTextEdit()
        self.desc.setFixedHeight(90)
        self.folder = QLabel()
        self.folder.setTextInteractionFlags(Qt.TextSelectableByMouse)
        form.addRow("Name", self.name)
        form.addRow("Description", self.desc)
        form.addRow("Folder", self.folder)
        lay.addLayout(form)
        self.sections = QLabel()
        self.sections.setWordWrap(True)
        self.sections.setTextFormat(Qt.RichText)
        self.sections.setAlignment(Qt.AlignTop)
        lay.addWidget(self.sections, 1)
        row = QHBoxLayout()
        b = QPushButton("Open folder")
        b.clicked.connect(lambda: self.mod and QDesktopServices.openUrl(QUrl.fromLocalFile(str(self.mod.folder))))
        row.addWidget(b)
        b = QPushButton("Edit mod.json in a text editor")
        b.clicked.connect(lambda: self.mod and QDesktopServices.openUrl(QUrl.fromLocalFile(str(self.mod.file))))
        row.addWidget(b)
        row.addStretch(1)
        lay.addLayout(row)
        self.name.textEdited.connect(lambda: self.win.set_dirty(True))
        self.desc.textChanged.connect(lambda: self.mod and not self._loading and self.win.set_dirty(True))
        self._loading = False
        self.setEnabled(False)

    def set_mod(self, mod):
        self.mod = mod
        self._loading = True
        self.setEnabled(mod is not None)
        self.name.setText(mod.doc.get("name", "") if mod else "")
        self.desc.setPlainText(mod.doc.get("description", "") if mod else "")
        self.folder.setText(str(mod.folder) if mod else "")
        self._loading = False
        if mod is None:
            self.sections.setText("")
            return
        if mod.error:
            self.sections.setText(f"<b>mod.json can't be read:</b> {mod.error}")
            return
        rows = []
        for k, v in mod.doc.items():
            if k in META:
                continue
            label = SECTIONS.get(k, k)
            editable = " <i>(editable here)</i>" if k in EDITABLE_HERE else ""
            port = " <b>(native port only: nothing changes in Dolphin)</b>" if k in PORT_ONLY else ""
            rows.append(f"<li>{label}: {_count(v)}{editable}{port}</li>")
        files = sum(1 for p in mod.folder.rglob("*") if p.is_file() and p.name != "mod.json")
        self.sections.setText("<b>What it changes</b><ul>" + ("".join(rows) or "<li>nothing yet</li>") + "</ul>"
                              + (f"Other files in the folder: {files}" if files else ""))

    def store(self):
        if self.mod is None or self.mod.error:
            return
        self.mod.doc["name"] = self.name.text().strip() or self.mod.folder.name
        desc = self.desc.toPlainText().strip()
        if desc or "description" in self.mod.doc:
            self.mod.doc["description"] = desc


class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("Animal Parade Mod Manager")
        self.resize(1280, 820)
        self.env = envmod.load()
        self.mods, self.mod = [], None
        self.data = None
        self._dirty = False
        self.proc = None
        self.play_after = False
        self.standalone = envmod.STANDALONE

        tb = QToolBar("Main")
        tb.setMovable(False)
        tb.setToolButtonStyle(Qt.ToolButtonTextOnly)
        self.addToolBar(tb)
        self.a_save = QAction("Save", self, shortcut=QKeySequence.Save, triggered=self.save)
        self.a_build = QAction("Build mods", self, triggered=self.build)
        self.a_build.setToolTip("Apply the enabled mods to your game files and write the patch the game loads")
        self.a_play = QAction("Play", self, triggered=self.play)
        self.a_play.setToolTip("Start the game (it rebuilds changed mods itself)")
        if self.standalone:
            self.a_build.setToolTip("Put the mods that are on into Dolphin's folder")
            self.a_play.setText("Play in Dolphin")
            self.a_play.setToolTip("Build the mods and start the game in Dolphin with them on")
        self.a_install = QAction("Install mod…", self, triggered=self.install_mod)
        self.a_install.setToolTip("Add a mod you downloaded (a .zip)")
        self.a_new = QAction("New mod…", self, triggered=self.new_mod)
        self.a_reload = QAction("Reload", self, shortcut=QKeySequence.Refresh, triggered=self.reload)
        self.a_settings = QAction("Settings…", self, triggered=self.settings)
        for a in (self.a_new, self.a_install, self.a_save, None, self.a_build, self.a_play, None, self.a_reload, self.a_settings):
            tb.addSeparator() if a is None else tb.addAction(a)
        self._examples_menu(tb)
        self.a_save.setEnabled(False)

        # mod list
        left = QWidget()
        ll = QVBoxLayout(left)
        ll.setContentsMargins(0, 0, 0, 0)
        ll.addWidget(QLabel("Mods (later ones win: higher priority)"))
        self.list = QTableWidget(0, 3)
        self.list.setHorizontalHeaderLabels(["On", "Mod", "Priority"])
        self.list.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.list.setSelectionMode(QAbstractItemView.SingleSelection)
        self.list.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.list.verticalHeader().setVisible(False)
        h = self.list.horizontalHeader()
        h.setSectionResizeMode(0, QHeaderView.ResizeToContents)
        h.setSectionResizeMode(1, QHeaderView.Stretch)
        h.setSectionResizeMode(2, QHeaderView.ResizeToContents)
        self.list.itemSelectionChanged.connect(self._mod_picked)
        ll.addWidget(self.list, 1)
        row = QHBoxLayout()
        b = QPushButton("Open mods folder")
        b.clicked.connect(lambda: QDesktopServices.openUrl(QUrl.fromLocalFile(self.env.mods)))
        row.addWidget(b)
        row.addStretch(1)
        ll.addLayout(row)
        self.conflicts = QLabel()
        self.conflicts.setWordWrap(True)
        ll.addWidget(self.conflicts)

        # editors
        self.tabs = QTabWidget()
        self.overview = Overview(self)
        self.tabs.addTab(self.overview, "Overview")
        # (needs no game files, so it stays when they're missing)
        self.mod_settings = ModSettingsEditor()
        self.mod_settings.dirty.connect(lambda on: on and self.set_dirty(True))
        self.mod_settings.choices_changed.connect(self._refresh_editors_others)
        self.tabs.addTab(self.mod_settings, "Mod settings")
        self.tabs.currentChanged.connect(self._tab_changed)
        self.items = self.shops = self.recipes = self.crops = self.forage = self.mines = self.appraisal = self.dialogue = self.textures = self.cutscenes = self.schedules = None
        self.fishing = self.furniture = self.house_themes = self.clothes = None
        self.tab_labels, self.pages = {}, {}
        self.missing = QLabel()
        self.missing.setWordWrap(True)
        self.missing.setAlignment(Qt.AlignCenter)

        self.log = QPlainTextEdit()
        self.log.setReadOnly(True)
        self.log.setFont(QFontDatabase.systemFont(QFontDatabase.FixedFont))
        self.log.setPlaceholderText("Build output appears here.")

        right = QSplitter(Qt.Vertical)
        right.addWidget(self.tabs)
        right.addWidget(self.log)
        right.setStretchFactor(0, 5)
        right.setStretchFactor(1, 1)
        split = QSplitter(Qt.Horizontal)
        split.addWidget(left)
        split.addWidget(right)
        split.setStretchFactor(1, 3)
        split.setSizes([360, 920])
        self.setCentralWidget(split)
        self.status = self.statusBar()

        self._load_data()
        self.reload()
        if self.standalone and self.data is None:
            QTimer.singleShot(0, self.settings)   # the first start: ask for the disc and Dolphin

    # ---- data and mods
    def _load_data(self):
        if self.textures is not None:
            self.textures.stop()
        while self.tabs.count() > 2:
            self.tabs.removeTab(2)
        self.data = None
        try:
            self.data = gamedata.load(self.env.game_files)
        except (OSError, ValueError) as e:
            self.missing.setText("The editors need your copy of the game: choose it in Settings."
                                 if self.standalone else"The editors need your game's files: the extracted disc's files/ folder.\n"
                                 f"({e})\n\nSet it in Settings.")
            self.tabs.addTab(self.missing, "Editors")
            return
        from .model_textures import TexturePanel
        TexturePanel.files = Path(self.env.game_files)
        from .shops import ShopEditor
        from .recipes import RecipeEditor
        from .items import ItemEditor
        from .crops import CropEditor
        from .forage import ForageEditor
        from .mines import MineEditor
        from .appraisal import AppraisalEditor
        from .dialogue import DialogueEditor
        from .texpack import TexturePackEditor
        from .cutscenes import CutsceneEditor
        from .schedules import ScheduleEditor
        from .fishing import FishingEditor
        from .furniture import FurnitureEditor
        from .house_themes import HouseThemeEditor
        from .clothes import ClothesEditor
        self.items = ItemEditor(self.data)
        self.shops = ShopEditor(self.data)
        self.recipes = RecipeEditor(self.data)
        self.crops = CropEditor(self.data)
        self.forage = ForageEditor(self.data)
        self.mines = MineEditor(self.data)
        self.appraisal = AppraisalEditor(self.data)
        self.dialogue = DialogueEditor(self.data)
        self.textures = TexturePackEditor(self.data)
        self.cutscenes = CutsceneEditor(self.data)
        self.schedules = ScheduleEditor(self.data)
        self.fishing = FishingEditor(self.data)
        self.furniture = FurnitureEditor(self.data)
        self.house_themes = HouseThemeEditor(self.data)
        self.clothes = ClothesEditor(self.data)
        for ed, label in ((self.items, "Items"), (self.shops, "Shops"), (self.recipes, "Recipes"),
                          (self.crops, "Crops"), (self.forage, "Foraging"), (self.fishing, "Fishing"), (self.mines, "Mines"), (self.appraisal, "Appraisal"),
                          (self.furniture, "Furniture"), (self.house_themes, "House themes"),
                          (self.clothes, "Clothes"),
                          (self.dialogue, "Dialogue"), (self.cutscenes, "Cutscenes"), (self.schedules, "Schedules"),
                          (self.textures, "Textures (port only)" if self.standalone else "Textures")):
            ed.dirty.connect(lambda on: on and self.set_dirty(True))
            page = QScrollArea()   # (so that a wide editor doesn't make the window wider than a small screen)
            page.setWidgetResizable(True)
            page.setFrameShape(QScrollArea.NoFrame)
            page.setWidget(ed)
            self.tabs.addTab(page, label)
            self.pages[ed], self.tab_labels[ed] = page, label

    def editors(self):
        return [e for e in (self.items, self.shops, self.recipes, self.crops, self.forage, self.fishing, self.mines, self.appraisal,
                                 self.furniture, self.house_themes, self.clothes,
                                 self.dialogue,
                                 self.cutscenes, self.schedules, self.textures)
                if e is not None and self.data is not None]

    def reload(self):
        if not self.confirm_discard():
            return
        keep = self.mod.folder if self.mod else None
        self.mods = modfile.list_mods(self.env.mods)
        self._fill_list()
        rows = [i for i, m in enumerate(self.mods) if m.folder == keep]
        if rows:
            self.list.selectRow(rows[0])
        elif self.mods:
            self.list.selectRow(0)
        else:
            self._show_mod(None)
        problems = self.env.problems()
        self.status.showMessage(" ".join(problems) if problems else f"{len(self.mods)} mods in {self.env.mods}")

    def _fill_list(self):
        self.list.blockSignals(True)
        self.list.setRowCount(len(self.mods))
        for i, m in enumerate(self.mods):
            cb = QCheckBox()
            cb.setChecked(m.enabled)
            cb.setEnabled(not m.error)
            cb.toggled.connect(lambda on, m=m: self._toggle(m, on))
            w = QWidget()
            l = QHBoxLayout(w)
            l.setContentsMargins(6, 0, 6, 0)
            l.addWidget(cb)
            self.list.setCellWidget(i, 0, w)
            it = QTableWidgetItem(m.name + ("  (mod.json error)" if m.error else ""))
            it.setToolTip(m.doc.get("description", "") or str(m.folder))
            if not m.enabled or m.error:
                it.setForeground(QBrush(QColor(140, 140, 140)))
            self.list.setItem(i, 1, it)
            sp = QSpinBox()
            sp.setRange(-999, 999)
            sp.setValue(m.priority)
            sp.setEnabled(not m.error)
            sp.editingFinished.connect(lambda m=m, sp=sp: self._priority(m, sp.value()))
            self.list.setCellWidget(i, 2, sp)
        self.list.blockSignals(False)
        self._conflicts()

    def _toggle(self, m, on):
        try:
            m.set_key("enabled", on)
        except (OSError, ValueError) as e:
            QMessageBox.warning(self, "Couldn't change", str(e))
        it = self.list.item(self.mods.index(m), 1)
        it.setForeground(QBrush(QColor(140, 140, 140)) if not on else self.list.palette().text())
        self._conflicts()
        self._refresh_editors_others()

    def _priority(self, m, value):
        if value == m.priority:
            return
        m.set_key("priority", value)
        keep = self.mod
        self.mods.sort(key=lambda x: x.priority)
        self._fill_list()
        if keep in self.mods:
            self.list.blockSignals(True)
            self.list.selectRow(self.mods.index(keep))
            self.list.blockSignals(False)

    def _conflicts(self):
        """Things two enabled mods both change (the higher priority wins)."""
        seen, out = {}, []
        for m in self.mods:
            if not m.enabled or m.error:
                continue
            d = m.doc
            keys = [("item", k) for k in d.get("items", {})] + [("recipe", k) for k in d.get("recipes", {})]
            keys += [("crop", k) for k in d.get("crops", {})]
            for shop, rules in (d.get("shops") or {}).items():
                for kind in ("edit", "remove"):
                    for r in rules.get(kind, []):
                        keys.append(("shop entry", f"{shop}: {r.get('match')}"))
            for fname, msgs in (d.get("messages") or {}).items():
                keys += [("message", f"{fname} {k}") for k in msgs]
            for k in keys:
                other = seen.setdefault(k, m.name)
                if other != m.name:
                    out.append(f"{other} and {m.name} both change {k[0]} {k[1]}")
        self.conflicts.setText(("<b>Overlaps</b> (the later mod wins):<br>" + "<br>".join(out[:8])
                                + (f"<br>… and {len(out) - 8} more" if len(out) > 8 else "")) if out else "")

    def _mod_picked(self):
        sel = self.list.selectionModel().selectedRows()
        m = self.mods[sel[0].row()] if sel else None
        if m is self.mod:
            return
        if not self.confirm_discard():
            # go back to the mod being edited
            self.list.blockSignals(True)
            if self.mod in self.mods:
                self.list.selectRow(self.mods.index(self.mod))
            self.list.blockSignals(False)
            return
        if m is not None:
            m.reload()
        self._show_mod(m)

    def _show_mod(self, m):
        self.mod = m
        self.overview.set_mod(m)
        self.mod_settings.set_mod(m, self.mods)
        if self.data is not None:
            self.data.set_mods(self.mods, m)
            from .widgets import refresh_shared
            refresh_shared(self.data)
            if self.recipes is not None:
                self.recipes.d_dish.refresh_names()
        self._set_editors_mod()
        self.set_dirty(False)

    def _set_editors_mod(self):
        """Each editor gets the mod; one whose sections use the mod's settings gets it read-only."""
        m, shown = self.mod, None
        for attr, secs in EDITOR_SECTIONS.items():
            ed = getattr(self, attr)
            if ed is None or self.data is None:
                continue
            locked = m is not None and not m.error and bool(references({s: m.doc.get(s) for s in secs if s in m.doc}))
            if locked:
                shown = shown or ShownMod(m)
                ed.set_mod(shown, [shown if x is m else x for x in self.mods])
                ed.setEnabled(False)
            else:
                ed.set_mod(m, self.mods)
            i = self.tabs.indexOf(self.pages[ed])
            label = self.tab_labels.get(ed, self.tabs.tabText(i))
            self.tabs.setTabText(i, label + " (uses settings)" if locked else label)
            self.tabs.setTabToolTip(i, "This mod's " + label.lower() + " use its settings, so they're shown with "
                                    "your choices (Mod settings tab) and can't be changed here: edit them in the "
                                    "mod.json." if locked else "")

    def _tab_changed(self, _i):
        """Names changed in the item editor show in the shop and recipe editors."""
        w = self.tabs.currentWidget()
        w = w.widget() if isinstance(w, QScrollArea) else w
        if self.data is not None:
            from .widgets import refresh_shared
            refresh_shared(self.data)
        if w is self.crops and self.crops is not None:
            self.crops._fill()
        if w is self.fishing and self.fishing is not None and not self.fishing.is_dirty():
            self.fishing.refresh_names()
        if w is self.appraisal and self.appraisal is not None:
            self.appraisal._fill(max(self.appraisal.rows.currentRow(), 0))
        if w is self.recipes and self.recipes is not None:
            self.recipes.d_dish.refresh_names()
            for r in self.recipes.doc["recipes"]:
                self.recipes._fill_row(r["index"], r)
            self.recipes._apply_filter()

    def _refresh_editors_others(self):
        if self.mod is not None and not self._dirty:
            self._set_editors_mod()

    # ---- saving
    def set_dirty(self, on):
        self._dirty = on
        self.a_save.setEnabled(on)
        title = "Animal Parade Mod Manager"
        if self.mod is not None:
            title = f"{self.mod.name}{' *' if on else ''} — {title}"
        self.setWindowTitle(title)

    def save(self):
        if self.mod is None or not self._dirty:
            return True
        self.overview.store()
        for ed in self.editors():
            if ed.is_dirty() and not ed.save():
                return False
        # after the editors: a renamed setting's uses are renamed in the sections they put back
        relock = self.mod_settings.is_dirty()
        if relock and not self.mod_settings.save():
            return False
        self.mod.save()
        if relock or any(getattr(ed, "touched_other", False) for ed in self.editors()):
            self._set_editors_mod()
        self.set_dirty(False)
        self.overview.set_mod(self.mod)
        i = self.mods.index(self.mod)
        self.list.item(i, 1).setText(self.mod.name)
        self._conflicts()
        self.status.showMessage(f"Saved {self.mod.file}", 5000)
        return True

    def confirm_discard(self):
        if not self._dirty:
            return True
        r = QMessageBox.question(self, "Unsaved changes", f"Save the changes to {self.mod.name}?",
                                 QMessageBox.Save | QMessageBox.Discard | QMessageBox.Cancel)
        if r == QMessageBox.Save:
            return self.save()
        if r == QMessageBox.Discard:
            self.set_dirty(False)
            for ed in self.editors():
                ed._set_dirty(False)
            self.mod_settings._set_dirty(False)
            return True
        return False

    def closeEvent(self, ev):
        if self.confirm_discard():
            if self.textures is not None:
                self.textures.stop()
            ev.accept()
        else:
            ev.ignore()

    # ---- actions
    def new_mod(self):
        if not self.confirm_discard():
            return
        dlg = NewModDialog(self)
        if dlg.exec() != QDialog.Accepted:
            return
        folder = dlg.folder.text().strip()
        if not dlg.name.text().strip() or not folder:
            return
        try:
            m = modfile.new_mod(self.env.mods, folder, dlg.name.text().strip(), dlg.desc.toPlainText().strip())
        except OSError as e:
            QMessageBox.warning(self, "Couldn't make the mod", str(e))
            return
        self.mod = m
        self.reload()

    def install_mod(self):
        if not self.confirm_discard():
            return
        path, _ = QFileDialog.getOpenFileName(self, "Install a mod", str(Path.home()), "Mods (*.zip)")
        if not path:
            return
        try:
            found = modfile.zip_mods(path)
            there = [f for f in found if (Path(self.env.mods) / f).exists()]
            if there and QMessageBox.question(
                    self, "Install a mod", f"You already have {', '.join(there)}. Replace it with the one in the zip?\n\n"
                    f"Your copy is kept, in {Path(self.env.mods).name}-replaced beside the mods folder."
                    ) != QMessageBox.Yes:
                return
            folders = modfile.install_zip(path, self.env.mods)
        except (OSError, ValueError, RuntimeError, NotImplementedError, zipfile.BadZipFile) as e:
            QMessageBox.warning(self, "Couldn't install", f"{Path(path).name} couldn't be installed: {e}")
            return
        self._show_folder(folders[0])
        off = [m.name for m in self.mods if m.folder.name in folders and not m.enabled]
        self.status.showMessage(f"Installed {', '.join(folders)}" + (" (off: tick it to switch it on)" if off else ""), 10000)

    def _examples_menu(self, tb):
        """The examples that come with the tool, to copy into the mods folder and change."""
        folder = envmod.HERE / "examples"
        if not self.standalone or not folder.is_dir():
            return
        menu = QMenu(self)
        for m in modfile.list_mods(folder):
            a = menu.addAction(m.name, lambda m=m: self._add_example(m))
            a.setToolTip(m.doc.get("description", ""))
        menu.setToolTipsVisible(True)
        b = QToolButton()
        b.setText("Add an example")
        b.setToolTip("Copy one of the example mods into your mods, to try and to change")
        b.setPopupMode(QToolButton.InstantPopup)
        b.setMenu(menu)
        tb.insertWidget(self.a_save, b)

    def _add_example(self, example):
        if not self.confirm_discard():
            return
        dst = Path(self.env.mods) / example.folder.name
        if dst.exists():
            QMessageBox.information(self, "Add an example", f"{example.name} is already in your mods.")
        else:
            try:
                shutil.copytree(example.folder, dst)
                modfile.Mod(dst).set_key("enabled", True)
            except (OSError, ValueError) as e:
                QMessageBox.warning(self, "Couldn't add the example", str(e))
                return
        self._show_folder(dst.name)

    def _show_folder(self, name):
        """Reads the mods again and picks the one in that folder."""
        self.mod = None
        self.reload()
        rows = [i for i, m in enumerate(self.mods) if m.folder.name == name]
        if rows:
            self.list.selectRow(rows[0])

    def build(self):
        self._build(play=False)

    def _build(self, play):
        if self._dirty and not self.save():
            return
        problems = self.env.problems()
        if self.standalone and not problems and not self.mods:
            problems = ["There are no mods yet. Use New mod…, Install mod… or Add an example."]
        if problems:
            QMessageBox.warning(self, "Can't build", "\n".join(problems))
            return
        if self.proc is not None:
            return
        self.play_after = play
        self.log.clear()
        args = [self.env.builder, "build", self.env.game_files, self.env.mods, "--dolphin", self.env.dolphin]
        if not self.standalone:
            self.log.appendPlainText("$ python3 " + " ".join(args) + "\n")
        self.proc = QProcess(self)
        environment = QProcessEnvironment.systemEnvironment()
        environment.insert("PYTHONUTF8", "1")   # (names in any language, on Windows too)
        self.proc.setProcessEnvironment(environment)
        self.proc.setProcessChannelMode(QProcess.MergedChannels)
        self.proc.readyReadStandardOutput.connect(self._build_output)
        self.proc.finished.connect(self._build_done)
        self.a_build.setEnabled(False)
        self.a_play.setEnabled(False)
        self.status.showMessage("Building…")
        self.proc.start(sys.executable or "python3", args)

    def _build_output(self):
        self.log.moveCursor(QTextCursor.End)
        self.log.insertPlainText(bytes(self.proc.readAllStandardOutput()).decode("utf-8", "replace"))
        self.log.ensureCursorVisible()

    def _build_done(self, code, _status):
        self._build_output()
        ok = code == 0
        built = ("\nBuilt. Press Play in Dolphin to play with these mods." if self.standalone
                 else "\nBuilt. Start the game to play with these mods.")
        self.log.appendPlainText(built if ok
                                 else f"\nThe build failed (exit code {code}); see the message above.")
        self.status.showMessage("Build finished" if ok else "Build failed", 8000)
        self.a_build.setEnabled(True)
        self.a_play.setEnabled(True)
        self.proc = None
        # (the build records numbers it picked in allocations.json, and touches nothing else here)
        if ok and self.play_after:
            self._start_dolphin()
        self.play_after = False

    def _start_dolphin(self):
        env = self.env
        image = env.disc_image if env.disc_image and Path(env.disc_image).is_file() else str(Path(env.game_files).parent)
        start = dolphin.write_start_file(envmod.data_folder() / "Animal Parade with mods.json", image, env.dolphin)
        cmd = dolphin.play_command(env.dolphin_program, start)
        where = str(Path.home()) if dolphin.is_flatpak(env.dolphin_program) else str(Path(cmd[0]).parent)
        ok, _ = QProcess.startDetached(cmd[0], cmd[1:], where)
        self.status.showMessage("Starting the game in Dolphin…" if ok else "Couldn't start Dolphin", 8000)

    def play(self):
        if self.standalone:
            if not dolphin.program_exists(self.env.dolphin_program):
                QMessageBox.information(self, "Dolphin not found", "Choose Dolphin's program in Settings first.")
                return
            self._build(play=True)
            return
        if self._dirty and not self.save():
            return
        exe = self.env.game_binary
        if not exe or not Path(exe).is_file():
            QMessageBox.information(self, "Game not found", "Set the game program in Settings.")
            return
        disc = str(Path(self.env.game_files).parent)
        args = [disc] + ([self.env.game_config] if self.env.game_config else [])
        ok, _ = QProcess.startDetached(exe, args, str(Path(exe).parent))
        self.status.showMessage("Started the game" if ok else "Couldn't start the game", 5000)

    def settings(self):
        if self.standalone:
            from .standalone import SetupDialog
            if not self.confirm_discard() or SetupDialog(self.env, self).exec() != QDialog.Accepted:
                return
        else:
            dlg = SettingsDialog(self.env, self)
            if dlg.exec() != QDialog.Accepted:
                return
            if not self.confirm_discard():
                return
            dlg.apply()
        self._load_data()
        self.mod = None
        self.reload()


def window_icon():
    """The program's icon in the usual sizes (each made smoothly from the big picture)."""
    icon, big = QIcon(), QPixmap(str(Path(__file__).with_name("icon.png")))
    if not big.isNull():
        for size in (16, 24, 32, 48, 64, 128, 256):
            icon.addPixmap(big.scaled(size, size, Qt.KeepAspectRatio, Qt.SmoothTransformation))
    return icon


def show_error(kind, error, trace):
    """Unexpected errors in a button's or a list's code: shown, or it looks as if nothing happened."""
    sys.__excepthook__(kind, error, trace)
    app = QApplication.instance()
    if app is None or QThread.currentThread() != app.thread() or getattr(show_error, "open", False):
        return
    show_error.open = True
    try:
        box = QMessageBox(QMessageBox.Warning, "Something went wrong", "That didn't work because of a mistake in the Mod "
                          "Manager. What you've changed so far is still here, and you can save it.\n\n"
                          f"{kind.__name__}: {error}", QMessageBox.Ok, app.activeWindow())
        box.setDetailedText("".join(traceback.format_exception(kind, error, trace)))
        box.exec()
    finally:
        show_error.open = False


def main():
    if sys.platform == "win32":   # (else the taskbar counts the window as Python's, with Python's icon)
        import ctypes
        ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID("appectedies.AnimalParadeModManager")
    app = QApplication(sys.argv)
    app.setApplicationName("Animal Parade Mod Manager")
    if envmod.STANDALONE:
        app.setDesktopFileName("animal-parade-mod-manager")   # (its .desktop file, when it's installed)
    app.setWindowIcon(window_icon())
    sys.excepthook = show_error
    w = MainWindow()
    w.show()
    return app.exec()
