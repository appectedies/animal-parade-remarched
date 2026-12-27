"""Texture pack helper: browse the game's textures (read from your own disc, thumbnails cached
on this machine only), see which ones a mod's texture pack replaces, and add replacements under the
readable names the port reads (README: texture packs). Pack files need no build."""

import json
import os
import re
import shutil
from pathlib import Path

from PySide6.QtCore import Qt, QObject, QThread, Signal, QSize, QUrl, QSortFilterProxyModel
from PySide6.QtGui import QColor, QDesktopServices, QIcon, QImage, QPainter, QPixmap, QStandardItem, QStandardItemModel, QPen
from PySide6.QtWidgets import (QComboBox, QFileDialog, QFormLayout, QGroupBox, QHBoxLayout, QLabel, QLineEdit,
                               QListView, QMessageBox, QProgressBar, QPushButton, QSplitter, QTreeWidget,
                               QTreeWidgetItem, QVBoxLayout, QWidget)

from apmod import texnames, tpl
from . import env

CACHE = env.data_folder() / "texture-browser" if env.STANDALONE else Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache")) / "nwii-animal-parade" / "texture-browser"
INDEX_VERSION = 1
THUMB = 96
DOLPHIN = re.compile(r"tex1_(\d+x\d+)_(?:m_)?([0-9a-f]{16})_(?:([0-9a-f]{16}|\$)_)?(\d+)(_mip\d+|_arb)?$", re.I)
IMAGE_EXT = (".png", ".dds")


# ---- the game's textures

def _decode(tex):
    from PIL import Image
    fmt, w, h, data, pal, pal_fmt = tex
    return Image.fromarray(tpl.decode(fmt, data, w, h, pal, pal_fmt), "RGBA")


def index_path(files):
    key = re.sub(r"[^A-Za-z0-9]+", "_", str(Path(files).resolve()))[-80:]
    return CACHE / key


class Indexer(QObject):
    """Builds {dolphin name: [readable name, w, h, format, all names]} and thumbnails, once."""
    progress = Signal(int, int)
    done = Signal(object)
    failed = Signal(str)

    def __init__(self, files):
        super().__init__()
        self.files = Path(files)
        self.stopped = False

    def run(self):
        try:
            folder = index_path(self.files)
            (folder / "thumbs").mkdir(parents=True, exist_ok=True)
            groups = texnames.by_dolphin_name(self.files, lambda: self.stopped)
            index = {}
            total = len(groups)
            for n, (dname, (best, names, tex)) in enumerate(sorted(groups.items(), key=lambda kv: kv[1][0])):
                if self.stopped:
                    return
                fmt, w, h = tex[0], tex[1], tex[2]
                index[dname] = [best, w, h, fmt, names]
                thumb = folder / "thumbs" / f"{dname}.png"
                if not thumb.exists():
                    try:
                        im = _decode(tex)
                        im.thumbnail((THUMB, THUMB))
                        im.save(thumb)
                    except Exception:
                        pass
                if n % 100 == 0:
                    self.progress.emit(n, total)
            (folder / "index.json").write_text(json.dumps({"version": INDEX_VERSION, "textures": index}),
                                               encoding="utf-8")
            self.done.emit(index)
        except InterruptedError:
            pass   # the window is closing
        except (Exception, SystemExit) as e:   # shown in the tab (an exit from this thread would crash the program)
            self.failed.emit(str(e))


def load_index(files):
    p = index_path(files) / "index.json"
    try:
        doc = json.loads(p.read_text(encoding="utf-8"))
        if doc.get("version") == INDEX_VERSION:
            return doc["textures"]
    except (OSError, ValueError):
        pass
    return None


def original_image(files, readable):
    """The full-size original of one texture, found again in its file."""
    files = Path(files)
    parts = readable.split("/")
    for i in range(len(parts), 0, -1):
        base = "/".join(parts[:i])
        for cand in sorted(files.glob(base + ".*")):
            if cand.suffix.lower() not in texnames.KINDS:
                continue
            out = []
            texnames._any(cand.read_bytes(), base, out)
            for name, tex in out:
                if name == readable:
                    return _decode(tex)
    return None


# ---- a pack folder

def pack_folder(mod):
    """The folder a mod's "texture_pack" points at (the first that exists), or None."""
    spec = mod.doc.get("texture_pack")
    if not spec:
        return None
    for p in [spec] if isinstance(spec, str) else spec:
        path = Path(os.path.expanduser(p))
        if not path.is_absolute():
            path = mod.folder / path
        if path.is_dir():
            return path.resolve()
    return None


def scan_pack(folder, index):
    """{dolphin name: pack file} for the game textures the pack replaces (readable or Dolphin names,
    as the port matches them)."""
    by_readable = {}
    for dname, (best, _w, _h, _f, names) in index.items():
        for n in names:
            by_readable.setdefault(n.lower(), dname)
    by_hash = {}
    for dname in index:
        wh, th, *rest = dname.split("_")
        by_hash.setdefault((wh, th, rest[-1]), []).append(dname)
    out = {}
    for dp, _dirs, fs in os.walk(folder):
        for f in fs:
            stem, ext = os.path.splitext(f)
            if ext.lower() not in IMAGE_EXT:
                continue
            path = Path(dp) / f
            m = DOLPHIN.match(stem)
            if m:
                if m[5]:
                    continue   # mip levels: the port makes its own
                wh, th, ph, fmt = m[1], m[2].lower(), (m[3] or "").lower(), m[4]
                if ph and ph != "$":
                    hits = [f"{wh}_{th}_{ph}_{fmt}"]
                else:
                    hits = by_hash.get((wh, th, fmt), [])
                for d in hits:
                    if d in index:
                        out.setdefault(d, path)
                continue
            rel = path.relative_to(folder).with_suffix("").as_posix().lower()
            d = by_readable.get(rel)
            if d:
                out[d] = path     # readable names win over Dolphin names
    return out


# ---- the tab

class TexturePackEditor(QWidget):
    dirty = Signal(bool)     # (never set: pack files are written at once)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.files = data.files
        self.index = load_index(self.files)
        self.pack = None
        self.replaced = {}
        self.thread = None

        top = QHBoxLayout()
        self.pack_label = QLabel()
        self.pack_label.setWordWrap(True)
        top.addWidget(self.pack_label, 1)
        self.b_make = QPushButton("Give this mod a texture pack folder")
        self.b_make.clicked.connect(self._make_pack)
        self.b_open = QPushButton("Open pack folder")
        self.b_open.clicked.connect(lambda: self.pack and QDesktopServices.openUrl(QUrl.fromLocalFile(str(self.pack))))
        self.b_rescan = QPushButton("Rescan")
        self.b_rescan.setToolTip("Look at the pack folder again (after changing files there yourself)")
        self.b_rescan.clicked.connect(self._rescan)
        for b in (self.b_make, self.b_open, self.b_rescan):
            top.addWidget(b)

        self.progress = QProgressBar()
        self.progress.setVisible(False)
        self.status = QLabel()
        self.status.setWordWrap(True)

        # folders
        self.tree = QTreeWidget()
        self.tree.setHeaderLabels(["Folder", "Replaced"])
        self.tree.setColumnWidth(0, 230)
        self.tree.currentItemChanged.connect(lambda *_: self._apply_filter())

        # thumbnails
        mid = QWidget()
        ml = QVBoxLayout(mid)
        ml.setContentsMargins(0, 0, 0, 0)
        row = QHBoxLayout()
        self.search = QLineEdit()
        self.search.setPlaceholderText("Search names (e.g. T_flower, FLD011, 256x256)")
        self.search.textChanged.connect(self._apply_filter)
        self.show_kind = QComboBox()
        for label, key in (("All textures", None), ("Replaced by the pack", "yes"), ("Not replaced yet", "no")):
            self.show_kind.addItem(label, key)
        self.show_kind.currentIndexChanged.connect(self._apply_filter)
        row.addWidget(self.search, 1)
        row.addWidget(self.show_kind)
        ml.addLayout(row)
        self.model = QStandardItemModel(self)
        self.proxy = QSortFilterProxyModel(self)
        self.proxy.setSourceModel(self.model)
        self.view = QListView()
        self.view.setViewMode(QListView.IconMode)
        self.view.setResizeMode(QListView.Adjust)
        self.view.setUniformItemSizes(True)
        self.view.setIconSize(QSize(THUMB, THUMB))
        self.view.setGridSize(QSize(THUMB + 34, THUMB + 34))
        self.view.setModel(self.proxy)
        self.view.setLayoutMode(QListView.Batched)
        self.view.setBatchSize(300)
        self.view.selectionModel().currentChanged.connect(lambda *_: self._picked())
        ml.addWidget(self.view, 1)
        self.count = QLabel()
        ml.addWidget(self.count)
        row = QHBoxLayout()
        self.b_export_folder = QPushButton("Export this folder's originals…")
        self.b_export_folder.setToolTip("Save every texture in the selected folder as PNG, under its readable "
                                        "name, to edit them in bulk")
        self.b_export_folder.clicked.connect(self._export_folder)
        self.b_import = QPushButton("Import edited PNGs…")
        self.b_import.setToolTip("Copy PNGs from a folder laid out by readable names (as exported) into the pack")
        self.b_import.clicked.connect(self._import_folder)
        row.addWidget(self.b_export_folder)
        row.addWidget(self.b_import)
        row.addStretch(1)
        ml.addLayout(row)

        # details
        det = QWidget()
        det.setAcceptDrops(True)
        det.dragEnterEvent = self._drag_enter
        det.dropEvent = self._drop
        dl = QVBoxLayout(det)
        dl.setContentsMargins(0, 0, 0, 0)
        self.d_name = QLabel()
        self.d_name.setWordWrap(True)
        self.d_name.setTextInteractionFlags(Qt.TextSelectableByMouse)
        dl.addWidget(self.d_name)
        pics = QHBoxLayout()
        g1, g2 = QGroupBox("Game"), QGroupBox("Pack")
        self.d_orig, self.d_new = QLabel(), QLabel()
        for g, lab in ((g1, self.d_orig), (g2, self.d_new)):
            lab.setAlignment(Qt.AlignCenter)
            lab.setMinimumSize(200, 200)
            lab.setStyleSheet("background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #8a8a8a, stop:1 #6e6e6e);")
            QVBoxLayout(g).addWidget(lab)
            pics.addWidget(g)
        dl.addLayout(pics)
        self.d_info = QLabel()
        self.d_info.setWordWrap(True)
        self.d_info.setTextInteractionFlags(Qt.TextSelectableByMouse)
        dl.addWidget(self.d_info)
        bl = QHBoxLayout()
        self.b_save = QPushButton("Save original as PNG…")
        self.b_save.clicked.connect(self._save_original)
        self.b_replace = QPushButton("Replace with a PNG…")
        self.b_replace.clicked.connect(self._replace)
        self.b_remove = QPushButton("Remove replacement")
        self.b_remove.clicked.connect(self._remove)
        self.b_show = QPushButton("Show file")
        self.b_show.clicked.connect(lambda: self._cur_file() and QDesktopServices.openUrl(
            QUrl.fromLocalFile(str(self._cur_file().parent))))
        for b in (self.b_save, self.b_replace, self.b_remove, self.b_show):
            bl.addWidget(b)
        bl.addStretch(1)
        dl.addLayout(bl)
        hint = QLabel("You can also drop a PNG onto this side to use it. Replacements can be any size (HD); "
                      "keep the original's shape. The game reads pack files when it starts: no build needed.")
        hint.setWordWrap(True)
        hint.setStyleSheet("color: palette(mid);")
        dl.addWidget(hint)
        dl.addStretch(1)
        self.details = det

        split = QSplitter(Qt.Horizontal)
        split.addWidget(self.tree)
        split.addWidget(mid)
        split.addWidget(det)
        split.setSizes([280, 640, 460])
        lay = QVBoxLayout(self)
        lay.addLayout(top)
        lay.addWidget(self.progress)
        lay.addWidget(self.status)
        lay.addWidget(split, 1)
        self.setEnabled(False)
        self._icons = {}

    # ---- index
    def showEvent(self, ev):
        super().showEvent(ev)
        if self.index is None and self.thread is None:
            self._build_index()

    def _build_index(self):
        self.status.setText("Reading the game's textures and making thumbnails (once; about 20 seconds)…")
        self.progress.setVisible(True)
        self.progress.setRange(0, 0)
        self.thread = QThread(self)
        self.worker = Indexer(self.files)
        self.worker.moveToThread(self.thread)
        self.thread.started.connect(self.worker.run)
        # (methods of this widget, so Qt runs them in the window's thread: a lambda would run in the
        # reading one, and touching the window from there crashes)
        self.worker.progress.connect(self._index_progress)
        self.worker.done.connect(self._index_ready)
        self.worker.failed.connect(self._index_failed)
        self.worker.done.connect(self.thread.quit)
        self.worker.failed.connect(self.thread.quit)
        self.thread.start()

    def stop(self):
        """Ends the reading, before the window goes (Qt aborts the program over a thread still running)."""
        if self.thread is not None and self.thread.isRunning():
            self.worker.stopped = True
            self.thread.quit()
            self.thread.wait()

    def wait_index(self):
        """(tests) block until the index exists."""
        if self.index is None:
            self._build_index()
            while self.index is None and self.thread.isRunning():
                self.thread.wait(100)
                from PySide6.QtWidgets import QApplication
                QApplication.processEvents()

    def _index_progress(self, n, total):
        self.progress.setRange(0, total)
        self.progress.setValue(n)

    def _index_failed(self, why):
        self.progress.setVisible(False)
        self.status.setText(f"Couldn't read the textures: {why}")

    def _index_ready(self, index):
        self.index = index
        self.progress.setVisible(False)
        self.status.setText("")
        self._fill()

    # ---- mod
    def set_mod(self, mod, all_mods=()):
        self.mod = mod
        self.setEnabled(mod is not None and not mod.error)
        self._load_pack()

    def _load_pack(self):
        self.pack = pack_folder(self.mod) if self.mod is not None else None
        spec = self.mod.doc.get("texture_pack") if self.mod is not None else None
        self.b_make.setVisible(self.mod is not None and not spec)
        self.b_open.setEnabled(self.pack is not None)
        if self.mod is None:
            self.pack_label.setText("")
        elif self.pack is not None:
            self.pack_label.setText(f"<b>Texture pack:</b> {self.pack}")
        elif spec:
            self.pack_label.setText("<b>This mod's texture pack folder isn't there:</b> " +
                                    ", ".join([spec] if isinstance(spec, str) else spec))
        else:
            self.pack_label.setText("This mod has no texture pack. Give it one to add replacements; you can "
                                    "still browse the game's textures and save originals.")
        self._rescan()

    def _rescan(self):
        self.replaced = scan_pack(self.pack, self.index) if self.pack is not None and self.index else {}
        self._fill()

    def _make_pack(self):
        if self.mod is None:
            return
        folder = self.mod.folder / "textures"
        folder.mkdir(exist_ok=True)
        self.mod.set_key("texture_pack", "textures")
        self._load_pack()

    # ---- filling
    def _icon(self, dname):
        icon = self._icons.get(dname)
        if icon is None:
            pm = QPixmap(str(index_path(self.files) / "thumbs" / f"{dname}.png"))
            icon = QIcon(pm)
            self._icons[dname] = icon
        return icon

    def _fill(self):
        if not self.index:
            return
        cur = self.tree.currentItem().data(0, Qt.UserRole) if self.tree.currentItem() else ""
        self.tree.blockSignals(True)
        self.tree.clear()
        counts = {}
        for dname, (best, *_r) in self.index.items():
            parts = best.split("/")[:-1]
            for i in range(len(parts) + 1):
                key = "/".join(parts[:i])
                c = counts.setdefault(key, [0, 0])
                c[0] += 1
                c[1] += dname in self.replaced
        items = {}
        root = QTreeWidgetItem(self.tree, ["All textures", f"{counts[''][1]} / {counts[''][0]}"])
        root.setData(0, Qt.UserRole, "")
        items[""] = root
        for key in sorted(k for k in counts if k):
            parent = items[key.rsplit("/", 1)[0] if "/" in key else ""]
            c = counts[key]
            it = QTreeWidgetItem(parent, [key.rsplit("/", 1)[-1], f"{c[1]} / {c[0]}" if c[1] else str(c[0])])
            it.setData(0, Qt.UserRole, key)
            items[key] = it
        root.setExpanded(True)
        self.tree.setCurrentItem(items.get(cur, root))
        self.tree.blockSignals(False)

        self.model.clear()
        for dname, (best, w, h, fmt, names) in sorted(self.index.items(), key=lambda kv: kv[1][0]):
            it = QStandardItem(self._icon(dname), best.rsplit("/", 1)[-1])
            it.setData(dname, Qt.UserRole)
            it.setData(best, Qt.UserRole + 1)
            it.setToolTip(f"{best}\n{w}x{h}")
            if dname in self.replaced:
                it.setBackground(QColor(80, 170, 90, 110))
            it.setEditable(False)
            self.model.appendRow(it)
        self._apply_filter()

    def _apply_filter(self):
        if not self.index:
            return
        folder = self.tree.currentItem().data(0, Qt.UserRole) if self.tree.currentItem() else ""
        t = self.search.text().lower()
        kind = self.show_kind.currentData()
        shown = 0
        for r in range(self.model.rowCount()):
            it = self.model.item(r)
            dname, best = it.data(Qt.UserRole), it.data(Qt.UserRole + 1)
            ok = not folder or best.startswith(folder + "/")
            if ok and kind:
                ok = (dname in self.replaced) == (kind == "yes")
            if ok and t:
                ok = t in best.lower() or t in dname.lower()
            it.setData(ok, Qt.UserRole + 2)
            shown += ok
        self.proxy.setFilterRole(Qt.UserRole + 2)
        self.proxy.setFilterFixedString("true")
        self.count.setText(f"{shown} textures" + (f" in {folder}" if folder else ""))
        self._picked()

    # ---- one texture
    def current(self):
        ix = self.view.currentIndex()
        if not ix.isValid():
            return None
        src = self.proxy.mapToSource(ix)
        return self.model.item(src.row()).data(Qt.UserRole)

    def _cur_file(self):
        d = self.current()
        return self.replaced.get(d) if d else None

    def _picked(self):
        d = self.current()
        self.details.setEnabled(d is not None)
        if d is None:
            for lab in (self.d_orig, self.d_new):
                lab.clear()
            self.d_name.setText("Pick a texture.")
            self.d_info.setText("")
            return
        best, w, h, fmt, names = self.index[d]
        self.d_name.setText(f"<b>{best}</b>")
        others = [n for n in names if n != best]
        fname = tpl.FORMATS.get(fmt, (str(fmt),))[0] if isinstance(tpl.FORMATS, dict) else str(fmt)
        info = f"{w}×{h}, {fname}<br>" \
               f"Dolphin name: tex1_{d}"
        if others:
            info += f"<br>Also stored as: {', '.join(others[:4])}{'…' if len(others) > 4 else ''}"
        f = self.replaced.get(d)
        if f is not None:
            info += f"<br><b>Replaced by</b> {f.relative_to(self.pack) if self.pack else f}"
        self.d_info.setText(info)
        try:
            im = original_image(self.files, best)
        except Exception:
            im = None
        self._show(self.d_orig, im)
        if f is None:
            self.d_new.setText("not replaced")
        elif f.suffix.lower() == ".dds":
            self.d_new.setText(f"DDS file ({f.stat().st_size // 1024} KB)\n(no preview)")
        else:
            pm = QPixmap(str(f))
            self._show_pixmap(self.d_new, pm, extra=f"{pm.width()}×{pm.height()}")
        self.b_remove.setEnabled(f is not None)
        self.b_show.setEnabled(f is not None)
        self.b_replace.setEnabled(self.pack is not None)

    def _show(self, label, pil):
        if pil is None:
            label.setText("(couldn't read)")
            return
        qim = QImage(pil.tobytes(), pil.width, pil.height, 4 * pil.width, QImage.Format_RGBA8888).copy()
        self._show_pixmap(label, QPixmap.fromImage(qim))

    def _show_pixmap(self, label, pm, extra=""):
        if pm.isNull():
            label.setText("(couldn't read)")
            return
        mode = Qt.FastTransformation if pm.width() < 200 else Qt.SmoothTransformation
        label.setPixmap(pm.scaled(QSize(256, 256), Qt.KeepAspectRatio, mode))
        label.setToolTip(extra)

    # ---- actions
    def _target(self, d):
        """Where a replacement for d goes: its readable name in the pack (an existing file's place if
        the pack already has one)."""
        best = self.index[d][0]
        return self.pack / (best + ".png")

    def _use_png(self, src):
        d = self.current()
        if d is None or self.pack is None:
            return
        src = Path(src)
        pm = QPixmap(str(src))
        if pm.isNull():
            QMessageBox.warning(self, "Not an image", f"{src.name} couldn't be read as an image.")
            return
        w, h = self.index[d][1], self.index[d][2]
        if abs(pm.width() / pm.height() - w / h) > 0.02:
            if QMessageBox.question(self, "Different shape", f"The original is {w}×{h} and this is "
                                    f"{pm.width()}×{pm.height()}: a different shape stretches. Use it anyway?") \
                    != QMessageBox.Yes:
                return
        old = self.replaced.get(d)
        dest = self._target(d)
        if old is not None and old != dest:
            if QMessageBox.question(self, "Replace the pack's file?",
                                    f"The pack already replaces this texture with\n{old}\n"
                                    "Move that file to the trash and use the new one?") != QMessageBox.Yes:
                return
            self._trash(old)
        dest.parent.mkdir(parents=True, exist_ok=True)
        if src.suffix.lower() == ".png":
            shutil.copy2(src, dest)
        else:
            pm.save(str(dest), "PNG")
        self.replaced[d] = dest
        self._refresh_item(d)
        self._picked()

    def _replace(self):
        p, _ = QFileDialog.getOpenFileName(self, "Replacement image", str(Path.home()), "Images (*.png *.jpg *.webp)")
        if p:
            self._use_png(p)

    def _drag_enter(self, ev):
        if ev.mimeData().hasUrls() and self.pack is not None:
            ev.acceptProposedAction()

    def _drop(self, ev):
        urls = [u.toLocalFile() for u in ev.mimeData().urls() if u.isLocalFile()]
        if urls:
            self._use_png(urls[0])

    def _trash(self, path):
        from PySide6.QtCore import QFile
        result = QFile.moveToTrash(str(path))
        if not (result[0] if isinstance(result, tuple) else result):
            raise OSError(f"couldn't move {path} to the trash")

    def _remove(self):
        d = self.current()
        f = self.replaced.get(d) if d else None
        if f is None:
            return
        if QMessageBox.question(self, "Remove replacement", f"Move {f.name} to the trash?") != QMessageBox.Yes:
            return
        try:
            self._trash(f)
        except OSError as e:
            QMessageBox.warning(self, "Couldn't remove", str(e))
            return
        self.replaced.pop(d, None)
        self._refresh_item(d)
        self._picked()

    def _refresh_item(self, d):
        for r in range(self.model.rowCount()):
            it = self.model.item(r)
            if it.data(Qt.UserRole) == d:
                it.setBackground(QColor(80, 170, 90, 110) if d in self.replaced else QColor(0, 0, 0, 0))
                break

    def _save_original(self):
        d = self.current()
        if d is None:
            return
        best = self.index[d][0]
        p, _ = QFileDialog.getSaveFileName(self, "Save original", str(Path.home() / (best.rsplit("/", 1)[-1] + ".png")),
                                           "PNG (*.png)")
        if p:
            original_image(self.files, best).save(p)

    def export_folder(self, out, folder):
        """Every texture under folder as PNG under its readable name in out; returns the count."""
        n = 0
        for d, (best, *_r) in sorted(self.index.items(), key=lambda kv: kv[1][0]):
            if folder and not best.startswith(folder + "/"):
                continue
            dest = Path(out) / (best + ".png")
            dest.parent.mkdir(parents=True, exist_ok=True)
            im = original_image(self.files, best)
            if im is not None:
                im.save(dest)
                n += 1
        return n

    def _export_folder(self):
        folder = self.tree.currentItem().data(0, Qt.UserRole) if self.tree.currentItem() else ""
        total = sum(1 for v in self.index.values() if not folder or v[0].startswith(folder + "/"))
        if total > 1500 and QMessageBox.question(self, "Export", f"Export {total} textures?") != QMessageBox.Yes:
            return
        out = QFileDialog.getExistingDirectory(self, "Export originals into")
        if out:
            n = self.export_folder(out, folder)
            QMessageBox.information(self, "Exported", f"Saved {n} textures under {out}.\nEdit them, then use "
                                    "\"Import edited PNGs\" with that folder.")

    def import_folder(self, src):
        """Copy PNGs laid out by readable names into the pack: (copied, unknown names)."""
        by_name = {}
        for d, (best, w, h, fmt, names) in self.index.items():
            for n in names:
                by_name.setdefault(n.lower(), d)
        copied, unknown = 0, []
        for p in sorted(Path(src).rglob("*.png")):
            rel = p.relative_to(src).with_suffix("").as_posix()
            d = by_name.get(rel.lower())
            if d is None:
                unknown.append(rel)
                continue
            dest = self._target(d)
            old = self.replaced.get(d)
            if old is not None and old != dest:
                continue    # the pack has its own file for it (e.g. a Dolphin name): left alone
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(p, dest)
            self.replaced[d] = dest
            copied += 1
        return copied, unknown

    def _import_folder(self):
        if self.pack is None:
            QMessageBox.information(self, "No pack", "Give this mod a texture pack folder first.")
            return
        src = QFileDialog.getExistingDirectory(self, "Folder of edited PNGs (laid out by readable names)")
        if not src:
            return
        copied, unknown = self.import_folder(src)
        self._fill()
        msg = f"Copied {copied} images into the pack."
        if unknown:
            msg += f"\n{len(unknown)} files don't match a game texture and were left out, e.g.\n" + "\n".join(unknown[:5])
        QMessageBox.information(self, "Imported", msg)

    def is_dirty(self):
        return False

    def save(self):
        return True

    def _set_dirty(self, on):
        pass
