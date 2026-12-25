"""Clothes editor: the 470 records of menu/costume.dat (+ costume_text.dat) as the mod leaves them,
and their looks. Saving writes the mod's "clothes" entries (only what differs from the disc) and, for
recolours, "textures" entries on the record's model files (both of a player outfit's model sets; an
accessory's style is its texture number)."""

import copy
from pathlib import Path

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QBrush, QColor
from PySide6.QtWidgets import (QAbstractItemView, QCheckBox, QComboBox, QDialog, QDialogButtonBox, QFormLayout, QGroupBox, QHBoxLayout,
                               QHeaderView, QLabel, QLineEdit, QMessageBox, QPlainTextEdit, QPushButton,
                               QScrollArea, QSpinBox, QSplitter, QTableWidget, QTableWidgetItem, QVBoxLayout,
                               QWidget)

from apmod import costume_dat as C, patch
from . import env
from .model_textures import GAME_ART, TexturePanel, load_model

NAME_MAX = C.NAME_LEN // 2 - 1     # 31
DESC_MAX = C.DESC_LEN // 2 - 1     # 127
FIELDS = ["name", "description"] + list(C.FIELDS)
EDITED = QColor(220, 170, 40, 80)
KIND_FILTER = [("All clothes", None), ("Player outfits", ("kind", 0)), ("Children's outfits", ("kind", 1)),
               ("Accessories", ("tab", 0)), ("Jewellery", ("tab", 2))]
WHO_SHORT = {-1: "-", 0: "anyone", 1: "male", 2: "female", 3: "boy", 4: "girl"}


def what(e):
    if e["kind"] == 2:
        return f"accessory {e['accessory']}"
    return f"{'child ' if e['kind'] == 1 else ''}outfit {e['outfit']}"


# ---- logic (no Qt)

class State:
    def __init__(self, base_doc, mod_clothes, mod_textures, mod_name="mod", mod_accessories=None, mod_models=None):
        self.base = base_doc
        self.doc = copy.deepcopy(base_doc)
        patch.apply_clothes(self.doc, mod_clothes or {}, mod_name)
        self.textures = copy.deepcopy(mod_textures or {})
        self.accessories = copy.deepcopy(mod_accessories or {})    # the mod's "accessories" (by number)
        self.models = copy.deepcopy(mod_models or {})              # its "accessory_models"
        self.shop_adds = []                                        # (shop, entry) waiting to be saved
        self.shop_removes = set()                                  # added records removed: their shop entries go
        # records the mod adds (past the game's) or copies: compared with their source
        self.copy_from = {int(k): int(v["copy_from"]) for k, v in (mod_clothes or {}).items()
                          if isinstance(v, dict) and "copy_from" in v}

    def reference(self, i):
        src = self.copy_from.get(i)
        if src is None and i >= len(self.base["clothes"]):
            src = C.HIDDEN                 # a gap filler
        return self.base["clothes"][src if src is not None else i]

    def added(self, i):
        return i >= len(self.base["clothes"])

    def changed(self, i):
        e, ref = self.doc["clothes"][i], self.reference(i)
        out = {f for f in FIELDS if e.get(f) != ref.get(f)}
        if i in self.copy_from:
            out.add("copy_from")
        return out

    def undo(self, i):
        if self.added(i):
            src = self.copy_from.get(i, C.HIDDEN)
            self.doc["clothes"][i] = dict(copy.deepcopy(self.base["clothes"][src]), index=i)
        else:
            self.doc["clothes"][i] = copy.deepcopy(self.base["clothes"][i])
            self.copy_from.pop(i, None)

    def patch(self):
        out = {}
        for e in self.doc["clothes"]:
            i = e["index"]
            ch = self.changed(i)
            if ch:
                entry = {"copy_from": self.copy_from[i]} if i in self.copy_from else {}
                entry.update({f: e[f] for f in FIELDS if f in ch})
                out[str(i)] = entry
        return out


# ---- the editor

class ClothesEditor(QWidget):
    dirty = Signal(bool)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.files = Path(data.files)
        self.base = copy.deepcopy(data.clothes_doc())
        self.looks = data.clothes_looks()
        self.atc_files = sorted(p.name for p in (self.files / "cg/3d/atc").glob("ATC*.cmp"))
        self.atc_base = C.atc_define((self.files / "param/atc/atc_define.dat").read_bytes())
        self.touched_other = False   # saving added shop entries: the window reloads the other editors
        self.state = State(self.base, {}, {})
        self.error = ""
        self._dirty = self._loading = False
        self._models = {}

        top = QHBoxLayout()
        self.filter = QLineEdit()
        self.filter.setPlaceholderText("Filter by name, description or number")
        self.filter.textChanged.connect(self._apply_filter)
        self.kind_filter = QComboBox()
        for label, key in KIND_FILTER:
            self.kind_filter.addItem(label, key)
        self.kind_filter.currentIndexChanged.connect(self._apply_filter)
        self.who_filter = QComboBox()
        self.who_filter.addItem("Anyone wearing", None)
        for w in (1, 2, 3, 4, 0):
            self.who_filter.addItem(C.WHO[w].capitalize(), w)
        self.who_filter.currentIndexChanged.connect(self._apply_filter)
        self.only_changed = QCheckBox("Only this mod's")
        self.only_changed.toggled.connect(self._apply_filter)
        top.addWidget(self.filter, 1)
        top.addWidget(self.kind_filter)
        top.addWidget(self.who_filter)
        top.addWidget(self.only_changed)

        self.table = QTableWidget(0, 6)
        self.table.setHorizontalHeaderLabels(["No.", "Name", "Who", "What", "Value", "Look"])
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SingleSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.verticalHeader().setVisible(False)
        h = self.table.horizontalHeader()
        h.setSectionResizeMode(1, QHeaderView.Stretch)
        for c in (0, 2, 3, 4, 5):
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
        self.d_value = QSpinBox()
        self.d_value.setRange(0, 32767)
        self.d_value.setSuffix(" G")
        self.d_value.setToolTip("The value shown in the wardrobe, also added up over everything worn. "
                                "The shops charge their own price (Shops tab).")
        self.d_tab = QComboBox()
        for t, label in C.TABS.items():
            self.d_tab.addItem(f"{label}" if t >= 0 else "not listed", t)
        form.addRow(self.d_head)
        form.addRow("Name", self.d_name)
        dbox = QWidget()
        dv = QVBoxLayout(dbox)
        dv.setContentsMargins(0, 0, 0, 0)
        dv.setSpacing(2)
        dv.addWidget(self.d_desc)
        dv.addWidget(self.d_desc_count)
        form.addRow("Description", dbox)
        form.addRow("Value", self.d_value)
        form.addRow("Wardrobe tab", self.d_tab)
        self.adv_toggle = QCheckBox("Show advanced fields")
        adv = QWidget()
        af = QFormLayout(adv)
        af.setContentsMargins(0, 0, 0, 0)
        self.d_adv = {}
        for f, lo, hi, tip in [("kind", 0, 2, "0 a player's outfit, 1 a child's outfit, 2 an accessory"),
                               ("who", -1, 4, "1 male player, 2 female player, 3 boy, 4 girl, 0 anyone"),
                               ("outfit", 0, 26, "Outfits: the outfit number (picks the model)"),
                               ("accessory", -1, 383, "Accessories: the accessory number (picks model and style)"),
                               ("part", -1, 9, "Accessories: where it is worn"),
                               ("item", -1, 1499, "Jewellery: the item it is made from")]:
            sp = QSpinBox()
            sp.setRange(lo, hi)
            sp.setToolTip(tip)
            sp.valueChanged.connect(lambda v, f=f: self._edit(f, v))
            af.addRow(f, sp)
            self.d_adv[f] = sp
        adv.setVisible(False)
        self.adv_toggle.toggled.connect(adv.setVisible)
        form.addRow("", self.adv_toggle)
        form.addRow(adv)
        row = QHBoxLayout()
        self.b_undo = QPushButton("Undo changes to this record")
        self.b_undo.clicked.connect(self._undo)
        row.addWidget(self.b_undo)
        row.addStretch(1)
        form.addRow(row)
        row2 = QHBoxLayout()
        self.b_new = QPushButton("New accessory from this one…" + (" (port only)" if env.STANDALONE else ""))
        self.b_new.setToolTip("Make a new accessory (its own model, to recolour) from this one, for the wearers you "
                              "pick; it needs the native port to be remembered")
        self.b_new.clicked.connect(self._new_accessory)
        self.b_remove = QPushButton("Remove this added record")
        self.b_remove.clicked.connect(self._remove_added)
        row2.addWidget(self.b_new)
        row2.addWidget(self.b_remove)
        row2.addStretch(1)
        form.addRow(row2)
        self.d_name.textEdited.connect(lambda t: self._edit("name", t))
        self.d_desc.textChanged.connect(self._desc_changed)
        self.d_value.valueChanged.connect(lambda v: self._edit("value", v))
        self.d_tab.currentIndexChanged.connect(lambda: self._edit("tab", self.d_tab.currentData()))

        # the look
        lbox = QGroupBox("Look")
        ll = QVBoxLayout(lbox)
        self.look_head = QLabel()
        self.look_head.setWordWrap(True)
        ll.addWidget(self.look_head)
        self.panel = TexturePanel()
        self.panel.changed.connect(self._textures_changed)
        ll.addWidget(self.panel, 1)
        art = QLabel(GAME_ART)
        art.setWordWrap(True)
        ll.addWidget(art)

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
        dl.addWidget(scroll, 2)
        dl.addWidget(lbox, 3)
        self.details = det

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

    # ---- loading
    def set_mod(self, mod, all_mods=()):
        self.mod = mod
        self.setEnabled(mod is not None and not mod.error)
        self.error = ""
        doc = mod.doc if mod else {}
        try:
            self.state = State(self.base, doc.get("clothes") or {}, doc.get("textures") or {},
                               mod.name if mod else "mod", doc.get("accessories"), doc.get("accessory_models"))
        except (patch.PatchError, ValueError, TypeError) as e:
            self.state, self.error = State(self.base, {}, {}), str(e)
        others = [m.name for m in all_mods if m is not mod and m.enabled and m.doc.get("clothes")]
        note = ("Also changing clothes: " + ", ".join(others) + " (the higher priority wins).") if others else ""
        if self.error:
            note = f"This mod's clothes don't apply: {self.error}"
        self.note.setText(note)
        self.touched_other = False
        self._fill()
        self._set_dirty(False)

    # ---- looks
    def accessory(self, n, depth=0):
        """[model, attach, variant, flag] of accessory n with the mod's changes (model may be a name)."""
        ch = self.state.accessories.get(str(n))
        base = list(self.atc_base[n]) if 0 <= n < len(self.atc_base) else None
        if ch is None or depth > 8:
            return base
        src = ch.get("copy_from")
        d = self.accessory(int(src), depth + 1) if src is not None else base
        if d is None:
            return None
        d = list(d)
        for k, f in enumerate(("model", "attach", "variant", "flag")):
            if f in ch:
                d[k] = ch[f]
        return d

    def model_source(self, name):
        """The game file an accessory model of this mod copies."""
        src = self.state.models.get(name, {}).get("copy_from")
        if isinstance(src, int):
            a = self.accessory(src)
            return f"cg/3d/atc/{self.atc_files[a[0]]}" if a and isinstance(a[0], int) else None
        return f"cg/3d/atc/{str(src).upper()}.cmp" if src else None

    def look(self, i):
        """[(kind, key, model file, style)]: kind "file" (textures go in "textures" under that file) or
        "model" (an accessory model of this mod: textures go in its own entry)."""
        e = self.state.doc["clothes"][i]
        if e["kind"] == 2 and e["accessory"] >= 0:
            a = self.accessory(e["accessory"])
            if a is None:
                return []
            model, variant = a[0], a[2]
            if isinstance(model, str):
                rel = self.model_source(model)
                return [("model", model, rel, variant)] if rel else []
            if 0 <= model < len(self.atc_files):
                rel = f"cg/3d/atc/{self.atc_files[model]}"
                return [("file", rel, rel, variant)]
            return []
        return [("file", f, f, v) for f, v in self.looks.get(i, [])]

    def _target_textures(self, t):
        return self.state.models.get(t[1], {}).get("textures") if t[0] == "model" else self.state.textures.get(t[1])

    def _recoloured(self, i):
        return any(self._target_textures(t) for t in self.look(i) if t[2].endswith(".cmp"))

    def _fill(self):
        self._loading = True
        n = len(self.state.doc["clothes"])
        self.table.setRowCount(n)
        for i in range(n):
            self._fill_row(i)
        self._loading = False
        self._apply_filter()
        self._row_picked()

    def _fill_row(self, i):
        e = self.state.doc["clothes"][i]
        ch = self.state.changed(i)
        look = ", ".join((t[1] + " (mod)" if t[0] == "model" else Path(t[2]).stem) + (f" #{t[3]}" if t[3] is not None else "")
                         for t in self.look(i))
        cells = [str(i), e["name"], WHO_SHORT.get(e["who"], str(e["who"])), what(e), f"{e['value']:,} G", look]
        cols = {1: {"name", "description"}, 4: {"value"}}
        for c, text in enumerate(cells):
            cell = QTableWidgetItem(text)
            if c in (0, 4):
                cell.setTextAlignment(Qt.AlignRight | Qt.AlignVCenter)
            if cols.get(c, set()) & ch or (c == 1 and ch - {"name", "description", "value"}) \
                    or (c == 5 and self._recoloured(i)):
                cell.setBackground(EDITED)
            if e["tab"] == -1:
                cell.setForeground(QBrush(QColor(140, 140, 140)))
            self.table.setItem(i, c, cell)

    def _apply_filter(self):
        t = self.filter.text().lower()
        kind = self.kind_filter.currentData()
        who = self.who_filter.currentData()
        only = self.only_changed.isChecked()
        for i, e in enumerate(self.state.doc["clothes"]):
            show = (kind is None or e[kind[0]] == kind[1]) and (who is None or e["who"] == who)
            if show and only:
                show = bool(self.state.changed(i)) or self._recoloured(i)
            if show and t:
                show = t == str(i) or t in e["name"].lower() or t in e["description"].lower()
            self.table.setRowHidden(i, not show)

    # ---- editing
    def current(self):
        sel = self.table.selectionModel().selectedRows() if self.table.selectionModel() else []
        return sel[0].row() if sel else None

    def _model(self, rel):
        if rel not in self._models:
            self._models[rel] = load_model(self.files / rel)
        return self._models[rel]

    def _row_picked(self):
        i = self.current()
        self._loading = True
        self.details.setEnabled(i is not None)
        if i is not None:
            e = self.state.doc["clothes"][i]
            extra = ""
            if self.state.added(i):
                extra = (" — <b>added by this mod</b> (past the game's records: owning it needs the native port, "
                         "which keeps it in a file beside the save)")
            self.d_head.setText(f"<b>Clothes {i}</b> — {C.label(e)}{extra}")
            self.d_name.setText(e["name"])
            self.d_desc.setPlainText(e["description"])
            self._desc_count(e["description"])
            self.d_value.setValue(max(0, e["value"]))
            self.d_tab.setCurrentIndex(max(0, self.d_tab.findData(e["tab"])))
            for f, sp in self.d_adv.items():
                sp.setValue(e[f])
            self.b_undo.setEnabled(bool(self.state.changed(i)))
            self.b_new.setEnabled(e["kind"] == 2 and e["who"] in (1, 2, 3, 4) and e["item"] < 0)
            self.b_remove.setEnabled(self.state.added(i))
            self._show_look(i)
        self._loading = False

    def _show_look(self, i):
        look = self.look(i)
        folder = self.mod.folder if self.mod is not None else "."
        models = [t for t in look if t[2].endswith(".cmp")]
        if not models:
            self.look_head.setText("Children's outfits are texture sets (" + ", ".join(Path(t[2]).name for t in look)
                                   + ") in a format apmod can't change yet." if look else "No look found.")
            self.panel.set_model([], [], {}, folder)
            self.panel.setEnabled(False)
            return
        self.panel.setEnabled(self.mod is not None)
        kind, key, first, variant = models[0]
        images, names = self._model(first)
        labels = {}
        if kind == "model":
            if variant is not None:
                labels[variant] = "this one's style"
            head = (f"This mod's accessory model <b>{key}</b> (a copy of {Path(first).name}), style {variant}: "
                    f"change texture {variant} to recolour it. The game's own {Path(first).name} stays as it is.")
        elif variant is not None:
            looks = {k: self.look(k) for k in range(len(self.state.doc["clothes"]))}
            sharing = [k for k, v in looks.items() if v and v[0][0] == "file" and v[0][2] == first
                       and v[0][3] == variant and k != i]
            labels[variant] = "this one's style" + (f", also records {', '.join(map(str, sharing))}" if sharing else "")
            others = {}
            for k, v in looks.items():
                if v and v[0][0] == "file" and v[0][2] == first and v[0][3] != variant:
                    others.setdefault(v[0][3], []).append(self.state.doc["clothes"][k]["name"])
            for v, who in others.items():
                labels[v] = "style of " + ", ".join(sorted(set(who)))
            head = (f"{Path(first).name}, style {variant}: change texture {variant} to recolour this one only "
                    "(the model's other textures are its other colours). To keep the original too, use "
                    "\"New accessory from this one\".")
        else:
            head = ("Outfit model " + " and ".join(Path(t[2]).name for t in models)
                    + (" (the second is the second model set; both are changed together)" if len(models) > 1 else "")
                    + ". T_Body holds the clothes, face and skin together: keep the face and skin as they are.")
        self.look_head.setText(head)
        self.panel.set_model(images, names, self._by_name(models[0]), folder, labels)
        if variant is not None and variant < len(images):
            self.panel.table.selectRow(variant)

    def _by_name(self, t):
        """A target's texture entries, numbers ("0") turned into that texture's name."""
        _, names = self._model(t[2])
        out = {}
        for k, v in (self._target_textures(t) or {}).items():
            out[names[int(k)] if k.isdigit() and int(k) < len(names) else k] = v
        return out

    def _textures_changed(self):
        i = self.current()
        if i is None or self._loading:
            return
        models = [t for t in self.look(i) if t[2].endswith(".cmp")]
        if not models:
            return
        chosen = self.panel.value()                      # {texture name in the first model: png}
        _, first_names = self._model(models[0][2])
        for t in models:
            _, names = self._model(t[2])
            mine = {}
            for name, png in chosen.items():
                k = first_names.index(name) if name in first_names else None
                if k is not None and k < len(names):
                    mine[names[k]] = png                 # the same texture number in the other set
            other = {n: v for n, v in self._by_name(t).items() if n not in names}
            entry = {**other, **mine}
            if t[0] == "model":
                spec = self.state.models.setdefault(t[1], {})
                if entry:
                    spec["textures"] = entry
                else:
                    spec.pop("textures", None)
            elif entry:
                self.state.textures[t[1]] = entry
            else:
                self.state.textures.pop(t[1], None)
        keys = {(t[0], t[1]) for t in models}
        for k in range(len(self.state.doc["clothes"])):  # records sharing these
            if any((t[0], t[1]) in keys for t in self.look(k)):
                self._fill_row(k)
        self._set_dirty(True)

    def _desc_count(self, text):
        n = len(text)
        self.d_desc_count.setText(f"{n} / {DESC_MAX} characters" + (" — too long" if n > DESC_MAX else ""))
        self.d_desc_count.setStyleSheet("color: #c03030;" if n > DESC_MAX else "")

    def _desc_changed(self):
        text = self.d_desc.toPlainText()
        self._desc_count(text)
        self._edit("description", text)

    def _edit(self, field, value):
        if self._loading:
            return
        i = self.current()
        if i is None or value is None:
            return
        self.state.doc["clothes"][i][field] = value
        self.state.doc["clothes"][i].pop(f"_{field}_slot", None)
        self._fill_row(i)
        self.b_undo.setEnabled(bool(self.state.changed(i)))
        self._set_dirty(True)

    def _undo(self):
        i = self.current()
        if i is None:
            return
        self.state.undo(i)
        self._fill_row(i)
        self._row_picked()
        self._set_dirty(True)

    # ---- new accessories
    def _new_accessory(self):
        i = self.current()
        if i is None or self.mod is None:
            return
        clothes = self.state.doc["clothes"]
        src = clothes[i]
        same = [e for e in clothes if e["kind"] == 2 and e["name"] == src["name"] and e["who"] in (1, 2, 3, 4)
                and e["item"] < 0 and not self.state.added(e["index"])] or [src]
        dlg = NewAccessoryDialog(self, src, same, self._shop_entry)
        if dlg.exec() != QDialog.Accepted:
            return
        picked = dlg.picked()
        room = C.WARDROBE_MAX - len(clothes)
        if len(picked) > room:
            QMessageBox.warning(self, "No room", f"The wardrobe lists at most {C.WARDROBE_MAX} records: room for {room} more.")
            return
        name, desc, value, price = dlg.values()
        new_rows = []
        for rec in picked:
            n_acc = max([len(self.atc_base) - 1] + [int(k) for k in self.state.accessories]) + 1
            a = self.accessory(rec["accessory"])
            src_rel = (self.model_source(a[0]) if isinstance(a[0], str)
                       else f"cg/3d/atc/{self.atc_files[a[0]]}")
            slug = "".join(c if c.isalnum() else "_" for c in name.lower()).strip("_") or "accessory"
            model = f"{slug}_{WHO_SHORT[rec['who']]}"
            k = 2
            while model in self.state.models:
                model, k = f"{slug}_{WHO_SHORT[rec['who']]}_{k}", k + 1
            self.state.models[model] = {"copy_from": Path(src_rel).stem}
            self.state.accessories[str(n_acc)] = {"copy_from": rec["accessory"], "model": model}
            r = len(clothes)
            new = copy.deepcopy(rec)
            new.update(index=r, name=name, description=desc, value=value, accessory=n_acc)
            new.pop("_name_slot", None)
            new.pop("_description_slot", None)
            clothes.append(new)
            self.state.copy_from[r] = rec["index"]
            if price is not None:
                where = self._shop_entry(rec["index"])
                if where:
                    shop, tab = where
                    self.state.shop_adds.append((shop, {"copy_from": {"id": rec["index"], "tab": tab}, "id": r,
                                                        "name": name, "description": desc.split("\n")[0],
                                                        "price": price}))
            new_rows.append(r)
        self._fill()
        self.table.selectRow(new_rows[0])
        self._set_dirty(True)

    def _shop_entry(self, record):
        """(shop, tab) of the clothing shop (014, then 041) that sells a record, or None."""
        for shop in (14, 41):
            try:
                stock = self.data.shop(shop)["stock"]
            except OSError:
                continue
            for e in stock:
                if e["id"] == record:
                    return shop, e["tab"]
        return None

    def _remove_added(self):
        i = self.current()
        if i is None or not self.state.added(i):
            return
        e = self.state.doc["clothes"][i]
        clothes = self.state.patch()
        clothes.pop(str(i), None)
        acc = e["accessory"]
        uses = [x for x in self.state.doc["clothes"] if x["index"] != i and x["accessory"] == acc]
        if str(acc) in self.state.accessories and not uses:
            model = self.state.accessories.pop(str(acc)).get("model")
            if isinstance(model, str) and not any(v.get("model") == model for v in self.state.accessories.values()):
                self.state.models.pop(model, None)
        self.state.shop_adds = [(s, x) for s, x in self.state.shop_adds if x["id"] != i]
        self.state.shop_removes.add(i)
        keep = (self.state.textures, self.state.accessories, self.state.models, self.state.shop_adds,
                self.state.shop_removes)
        self.state = State(self.base, clothes, keep[0], self.mod.name, keep[1], keep[2])
        self.state.shop_adds, self.state.shop_removes = keep[3], keep[4]
        self._fill()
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
            QMessageBox.warning(self, "Can't save", "This mod's clothes don't apply, so they weren't changed:\n"
                                + self.error)
            return False
        bad = [e["index"] for e in self.state.doc["clothes"] if self.state.changed(e["index"])
               and (len(e["name"]) > NAME_MAX or len(e["description"]) > DESC_MAX)]
        if bad:
            QMessageBox.warning(self, "Too long", "These records' name or description is too long for the game: "
                                + ", ".join(map(str, bad)))
            return False
        sections = (("clothes", self.state.patch()), ("textures", self.state.textures),
                    ("accessories", dict(sorted(self.state.accessories.items(), key=lambda kv: int(kv[0])))),
                    ("accessory_models", self.state.models))
        for key, section in sections:
            if section:
                self.mod.doc[key] = section
            else:
                self.mod.doc.pop(key, None)
        if self.state.shop_removes and self.mod.doc.get("shops"):   # removed added records: not sold any more
            for rules in self.mod.doc["shops"].values():
                if isinstance(rules, dict) and isinstance(rules.get("add"), list):
                    rules["add"] = [a for a in rules["add"] if a.get("id") not in self.state.shop_removes]
                    if not rules["add"]:
                        del rules["add"]
            self.mod.doc["shops"] = {k: v for k, v in self.mod.doc["shops"].items() if v}
            if not self.mod.doc["shops"]:
                del self.mod.doc["shops"]
            self.state.shop_removes = set()
            self.touched_other = True
        if self.state.shop_adds:   # into the Shops tab's section (the window reloads it after saving)
            shops = self.mod.doc.setdefault("shops", {})
            for shop, entry in self.state.shop_adds:
                adds = shops.setdefault(str(shop), {}).setdefault("add", [])
                if not any(a.get("id") == entry["id"] and a.get("copy_from", {}).get("tab") == entry["copy_from"]["tab"]
                           for a in adds):
                    adds.append(entry)
            self.state.shop_adds = []
            self.touched_other = True
        self.mod.save()
        self._set_dirty(False)
        return True


class NewAccessoryDialog(QDialog):
    """Name, description, value, who gets one, and whether the clothing shop sells it."""

    def __init__(self, editor, src, same, shop_entry):
        super().__init__(editor)
        self.setWindowTitle("New accessory")
        form = QFormLayout(self)
        form.addRow(QLabel(f"A new accessory made from <b>{src['name']}</b>: each wearer you tick gets a copy of "
                           "its model to recolour (in the Look panel afterwards), a new accessory number and a new "
                           "clothes record. Added clothes are remembered by the native port only."))
        self.name = QLineEdit(src["name"])
        self.name.setMaxLength(NAME_MAX)
        self.desc = QPlainTextEdit(src["description"])
        self.desc.setFixedHeight(64)
        self.value = QSpinBox()
        self.value.setRange(0, 32767)
        self.value.setSuffix(" G")
        self.value.setValue(max(0, src["value"]))
        form.addRow("Name", self.name)
        form.addRow("Description", self.desc)
        form.addRow("Value", self.value)
        self.who = []
        box = QWidget()
        bl = QHBoxLayout(box)
        bl.setContentsMargins(0, 0, 0, 0)
        for rec in sorted(same, key=lambda r: r["who"]):
            cb = QCheckBox(f"{C.WHO[rec['who']]} (from {rec['index']})")
            cb.setChecked(rec["who"] in (1, 2) or rec["index"] == src["index"])
            bl.addWidget(cb)
            self.who.append((cb, rec))
        bl.addStretch(1)
        form.addRow("For", box)
        self.sell = QCheckBox("Sell it at the clothing shop, where the original is sold, for")
        self.price = QSpinBox()
        self.price.setRange(0, 9_999_999)
        self.price.setSuffix(" G")
        self.price.setValue(max(0, src["value"]))
        sold = shop_entry(src["index"]) is not None
        self.sell.setChecked(sold)
        self.sell.setEnabled(sold)
        self.price.setEnabled(sold)
        if not sold:
            self.sell.setText("(the original isn't sold at the clothing shops: add it with the Shops tab)")
        srow = QHBoxLayout()
        srow.addWidget(self.sell)
        srow.addWidget(self.price)
        srow.addStretch(1)
        form.addRow("", srow)
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(self._ok)
        bb.rejected.connect(self.reject)
        form.addRow(bb)

    def _ok(self):
        if not self.name.text().strip():
            QMessageBox.warning(self, "Name", "Give the accessory a name.")
            return
        if len(self.desc.toPlainText()) > DESC_MAX:
            QMessageBox.warning(self, "Too long", f"The description is longer than {DESC_MAX} characters.")
            return
        if not self.picked():
            QMessageBox.warning(self, "Who", "Tick at least one wearer.")
            return
        self.accept()

    def picked(self):
        return [rec for cb, rec in self.who if cb.isChecked()]

    def values(self):
        price = self.price.value() if self.sell.isChecked() and self.sell.isEnabled() else None
        return self.name.text().strip(), self.desc.toPlainText(), self.value.value(), price
