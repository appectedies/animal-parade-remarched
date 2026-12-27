"""Small shared widgets."""

from PySide6.QtCore import Qt, Signal, QSortFilterProxyModel
from PySide6.QtGui import QStandardItemModel, QStandardItem
from PySide6.QtWidgets import (QComboBox, QCompleter, QDialog, QDialogButtonBox, QHBoxLayout, QLabel,
                               QLineEdit, QListView, QVBoxLayout, QCheckBox, QWidget)

SEASONS = ["spring", "summer", "fall", "winter"]


def item_model(data, parent=None, empty=None):
    m = QStandardItemModel(parent)
    if empty is not None:
        row = QStandardItem(empty)
        row.setData(-1, Qt.UserRole)
        m.appendRow(row)
    for it in data.items:
        label = f"{it['id']}  {data.item_name(it['id'])}"
        row = QStandardItem(label)
        row.setData(it["id"], Qt.UserRole)
        m.appendRow(row)
    return m


_shared = {}


def shared_item_model(data, empty=None):
    """One model for many pickers (mine and forage slots)."""
    key = (id(data), empty)
    if key not in _shared:
        _shared[key] = item_model(data, None, empty)
    return _shared[key]


def refresh_shared(data):
    """Item names in the shared models follow the names mods give (data.item_name)."""
    for (key, _empty), m in _shared.items():
        if key != id(data):
            continue
        for r in range(m.rowCount()):
            it = m.item(r)
            iid = it.data(Qt.UserRole)
            if iid is not None and iid >= 0:
                text = f"{iid}  {data.item_name(iid)}"
                if it.text() != text:
                    it.setText(text)


class ItemPicker(QComboBox):
    """An item chooser you can type into: matches anywhere in "id  name"."""
    picked = Signal(int)

    def __init__(self, data, parent=None, empty=None, shared=False):
        super().__init__(parent)
        self.setEditable(True)
        self.setInsertPolicy(QComboBox.NoInsert)
        self.data = data
        self.setModel(shared_item_model(data, empty) if shared else item_model(data, self, empty))
        self.setMaxVisibleItems(20)
        c = QCompleter(self.model(), self)
        c.setFilterMode(Qt.MatchContains)
        c.setCaseSensitivity(Qt.CaseInsensitive)
        c.setCompletionMode(QCompleter.PopupCompletion)
        self.setCompleter(c)
        self.currentIndexChanged.connect(lambda i: i >= 0 and self.picked.emit(self.item_id()))
        c.activated[str].connect(self._from_text)

    def _from_text(self, text):
        i = self.findText(text)
        if i >= 0:
            self.setCurrentIndex(i)

    def refresh_names(self):
        for r in range(self.count()):
            iid = self.itemData(r, Qt.UserRole)
            if iid is not None and iid >= 0:
                self.setItemText(r, f"{iid}  {self.data.item_name(iid)}")

    def item_id(self):
        i = self.currentIndex()
        return self.itemData(i, Qt.UserRole) if i >= 0 else None

    def set_item(self, item_id):
        if item_id == 0xFFFF:
            item_id = -1
        i = self.findData(item_id, Qt.UserRole)
        self.blockSignals(True)
        self.setCurrentIndex(i)
        self.blockSignals(False)


def furniture_model(data, parent=None):
    m = QStandardItemModel(parent)
    for i in range(len(data.furniture)):
        row = QStandardItem(f"{i}  {data.furniture_name(i)}")
        row.setData(i, Qt.UserRole)
        m.appendRow(row)
    return m


class FurniturePicker(ItemPicker):
    """ItemPicker over the furniture table (prop/prp.dat) instead of the items."""

    def __init__(self, data, parent=None):
        super().__init__(data, parent)
        self.setModel(furniture_model(data, self))
        self.completer().setModel(self.model())

    def refresh_names(self):
        for r in range(self.count()):
            i = self.itemData(r, Qt.UserRole)
            if i is not None and i >= 0:
                self.setItemText(r, f"{i}  {self.data.furniture_name(i)}")


class SoldPicker(ItemPicker):
    """ItemPicker over one kind of thing shops sell (gamedata.SOLD): items, furniture, clothes, recipes..."""

    def __init__(self, data, kind, parent=None):
        super().__init__(data, parent, shared=True)
        self.set_kind(kind)

    def set_kind(self, kind):
        m = QStandardItemModel(self)
        for i in self.data.sold_numbers(kind):
            row = QStandardItem(f"{i}  {self.data.sold_name(kind, i)}")
            row.setData(i, Qt.UserRole)
            m.appendRow(row)
        self.setModel(m)
        self.completer().setModel(m)


class SeasonBoxes(QWidget):
    changed = Signal()

    def __init__(self, parent=None):
        super().__init__(parent)
        lay = QHBoxLayout(self)
        lay.setContentsMargins(0, 0, 0, 0)
        self.boxes = {}
        for s in SEASONS:
            b = QCheckBox(s.capitalize())
            b.toggled.connect(self.changed)
            lay.addWidget(b)
            self.boxes[s] = b
        lay.addStretch(1)

    def value(self):
        return [s for s in SEASONS if self.boxes[s].isChecked()]

    def set_value(self, seasons):
        for s, b in self.boxes.items():
            b.blockSignals(True)
            b.setChecked(isinstance(seasons, list) and s in seasons)
            b.blockSignals(False)


class ItemListDialog(QDialog):
    """Pick several items (for a recipe ingredient that accepts any of them)."""

    def __init__(self, data, chosen=(), title="Choose items", parent=None):
        super().__init__(parent)
        self.setWindowTitle(title)
        self.resize(520, 560)
        lay = QVBoxLayout(self)
        lay.addWidget(QLabel("Tick every item that should count. Type to filter."))
        self.filter = QLineEdit()
        self.filter.setPlaceholderText("Filter by name or number")
        lay.addWidget(self.filter)
        self.model = item_model(data, self)
        chosen = set(chosen)
        for r in range(self.model.rowCount()):
            it = self.model.item(r)
            it.setCheckable(True)
            it.setCheckState(Qt.Checked if it.data(Qt.UserRole) in chosen else Qt.Unchecked)
        self.proxy = QSortFilterProxyModel(self)
        self.proxy.setSourceModel(self.model)
        self.proxy.setFilterCaseSensitivity(Qt.CaseInsensitive)
        self.filter.textChanged.connect(self.proxy.setFilterFixedString)
        view = QListView()
        view.setModel(self.proxy)
        lay.addWidget(view, 1)
        self.only = QCheckBox("Show only ticked items")
        self.only.toggled.connect(self._only)
        lay.addWidget(self.only)
        bb = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        bb.accepted.connect(self.accept)
        bb.rejected.connect(self.reject)
        lay.addWidget(bb)

    def _only(self, on):
        for r in range(self.model.rowCount()):
            it = self.model.item(r)
            it.setEnabled(True)
        if on:
            ids = "|".join(str(i) for i in self.chosen()) or "^$"
            self.proxy.setFilterRegularExpression(f"^({ids})  ")
        else:
            self.proxy.setFilterFixedString(self.filter.text())

    def chosen(self):
        return [self.model.item(r).data(Qt.UserRole) for r in range(self.model.rowCount())
                if self.model.item(r).checkState() == Qt.Checked]
