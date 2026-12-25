"""Dialogue editor: villagers' everyday talk (talk_la/*.tak) and event dialogue (msglang/*.mpc), read
from your own game files. Saving writes the mod's "messages" (by message id, or a name for a
new message the build numbers itself) and, for talk files, "talk_chances", "talk_expressions"
(which of the speaker's emote presets plays with a line: apmod/emt_dat.py) and "talk_how_often" (once a
day / once per area visit / any time, by line number for every villager: apmod/talk_triggers.py)."""

import copy
import html
import re
import struct

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QBrush, QColor, QAction, QFont, QImage, QPixmap
from PySide6.QtWidgets import (QAbstractItemView, QDialog, QCheckBox, QComboBox, QFormLayout, QGroupBox, QHBoxLayout,
                               QHeaderView, QInputDialog, QLabel, QLineEdit, QListWidget, QListWidgetItem,
                               QMenu, QMessageBox, QPlainTextEdit, QPushButton, QSpinBox, QSplitter,
                               QTableWidget, QTableWidgetItem, QToolButton, QVBoxLayout, QWidget, QScrollArea)

from . import env
from apmod import mpc, pbin, emt_dat, motions, talk_triggers, talk_rules as rules_mod

LANG = "eng"
EDITED = QColor(220, 170, 40, 80)
NEW = QColor(80, 170, 90, 70)
WIDE = 32          # the game's own lines are at most ~32 wide (99.9%)
TALL = 3           # and rarely more than 3 lines on a page
# Codes the game fills in (read from how the game's own lines use them; %A% seen in game)
NAMES = [("%A%", "your name", "you"),
         ("%a%", "what your spouse calls you (your name or the pet name you chose)", "nickname"),
         ("%H%", "your spouse's name", "spouse"),
         ("%0D%", "your first child's name", "child 1"),
         ("%1D%", "your second child's name", "child 2"),
         ("%B%", "your ranch's name", "ranch"),
         ("%T%", "your pet's name", "pet")]
EVENT_NAMES = [("%2D%", "the child the event is about", "child"),
               ("%L%", "the farm animal the event is about (sick, old...)", "animal"),
               ("%Lc%", "the animal you've just named", "new animal"),
               ("%Md%", "the wedding date", "date"),
               ("%0x%", "talk lines: what the line is about (a contest you won, the animal you're walking)", "it"),
               ("%R%", "the title you earned this month", "title")]
CODES = [("Wait for a button", "%k%"), ("New page", "%g%"), ("Item name (number)", "%1It%"),
         ("Coloured text", "%1c%…%0c%"), ("Short pause", "%0.5w%")]
SHORT = {code: short for code, _, short in NAMES + EVENT_NAMES}
OFTEN = [("Once a day", 0, "day"), ("Once per area visit", 1, "visit"), ("Any time", 255, "any")]
OFTEN_KEY = {v: key for _, v, key in OFTEN}
OFTEN_VALUE = {key: v for _, v, key in OFTEN}
ROLES = {"main": "Main story", "sub": "Events", "love": "Romance", "test": "Test"}


def plain(text):
    """Text with control codes removed (names shown as [you], [spouse]...), for the list."""
    text = text.replace("%g%", " / ")
    text = re.sub(r"%[^%\n]*%", lambda m: f"[{SHORT[m.group()]}]" if m.group() in SHORT else "", text)
    return text.replace("\n", " ").strip()


class Files:
    """The game's message files and what they hold (English, female-player copy shown)."""

    def __init__(self, data):
        self.data = data
        self.talk_dir = data.files / "talk_la" / LANG
        self.event_dir = data.files / "msglang" / LANG
        self._cache = {}
        self.emotes = {}
        try:
            self.emt = emt_dat.parse((data.files / "param/emote/emt.dat").read_bytes())
        except (OSError, ValueError):
            self.emt = None
        vill = data.villagers()
        self.labels = {}
        short = {}
        for p in sorted((self.talk_dir / "female").glob("NPC_*.tak")):
            m = re.match(r"NPC_(\d+)(\D+\d*)", p.stem)
            n = int(m.group(1)) if m else 0
            who = vill.get(n, "") if n in vill else ""
            tag = m.group(2) if m else p.stem
            short[re.sub(r"\d+$", "", tag)] = who
            if not who or who.startswith("("):
                who = {"Boy": "Child (boy)", "Girl": "Child (girl)"}.get(re.sub(r"\d+$", "", tag), tag)
                who += f" {tag[-1]}" if tag[-1].isdigit() else ""
            self.labels[p.name] = f"{who} — talk"
        for p in sorted((self.event_dir / "female").glob("*.mpc")):
            stem = p.stem
            if stem.startswith("love"):
                who = short.get(stem[4:]) or {"Child": "your child", "Rena": short.get("Rina", "Renee")}.get(stem[4:], stem[4:])
                self.labels[p.name] = ("Family events: your children" if stem == "loveChild"
                                       else f"Romance events: {who}")
            elif stem.startswith("main"):
                self.labels[p.name] = f"Main story {stem[4:]}"
            elif stem.startswith("sub"):
                self.labels[p.name] = f"Events {stem[3:]}" + (" (new events go here)" if stem == "sub5" else "")
            else:
                self.labels[p.name] = stem

    def triggers(self):
        """({line: (step, short, long)}, how-often table or None) for talk files (apmod/talk_triggers.py)."""
        if getattr(self, "_triggers", None) is None:
            once = None
            try:
                once = talk_triggers.once_table((self.data.files.parent / "sys" / "main.dol").read_bytes())
            except (OSError, struct.error):
                pass
            namer = talk_triggers.Namer(self.data.files, self.data.villagers())
            self._triggers = (talk_triggers.table(namer), once)
        return self._triggers

    def names(self):
        return sorted(self.labels, key=lambda n: (n.endswith(".mpc"), self.labels[n].lower()))

    def speaker(self, chara):
        if chara == 0:
            return "You"
        if chara < 0:
            return "Someone else"
        if chara in (62, 63):
            return "Your son" if chara == 62 else "Your daughter"
        return self.data.villagers().get(chara) or f"Character {chara}"

    def lines_index(self):
        """{event file: {message id: [(event label, speaker), ...]}} from the game's event scripts:
        msg(id, speaker) / sys_msg(id) / choice(question, answers) after msg_bank_load(bank) - banks
        1-3 are main1-3.mpc, 4-19 sub0-15.mpc; love scripts use their folder's file (loveAnis...)."""
        if getattr(self, "_index", None) is not None:
            return self._index
        from apmod import opal
        names = {}
        try:
            db = (self.data.files / "viewer/script/scriptViewer.db").read_bytes().decode("shift_jis", "replace")
            for name, no in re.findall(r'evtName\s+"(\w+)"\s+evtNo\s+(\d+)', db):
                names[name] = int(no)
        except OSError:
            pass
        files = {p.name for p in (self.event_dir / "female").glob("*.mpc")}
        index = {}
        for p in sorted((self.data.files / "script").rglob("*.opb")):
            if "/config/" in p.as_posix() or "/test/" in p.as_posix():
                continue
            try:
                st = opal.parse(p.read_bytes())["statements"]
            except (OSError, ValueError):
                continue
            no = names.get(p.stem)
            folder = p.parent.name
            shared = folder == "loveCommon"
            label = f"Event {no} ({p.stem})" if no is not None else p.stem
            if shared:
                label += ", shared by every candidate"

            def own_file():
                """The file a script uses without loading one: its folder's (main1 -> main1.mpc,
                loveAnis -> loveAnis.mpc, sub12Common -> sub12.mpc, loveBoy/loveGirl -> loveChild.mpc);
                the shared romance scripts use the current candidate's, so every candidate's."""
                if shared:
                    return [n for n in files if n.startswith("love") and n not in
                            ("loveChild.mpc", "loveGod.mpc", "loveGdss.mpc", "loveWich.mpc", "loveWizd.mpc")]
                name = {"loveBoy": "loveChild", "loveGirl": "loveChild"}.get(folder, folder.replace("Common", ""))
                return [name + ".mpc"] if name + ".mpc" in files else []
            targets = own_file()
            for s in st:
                a = [x - (1 << 32) if x >= 1 << 31 else x for x in s["args"]]
                if s["cmd"] == 0xA2 and a:
                    b = a[0]
                    t = f"main{b}.mpc" if 1 <= b <= 3 else f"sub{b - 4}.mpc" if 4 <= b <= 19 else None
                    targets = [t] if t in files else own_file()
                    continue
                if not targets or not a:
                    continue
                uses = []
                if s["cmd"] == 0xA5 and len(a) >= 2:
                    uses = [(a[0], self.speaker(a[1]))]
                elif s["cmd"] == 0xA4:
                    uses = [(a[0], "Narration")]
                elif s["cmd"] == 0xA7 and len(a) >= 2:
                    uses = [(a[0], "Choice (question)"), (a[1], "Choice (answers)")]
                for mid, who in uses:
                    for target in targets:
                        entry = index.setdefault(target, {}).setdefault(mid, [])
                        if (label, who) not in entry:
                            entry.append((label, who))
        self._link_sets(index, names)
        self._index = index
        return index

    def _link_sets(self, index, names):
        """Lines asked for with negative numbers. Scripts shared by several characters (the romance
        events every candidate uses, the sub events they reuse) ask for message -320 + 32 x group +
        n; the game fills a 320-entry table (0x805E1048, setter 0x8020E3B4, filled at 0x80215EC0) from
        named message sets in event/msgSet_*.db: group 0 is the character's own set
        ("<TAG>_<script>", e.g. ANIS_L000002 for LC_L000002 with Anissa), group 1 your child's
        ("CLD_<script>M<n>"); entry n of a set is a real message number."""
        sets = {}
        for f in ("msgSet_loveW.db", "msgSet_loveM.db", "msgSet_sub.db", "msgSet_main.db"):
            try:
                text = (self.data.files / "event" / f).read_bytes().decode("shift_jis", "replace")
            except OSError:
                continue
            for blk in re.findall(r"\{(.*?)\}", text, re.S):
                m = re.search(r'msgSet\s+"([^"]+)"', blk)
                if m:
                    sets[m.group(1)] = {int(k): int(v) for k, v in re.findall(r"msg(\d+)\s+(-?\d+)", blk)}
        if not sets:
            return
        by_body = {}           # script name without its prefix -> [(tag, set)]
        for name, entries in sets.items():
            tag, _, body = name.partition("_") if "_" in name else ("", "", name)
            variant = None
            if tag == "CLD":       # one set per child personality (M/W: male/female player)
                m = re.search(r"[MW](\d+)$", body)
                variant = int(m.group(1)) if m else None
                body = re.sub(r"[MW]\d+$", "", body)
            by_body.setdefault(body, []).append((tag, entries, variant))
        where = {}             # message number -> files holding it
        for p in (self.event_dir / "female").glob("*.mpc"):
            for mid in self.load(p.name)[0]:
                where.setdefault(mid, []).append(p.name)
        tag_names = {}
        for p in (self.talk_dir / "female").glob("NPC_*.tak"):
            m = re.match(r"NPC_(\d+)(\D+)", p.stem)
            if m:
                tag_names[m.group(2).upper()] = self.data.villagers().get(int(m.group(1)), m.group(2))
        tag_names.update({"RENA": tag_names.get("RINA", "Renee"), "CLD": "your child", "GDSS": "Harvest Goddess",
                          "GOD": "Harvest King"})
        from apmod import opal
        for p in sorted((self.data.files / "script").rglob("*.opb")):
            if "/config/" in p.as_posix() or "/test/" in p.as_posix():
                continue
            try:
                st = opal.parse(p.read_bytes())["statements"]
            except (OSError, ValueError):
                continue
            body = p.stem.split("_", 1)[1] if "_" in p.stem else p.stem
            own = p.stem.split("_", 1)[0] if "_" in p.stem else ""
            # a character's own script (ANIS_..., GDSS_...) uses only that character's sets (and your
            # child's); the shared ones (LC_, LG_, LB_, SC_...) use every character's
            only = own if own in tag_names and own != "CLD" else None
            for s in st:
                a = [x - (1 << 32) if x >= 1 << 31 else x for x in s["args"]]
                uses = []
                if s["cmd"] == 0xA5 and len(a) >= 2:
                    uses = [(a[0], a[1])]
                elif s["cmd"] == 0xA4 and a:
                    uses = [(a[0], None)]
                elif s["cmd"] == 0xA7 and len(a) >= 2:
                    uses = [(a[0], "Choice (question)"), (a[1], "Choice (answers)")]
                for n, spk in uses:
                    if not -320 <= n < 0:
                        continue
                    group, k = divmod(n + 320, 32)
                    found = by_body.get(body) or by_body.get(re.sub(r"[a-z]$", "", body)) or []
                    with_candidate = any(t != "CLD" for t, _, _ in found)
                    for tag, entries, variant in found:
                        if k not in entries:
                            continue
                        if tag == "CLD":
                            # romance scenes: the child is group 1; scenes without a candidate (the
                            # main story's child scenes): group n is the child's personality n
                            if (group != 1) if with_candidate else (variant is not None and variant != group):
                                continue
                        elif group != 0:
                            continue
                        if only and tag not in (only, "CLD"):
                            continue
                        mid = entries[k]
                        who_name = tag_names.get(tag, tag.capitalize()) if tag else ""
                        if spk is None:
                            who = "Narration"
                        elif isinstance(spk, str):
                            who = spk
                        elif spk == -10 and tag and tag != "CLD":
                            who = who_name
                        elif tag == "CLD" and spk < 0:
                            who = "Your child"
                        else:
                            who = self.speaker(spk)
                        no = names.get(p.stem)
                        label = (f"Event {no} ({p.stem})" if no is not None else p.stem) + \
                            (f", {who_name}'s version" if who_name and tag != "CLD" and not only else "")
                        for target in where.get(mid, []):
                            entry = index.setdefault(target, {}).setdefault(mid, [])
                            if (label, who) not in entry:
                                entry.append((label, who))

    def presets(self, name):
        """The speaker's emote presets for a talk file (NPC_17Hrbl.tak -> character 17), or None."""
        m = re.match(r"NPC_(\d+)", name)
        if not m or self.emt is None:
            return None
        return emt_dat.presets_of(self.emt, int(m.group(1)))

    def face(self, name, n):
        """The speaker's face for expression n as a QPixmap (talk file NPC_17Hrbl.tak -> Hamilton's
        model), or None when the speaker has no model with faces. Each model is read once."""
        from apmod import expressions, model
        m = re.match(r"NPC_(\d+)", name)
        if not m:
            return None
        chara = int(m.group(1))
        if not hasattr(self, "_faces"):
            self._faces = {}
        if chara not in self._faces:
            got = None
            path = expressions.character_model(self.data.files, chara)
            if path is not None:
                try:
                    b = path.read_bytes()
                    exprs = expressions.load(b)
                    if exprs:
                        got = (model.load(b), exprs)
                except (OSError, ValueError, struct.error, IndexError):
                    got = None
            self._faces[chara] = got
        got = self._faces[chara]
        if got is None or not 0 <= n < len(got[1]):
            return None
        try:
            pic = expressions.tile(got[0], got[1], n, scale=1, label=False).convert("RGBA")
        except (ValueError, IndexError):
            return None
        qim = QImage(pic.tobytes(), pic.width, pic.height, 4 * pic.width, QImage.Format_RGBA8888).copy()
        return QPixmap.fromImage(qim)

    def load(self, name):
        """{id: text} for both player genders, and the talk chances (None for event files)."""
        if name not in self._cache:
            out = {}
            chances = None
            folder = self.talk_dir if name.endswith(".tak") else self.event_dir
            for gender in ("female", "male"):
                path = folder / gender / name
                if not path.is_file():
                    out[gender] = {}
                    continue
                raw = path.read_bytes()
                if name.endswith(".tak"):
                    chunks = pbin.parse(raw)["chunks"]
                    raw = next(c for t, c in chunks if t == "MPC")
                    if chances is None:
                        dat = next(c for t, c in chunks if t == "DAT")
                        (count,) = struct.unpack_from(">I", dat, 0)
                        chances = [struct.unpack_from(">h", dat, 4 + 4 * k)[0] for k in range(count)]
                        self.emotes[name] = [struct.unpack_from(">h", dat, 6 + 4 * k)[0] for k in range(count)]
                out[gender] = {m["id"]: m["text"] for m in mpc.parse(raw)["messages"]}
            self._cache[name] = (out["female"], out["male"], chances)
        return self._cache[name]


def preview_html(text, data):
    """The text roughly as the message window shows it: one box per page."""
    def code(m):
        c = m.group(1)
        if f"%{c}%" in SHORT:
            return f"<i>[{SHORT['%' + c + '%']}]</i>"
        if c == "k":
            return " <span style='color:#999'>▼</span>"
        if re.fullmatch(r"\d+It", c):
            return f"<i>[{html.escape(data.item_name(int(c[:-2])))}]</i>"
        if re.fullmatch(r"\d+i", c):
            return "<span style='color:#999'>[icon]</span>"
        if re.fullmatch(r"\d+(\.\d+)?w", c) or c in ("ns", "cs", "e"):
            return ""
        if re.fullmatch(r"\d+c", c):
            return "</span>" if c == "0c" else "<span style='color:#c0392b'>"
        return f"<span style='color:#999'>%{html.escape(c)}%</span>"
    pages = []
    for page in text.split("%g%"):
        parts = re.split(r"(%[^%\n]*%)", page)
        out = []
        for p in parts:
            if re.fullmatch(r"%[^%\n]*%", p):
                out.append(code(re.match(r"%([^%\n]*)%", p)))
            else:
                out.append(html.escape(p))
        inner = "".join(out).strip("\n").replace("\n", "<br>")
        pages.append(f"<table width='100%' style='border:1px solid #b8a07a; background:#fdf6e6; color:#3a2a14' "
                     f"cellpadding='6'><tr><td>{inner or '&nbsp;'}</td></tr></table>")
    return "<br>".join(pages)


def text_problems(text):
    out = []
    lines, pages, width, most = mpc.counts(text)
    if width > WIDE:
        out.append(f"a line is {width} wide (the game's own lines stay within about {WIDE})")
    if most > TALL:
        out.append(f"a page has {most} lines (the game's usually have at most {TALL}; use %g% for a new page)")
    if "%" in text and text.count("%") % 2:
        out.append("an odd number of % signs: a control code isn't closed")
    return out


class DialogueEditor(QWidget):
    dirty = Signal(bool)

    def __init__(self, data, parent=None):
        super().__init__(parent)
        self.data, self.mod = data, None
        self.files = Files(data)
        self.msgs, self.chances, self.exprs, self.often = {}, {}, {}, {}
        self.rules, self.new_flags = [], []
        self.file = None
        self._dirty = self._loading = False

        # files
        left = QWidget()
        ll = QVBoxLayout(left)
        ll.setContentsMargins(0, 0, 0, 0)
        self.file_filter = QLineEdit()
        self.file_filter.setPlaceholderText("Filter files")
        self.file_filter.textChanged.connect(self._filter_files)
        self.file_list = QListWidget()
        self.file_list.currentItemChanged.connect(self._file_picked)
        ll.addWidget(self.file_filter)
        ll.addWidget(self.file_list, 1)

        # messages
        mid = QWidget()
        ml = QVBoxLayout(mid)
        ml.setContentsMargins(0, 0, 0, 0)
        row = QHBoxLayout()
        self.msg_filter = QLineEdit()
        self.msg_filter.setPlaceholderText("Search the text or a message number")
        self.msg_filter.textChanged.connect(self._filter_msgs)
        self.only_changed = QCheckBox("Only this mod's")
        self.only_changed.toggled.connect(self._filter_msgs)
        self.group = QComboBox()
        self.group_kind = None
        self.group_pick = {"event": "event", "talk": "trigger"}
        self.group.currentIndexChanged.connect(self._group_changed)
        row.addWidget(self.msg_filter, 1)
        row.addWidget(self.group)
        row.addWidget(self.only_changed)
        ml.addLayout(row)
        self.group_note = QLabel()
        self.group_note.setWordWrap(True)
        self.group_note.setStyleSheet("color: palette(mid);")
        ml.addWidget(self.group_note)
        self.table = QTableWidget(0, 4)
        self.table.setHorizontalHeaderLabels(["No.", "Chance", "Speaker", "Text"])
        self.table.setSelectionBehavior(QAbstractItemView.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SingleSelection)
        self.table.setEditTriggers(QAbstractItemView.NoEditTriggers)
        self.table.verticalHeader().setVisible(False)
        h = self.table.horizontalHeader()
        h.setSectionResizeMode(0, QHeaderView.ResizeToContents)
        h.setSectionResizeMode(1, QHeaderView.ResizeToContents)
        h.setSectionResizeMode(2, QHeaderView.ResizeToContents)
        h.setSectionResizeMode(3, QHeaderView.Stretch)
        self.table.itemSelectionChanged.connect(self._msg_picked)
        ml.addWidget(self.table, 1)
        row = QHBoxLayout()
        self.b_new = QPushButton("Add a new message…")
        self.b_new.setToolTip("A new line for your own events: give it a name, and refer to it by that name "
                              "in the event script (the build picks a free number)")
        self.b_new.clicked.connect(self._new_msg)
        self.b_del = QPushButton("Delete this new message")
        self.b_del.clicked.connect(self._del_msg)
        row.addWidget(self.b_new)
        row.addWidget(self.b_del)
        row.addStretch(1)
        ml.addLayout(row)

        # editing
        right = QWidget()
        rl = QVBoxLayout(right)
        rl.setContentsMargins(0, 0, 0, 0)
        self.head = QLabel()
        self.head.setWordWrap(True)
        rl.addWidget(self.head)
        self.when = QLabel()
        self.when.setWordWrap(True)
        self.when.setStyleSheet("color: palette(mid);")
        rl.addWidget(self.when)
        self.original = QPlainTextEdit()
        self.original.setReadOnly(True)
        self.original.setMaximumHeight(90)
        og = QGroupBox("In the game")
        QVBoxLayout(og).addWidget(self.original)
        self.male = QLabel()
        self.male.setWordWrap(True)
        og.layout().addWidget(self.male)
        rl.addWidget(og)
        eg = QGroupBox("This mod's text")
        el = QVBoxLayout(eg)
        tools = QHBoxLayout()
        ins = QToolButton()
        ins.setText("Insert code")
        ins.setPopupMode(QToolButton.InstantPopup)
        menu = QMenu(ins)
        for label, code in CODES:
            a = QAction(f"{label}   {code}", menu)
            a.triggered.connect(lambda _=False, c=code: self._insert(c))
            menu.addAction(a)
        for title, codes in (("Names", NAMES), ("Names some events fill in", EVENT_NAMES)):
            sub = menu.addMenu(title)
            for code, label, _ in codes:
                a = QAction(f"{label[:1].upper() + label[1:]}   {code}", sub)
                a.triggered.connect(lambda _=False, c=code: self._insert(c))
                sub.addAction(a)
        ins.setMenu(menu)
        tools.addWidget(ins)
        self.eng_only = QCheckBox("Only the English game")
        self.eng_only.setToolTip("Off: the text replaces the line in every language's copy (French, Spanish...).\n"
                                 "On: only English changes; the other languages keep their own line.")
        self.eng_only.toggled.connect(lambda: self._text_edited())
        tools.addWidget(self.eng_only)
        tools.addStretch(1)
        self.chance = QSpinBox()
        self.chance.setRange(0, 100)
        self.chance.setSuffix(" %")
        self.chance.setToolTip("The chance this talk line can be picked when its turn comes "
                               "(README: How villagers pick a line)")
        self.chance.valueChanged.connect(self._chance_edited)
        self.chance_label = QLabel("Chance")
        tools.addWidget(self.chance_label)
        tools.addWidget(self.chance)
        el.addLayout(tools)
        orow = QHBoxLayout()
        self.often_label = QLabel("How often")
        self.often_box = QComboBox()
        for label, v, _ in OFTEN:
            self.often_box.addItem(label, v)
        self.often_box.setToolTip("How often this line can be said: once a day, once each time you enter an area "
                                  "(a building or another field), or any time (only its chance limits it).\n"
                                  "It's set by line number, so it applies to this line in every villager's file.")
        self.often_box.currentIndexChanged.connect(self._often_edited)
        self.often_group = QPushButton("Same for the whole group")
        self.often_group.setToolTip("Give every line of this group (as grouped by when it's said) this setting")
        self.often_group.clicked.connect(self._often_for_group)
        orow.addWidget(self.often_label)
        orow.addWidget(self.often_box, 1)
        orow.addWidget(self.often_group)
        el.addLayout(orow)
        self.rules_box = QGroupBox("Your rules: when this villager says this line"
                                   + (" (port only)" if env.STANDALONE else ""))
        rbl = QVBoxLayout(self.rules_box)
        self.rule_list = QListWidget()
        self.rule_list.setMaximumHeight(80)
        self.rule_list.setWordWrap(True)
        self.rule_list.itemDoubleClicked.connect(lambda _it: self._edit_rule())
        rbl.addWidget(self.rule_list)
        rrow = QHBoxLayout()
        for label, fn in (("Add a rule…", self._add_rule), ("Edit…", self._edit_rule), ("Remove", self._remove_rule)):
            b = QPushButton(label)
            b.clicked.connect(fn)
            rrow.addWidget(b)
        rrow.addStretch(1)
        rbl.addLayout(rrow)
        self.rules_box.setToolTip("Make the villager say this line under your own conditions (hours, seasons, "
                                  "weather, hearts, story progress...). A rule has its own chance and how often: "
                                  "the line's Chance and How often above only matter when the game itself picks "
                                  "the line. Native port only.")
        el.addWidget(self.rules_box)
        erow = QHBoxLayout()
        self.expr_label = QLabel("Expression")
        self.expr = QComboBox()
        self.expr.setToolTip("What the villager does while saying this line: a face, often with a motion, an "
                             "effect over the head and a sound (their presets in param/emote/emt.dat)")
        self.expr.currentIndexChanged.connect(self._expr_edited)
        erow.addWidget(self.expr_label)
        erow.addWidget(self.expr, 1)
        self.face = QLabel()
        self.face.setFixedSize(132, 132)
        self.face.setAlignment(Qt.AlignCenter)
        self.face.setToolTip("The face this expression shows: the speaker's own eyes, brows and mouth, "
                             "from your copy of the game")
        erow.addWidget(self.face)
        el.addLayout(erow)
        self.editor = QPlainTextEdit()
        self.editor.textChanged.connect(self._text_edited)
        el.addWidget(self.editor, 1)
        self.problems = QLabel()
        self.problems.setWordWrap(True)
        self.problems.setStyleSheet("color: #c03030;")
        el.addWidget(self.problems)
        row = QHBoxLayout()
        self.b_undo = QPushButton("Undo changes to this line")
        self.b_undo.clicked.connect(self._undo)
        row.addWidget(self.b_undo)
        row.addStretch(1)
        el.addLayout(row)
        rl.addWidget(eg, 2)
        pg = QGroupBox("Preview (pages)")
        pl = QVBoxLayout(pg)
        self.preview = QLabel()
        self.preview.setTextFormat(Qt.RichText)
        self.preview.setWordWrap(True)
        self.preview.setAlignment(Qt.AlignTop)
        sc = QScrollArea()
        sc.setWidgetResizable(True)
        sc.setWidget(self.preview)
        pl.addWidget(sc)
        rl.addWidget(pg, 2)
        self.details = right

        split = QSplitter(Qt.Horizontal)
        split.addWidget(left)
        split.addWidget(mid)
        split.addWidget(right)
        split.setSizes([230, 520, 520])
        lay = QVBoxLayout(self)
        lay.addWidget(split, 1)
        self.note = QLabel()
        self.note.setWordWrap(True)
        lay.addWidget(self.note)
        self.setEnabled(False)

    # ---- loading
    def set_mod(self, mod, all_mods=()):
        self.mod = mod
        self.setEnabled(mod is not None and not mod.error)
        self.msgs = copy.deepcopy((mod.doc.get("messages") if mod else None) or {})
        self.chances = copy.deepcopy((mod.doc.get("talk_chances") if mod else None) or {})
        self.exprs = copy.deepcopy((mod.doc.get("talk_expressions") if mod else None) or {})
        self.rules = copy.deepcopy((mod.doc.get("talk_rules") if mod else None) or [])
        self.new_flags = []
        self.often = {str(k): (OFTEN_KEY.get(v, v) if isinstance(v, int) else v)
                      for k, v in ((mod.doc.get("talk_how_often") if mod else None) or {}).items()}
        others = [m.name for m in all_mods if m is not mod and m.enabled and m.doc.get("messages")]
        self.note.setText(("Also changing dialogue: " + ", ".join(others) + " (the higher priority wins). ")
                          if others else "")
        keep = self.file
        self._fill_files()
        first = keep or next(iter(sorted(self.msgs)), None) or next(iter(sorted(self.chances)), None) \
            or next(iter(sorted(self.exprs)), None) or "sub5.mpc"
        for i in range(self.file_list.count()):
            if self.file_list.item(i).data(Qt.UserRole) == first:
                self.file_list.setCurrentRow(i)
                break
        self._set_dirty(False)

    def _fill_files(self):
        self._loading = True
        cur = self.file
        self.file_list.clear()
        for name in self.files.names():
            it = QListWidgetItem(self.files.labels[name])
            it.setData(Qt.UserRole, name)
            it.setToolTip(name)
            if self.msgs.get(name) or self.chances.get(name) or self.exprs.get(name):
                it.setBackground(EDITED)
            self.file_list.addItem(it)
        self._loading = False
        self._filter_files()
        self.file = cur

    def _filter_files(self):
        t = self.file_filter.text().lower()
        for i in range(self.file_list.count()):
            it = self.file_list.item(i)
            it.setHidden(bool(t) and t not in it.text().lower() and t not in it.data(Qt.UserRole).lower())

    def _file_picked(self, item, _prev=None):
        if self._loading or item is None:
            return
        self.file = item.data(Qt.UserRole)
        self.base, self.base_male, self.base_chances = self.files.load(self.file)
        self.chance.setVisible(self.base_chances is not None)
        self.chance_label.setVisible(self.base_chances is not None)
        self.base_emotes = self.files.emotes.get(self.file)
        self.emote_presets = self.files.presets(self.file) if self.base_emotes is not None else None
        self.expr.setVisible(self.emote_presets is not None)
        self.expr_label.setVisible(self.emote_presets is not None)
        self.face.setVisible(self.emote_presets is not None)
        self.table.setColumnHidden(1, self.base_chances is None)
        event_file = self.file.endswith(".mpc")
        self.table.setHorizontalHeaderLabels(["No.", "Chance", "Speaker" if event_file else "When", "Text"])
        h = self.table.horizontalHeader()
        h.setSectionResizeMode(2, QHeaderView.ResizeToContents if event_file else QHeaderView.Interactive)
        if not event_file:
            self.table.setColumnWidth(2, 290)
        self._fill_group("event" if event_file else "talk")
        self.uses = self.files.lines_index().get(self.file, {}) if event_file else {}
        self.trig, self.once = self.files.triggers() if not event_file else ({}, None)
        for w in (self.often_label, self.often_box, self.often_group):
            w.setVisible(not event_file and self.once is not None)
        self.rules_box.setVisible(not event_file and self._villager() is not None)
        note = ""
        linked = len(set(self.uses) & set(self.base))
        if event_file and self.file.startswith("love") and linked < len(self.base) // 5:
            note = ("This candidate's lines are shown by the romance events every candidate shares, which "
                    "number them their own way, so they can't be grouped by event yet.")
        self.group_note.setText(note)
        self.group_note.setVisible(bool(note))
        self.b_new.setEnabled(event_file)
        self._fill_msgs()

    def _fill_group(self, kind):
        """The grouping choices for event files (by event or speaker) or talk files (by trigger)."""
        if kind == self.group_kind:
            return
        self._loading = True
        self.group_kind = kind
        self.group.clear()
        if kind == "event":
            self.group.addItem("Group by event", "event")
            self.group.addItem("Group by speaker", "speaker")
            self.group.setToolTip("Event files: which event shows each line and who says it, from the game's "
                                  "event scripts")
        else:
            self.group.addItem("Group by when it's said", "trigger")
            self.group.setToolTip("Talk files: when the game picks each line, in the order it checks them "
                                  "(the same line numbers for every villager; apmod/talk_triggers.py)")
        self.group.addItem("In number order", None)
        i = self.group.findData(self.group_pick.get(kind))
        self.group.setCurrentIndex(max(i, 0))
        self._loading = False

    def _group_changed(self):
        if self._loading or not self.file:
            return
        self.group_pick[self.group_kind] = self.group.currentData()
        self._fill_msgs()

    def _trigger(self, k):
        """(step, short, long) for a talk line, or None."""
        if self.file.endswith(".mpc") or not (k.isdigit() and int(k) in self.base):
            return None
        base = talk_triggers.describe(int(k), self.base.get(int(k)), self.trig, self._once_now())
        mine = self._rules_for(k)
        if not mine:
            return base
        short = "Your rule" + ("s" if len(mine) > 1 else "") + (f" (game: {base[1]})" if base[0] != "free" else "")
        return ("rules", short, "\n".join("Your rule: " + rules_mod.describe(r) for _, r in mine)
                + ("\nThe game's own: " + base[2] if base[0] != "free" else ""))

    def _villager(self):
        m = re.match(r"NPC_(\d+)", self.file or "")
        return int(m.group(1)) if m else None

    def _rules_for(self, k):
        """[(index, rule)] of this mod's talk rules for line k of this villager."""
        v = self._villager()
        if v is None or not k.isdigit():
            return []
        out = []
        for i, r in enumerate(self.rules):
            who = r.get("who", "any")
            if r.get("line") == int(k) and (who == "any" or who == v or (isinstance(who, list) and v in who)):
                out.append((i, r))
        return out

    def _once_now(self):
        """The how-often table with this mod's changes."""
        if self.once is None:
            return None
        once = list(self.once)
        for k, v in self.often.items():
            if k.isdigit() and int(k) < len(once) and v in OFTEN_VALUE:
                once[int(k)] = OFTEN_VALUE[v]
        return once

    def _keys(self):
        """Every message: the file's own (by id), then the mod's new ones."""
        mine = self.msgs.get(self.file, {})
        keys = [str(i) for i in sorted(self.base)]
        keys += sorted((k for k in mine if not (k.isdigit() and int(k) in self.base)),
                       key=lambda k: (not k.isdigit(), int(k) if k.isdigit() else 0, k))
        return keys

    def _mod_text(self, key):
        v = self.msgs.get(self.file, {}).get(key)
        if isinstance(v, dict):
            return v.get(LANG, v.get("*"))
        return v

    def _base_text(self, key):
        return self.base.get(int(key)) if key.isdigit() else None

    def _speakers(self, k):
        uses = self.uses.get(int(k), []) if k.isdigit() else []
        out = []
        for _, who in uses:
            if who not in out:
                out.append(who)
        return out

    def _group_of(self, k, mode):
        if not (k.isdigit() and int(k) in self.base):
            return (2, 0, "This mod's new messages")
        if mode == "trigger":
            step = self._trigger(k)[0]
            return (0, talk_triggers.STEP_ORDER[step], talk_triggers.STEPS[talk_triggers.STEP_ORDER[step]][1])
        uses = self.uses.get(int(k), [])
        if not uses:
            return (1, 0, "Not shown by an event script (the game picks these itself)")
        if mode == "speaker":
            return (0, 0, self._speakers(k)[0])
        label = uses[0][0]
        m = re.match(r"Event (\d+)", label)
        return (0, int(m.group(1)) if m else 10 ** 6, label)

    def _fill_msgs(self):
        self._loading = True
        self.keys = self._keys()
        mode = self.group.currentData()
        if mode in ("event", "speaker") and not self.uses:
            mode = None
        self.rows = []
        if mode is None:
            self.rows = [("msg", k) for k in self.keys]
        else:
            groups = {}
            for k in self.keys:
                groups.setdefault(self._group_of(k, mode), []).append(k)
            for g in sorted(groups, key=lambda g: (g[0], g[1], g[2].lower())):
                title = g[2]
                if mode == "event" and g[0] == 0:
                    who = []
                    for k in groups[g]:
                        for w in self._speakers(k):
                            if w not in who and not w.startswith("Choice"):
                                who.append(w)
                    title += ": " + ", ".join(who[:5]) + ("…" if len(who) > 5 else "")
                note = talk_triggers.STEPS[g[1]][2] if mode == "trigger" and g[0] == 0 else ""
                self.rows.append(("head", (f"{title}   ({len(groups[g])} lines)", note)))
                self.rows += [("msg", k) for k in groups[g]]
        self.row_of = {k: i for i, (kind, k) in enumerate(self.rows) if kind == "msg"}
        self.table.clearSpans()
        self.table.setRowCount(len(self.rows))
        bold = QFont()
        bold.setBold(True)
        for i, (kind, v) in enumerate(self.rows):
            if kind == "msg":
                self._fill_row(i, v)
                continue
            it = QTableWidgetItem(v[0])
            if v[1]:
                it.setToolTip(v[1])
            it.setFont(bold)
            it.setFlags(Qt.ItemIsEnabled)
            it.setBackground(QColor(120, 140, 170, 60))
            self.table.setItem(i, 0, it)
            for c in range(1, 4):
                blank = QTableWidgetItem("")
                blank.setFlags(Qt.ItemIsEnabled)
                self.table.setItem(i, c, blank)
            self.table.setSpan(i, 0, 1, 4)
        self._loading = False
        self._filter_msgs()
        first = next((i for i, (kind, _) in enumerate(self.rows) if kind == "msg" and not self.table.isRowHidden(i)), None)
        if first is not None:
            self.table.selectRow(first)
        self._msg_picked()

    def _fill_row(self, i, k):
        mine = self._mod_text(k)
        base = self._base_text(k)
        text = mine if mine is not None else (base or "")
        chance = ""
        changed_chance = False
        if self.base_chances is not None and k.isdigit() and int(k) < len(self.base_chances):
            c = self.chances.get(self.file, {}).get(k)
            changed_chance = c is not None or k in self.exprs.get(self.file, {})
            chance = f"{c if c is not None else self.base_chances[int(k)]}%"
        trig = self._trigger(k)
        when = ", ".join(self._speakers(k)) if self.file.endswith(".mpc") else (trig[1] if trig else "")
        if trig and self.once and int(k) < len(self.once) and trig[0] not in ("free", "none"):
            how = OFTEN_VALUE.get(self.often.get(k), self.once[int(k)])
            if how in (0, 1):
                when += f"  ({talk_triggers.ONCE[how]})"
        cells = [k, chance, when, plain(text)[:200]]
        for c, t in enumerate(cells):
            it = QTableWidgetItem(t)
            if c < 2:
                it.setTextAlignment(Qt.AlignRight | Qt.AlignVCenter)
            if c == 2:
                it.setForeground(QBrush(QColor(90, 110, 150)))
                if trig:
                    it.setToolTip(trig[2])
            if base is None:
                it.setBackground(NEW)
            elif (mine is not None and c not in (1, 2)) or (changed_chance and c == 1) or \
                    (c == 2 and k in self.often and not self.file.endswith(".mpc")):
                it.setBackground(EDITED)
            if not text and base is not None:
                it.setForeground(QBrush(QColor(150, 150, 150)))
            self.table.setItem(i, c, it)

    def _filter_msgs(self):
        t = self.msg_filter.text().lower()
        only = self.only_changed.isChecked()
        head = None
        any_shown = False
        for i, (kind, k) in enumerate(getattr(self, "rows", [])):
            if kind == "head":
                if head is not None:
                    self.table.setRowHidden(head, not any_shown)
                head, any_shown = i, False
                continue
            show = True
            if only:
                show = self._mod_text(k) is not None or k in self.chances.get(self.file, {}) \
                    or k in self.exprs.get(self.file, {}) or bool(self._rules_for(k))
            if show and t:
                show = t == k or t in self.table.item(i, 3).text().lower() or t in self.table.item(i, 2).text().lower()
            self.table.setRowHidden(i, not show)
            any_shown = any_shown or show
        if head is not None:
            self.table.setRowHidden(head, not any_shown)

    def current(self):
        sel = self.table.selectionModel().selectedRows() if self.table.selectionModel() else []
        if not sel or not getattr(self, "rows", None):
            return None
        kind, k = self.rows[sel[0].row()]
        return k if kind == "msg" else None

    def _msg_picked(self):
        k = self.current()
        self._loading = True
        self.details.setEnabled(k is not None)
        if k is not None:
            base = self._base_text(k)
            mine = self._mod_text(k)
            v = self.msgs.get(self.file, {}).get(k)
            self.head.setText(f"<b>{self.files.labels[self.file]}</b> ({self.file}), message <b>{k}</b>"
                              + ("" if base is not None else " — added by this mod"))
            trig = self._trigger(k)
            self.when.setText(("When: " + trig[2]) if trig else "")
            self.when.setVisible(bool(trig))
            self.original.setPlainText(base if base is not None else "(a new message: not in the game)")
            male = self.base_male.get(int(k)) if k.isdigit() else None
            self.male.setText("When playing as a man the game's line is different:\n" + male
                              if male is not None and base is not None and male != base else "")
            self.male.setVisible(bool(self.male.text()))
            self.editor.setPlainText(mine if mine is not None else (base or ""))
            self.eng_only.setChecked(isinstance(v, dict))
            if self.base_chances is not None and k.isdigit() and int(k) < len(self.base_chances):
                c = self.chances.get(self.file, {}).get(k)
                self.chance.setEnabled(True)
                self.chance.setValue(int(c) if c is not None else self.base_chances[int(k)])
            else:
                self.chance.setEnabled(False)
            self.b_del.setEnabled(base is None)
            self._show_often(k)
            self._show_rules(k)
            self._show_expr(k)
            self._show_text(self.editor.toPlainText())
        self._loading = False
        self._undo_state()

    def _show_text(self, text):
        self.preview.setText(preview_html(text, self.data))
        probs = text_problems(text)
        self.problems.setText(("Check: " + "; ".join(probs) + ".") if probs else "")

    def _undo_state(self):
        k = self.current()
        self.b_undo.setEnabled(k is not None and (k in self.msgs.get(self.file, {}) or k in self.chances.get(self.file, {})
                                                  or k in self.exprs.get(self.file, {})
                                                  or (k in self.often and not self.file.endswith(".mpc")))
                               and self._base_text(k) is not None)

    # ---- editing
    def _insert(self, code):
        cur = self.editor.textCursor()
        if "…" in code:
            a, b = code.split("…")
            sel = cur.selectedText()
            cur.insertText(a + sel + b)
        else:
            cur.insertText(code)
        self.editor.setFocus()

    def _text_edited(self):
        if self._loading:
            return
        k = self.current()
        if k is None:
            return
        text = self.editor.toPlainText()
        self._show_text(text)
        base = self._base_text(k)
        file_msgs = self.msgs.setdefault(self.file, {})
        old = file_msgs.get(k)
        if text == base and not self.eng_only.isChecked():
            file_msgs.pop(k, None)
        elif self.eng_only.isChecked():
            v = dict(old) if isinstance(old, dict) else {}
            v[LANG] = text
            if text == base and set(v) == {LANG}:
                file_msgs.pop(k, None)
            else:
                file_msgs[k] = v
        else:
            file_msgs[k] = text
        if not file_msgs:
            self.msgs.pop(self.file, None)
        self._fill_row(self.row_of[k], k)
        self._undo_state()
        self._mark_file()
        self._set_dirty(True)

    def _chance_edited(self, v):
        if self._loading:
            return
        k = self.current()
        if k is None or self.base_chances is None:
            return
        ch = self.chances.setdefault(self.file, {})
        if v == self.base_chances[int(k)]:
            ch.pop(k, None)
        else:
            ch[k] = v
        if not ch:
            self.chances.pop(self.file, None)
        self._fill_row(self.row_of[k], k)
        self._undo_state()
        self._mark_file()
        self._set_dirty(True)

    def _mark_file(self):
        it = self.file_list.currentItem()
        if it is not None:
            on = bool(self.msgs.get(self.file) or self.chances.get(self.file) or self.exprs.get(self.file))
            it.setBackground(EDITED if on else QColor(0, 0, 0, 0))

    def _undo(self):
        k = self.current()
        if k is None:
            return
        self.msgs.get(self.file, {}).pop(k, None)
        self.chances.get(self.file, {}).pop(k, None)
        self.exprs.get(self.file, {}).pop(k, None)
        if not self.file.endswith(".mpc"):
            self.often.pop(k, None)
        for d in (self.msgs, self.chances, self.exprs):
            if self.file in d and not d[self.file]:
                del d[self.file]
        self._fill_row(self.row_of[k], k)
        self._msg_picked()
        self._mark_file()
        self._set_dirty(True)

    def _new_msg(self):
        name, ok = QInputDialog.getText(self, "New message", "A name for the message (letters, digits, _),\n"
                                        "used in your event script in place of a number:")
        name = (name or "").strip()
        if not ok or not name:
            return
        if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name):
            QMessageBox.information(self, "Name", "Use letters, digits and _ (starting with a letter).")
            return
        file_msgs = self.msgs.setdefault(self.file, {})
        if name in file_msgs:
            QMessageBox.information(self, "Name", "This mod already has a message with that name here.")
            return
        file_msgs[name] = ""
        self._fill_msgs()
        self.table.selectRow(self.row_of[name])
        self._mark_file()
        self._set_dirty(True)

    def _del_msg(self):
        k = self.current()
        if k is None or self._base_text(k) is not None:
            return
        self.msgs.get(self.file, {}).pop(k, None)
        if self.file in self.msgs and not self.msgs[self.file]:
            del self.msgs[self.file]
        self._fill_msgs()
        self._mark_file()
        self._set_dirty(True)

    def _set_dirty(self, on):
        self._dirty = on
        self.dirty.emit(on)

    def is_dirty(self):
        return self._dirty

    def save(self):
        if self.mod is None or not self._dirty:
            return True
        empty = [f"{f} {k}" for f, ms in self.msgs.items() for k, v in ms.items() if v == ""]
        if empty:
            QMessageBox.warning(self, "Empty messages", "These new messages have no text yet:\n" + "\n".join(empty))
            return False
        for key, value in (("messages", self.msgs), ("talk_chances", self.chances), ("talk_expressions", self.exprs),
                           ("talk_how_often", dict(sorted(self.often.items(), key=lambda kv: int(kv[0])))),
                           ("talk_rules", self.rules)):
            if value:
                self.mod.doc[key] = copy.deepcopy(value)
            else:
                self.mod.doc.pop(key, None)
        flags = list(self.mod.doc.get("flags", []))
        for f in self.new_flags:
            if f not in flags:
                flags.append(f)
        if flags:
            self.mod.doc["flags"] = flags
        self.new_flags = []
        self.mod.save()
        self._set_dirty(False)
        return True


# ---- how often (talk lines: main.dol's table, by line number)

def _show_often(self, k):
    loading, self._loading = self._loading, True
    ok = self.once is not None and not self.file.endswith(".mpc") and k.isdigit() and int(k) < len(self.once)
    trig = self._trigger(k) if ok else None
    ok = ok and trig is not None and trig[0] not in ("free", "none")
    self.often_box.setEnabled(ok)
    self.often_group.setEnabled(ok and self.group.currentData() == "trigger")
    if ok:
        game = self.once[int(k)]
        for i, (label, v, _) in enumerate(OFTEN):
            self.often_box.setItemText(i, label + ("  (the game's)" if v == game else ""))
        cur = OFTEN_VALUE.get(self.often.get(k), game)
        self.often_box.setCurrentIndex(max(self.often_box.findData(cur), 0))
    self._loading = loading


def _set_often(self, k, v):
    """Record line k's how-often value v (0/1/255); False if the line has no rule to change."""
    if self.once is None or not k.isdigit() or int(k) >= len(self.once):
        return False
    if v == self.once[int(k)]:
        self.often.pop(k, None)
    else:
        self.often[k] = OFTEN_KEY[v]
    return True


def _often_edited(self, _i=None):
    if self._loading:
        return
    k = self.current()
    v = self.often_box.currentData()
    if k is None or v is None or not self._set_often(k, v):
        return
    self._fill_row(self.row_of[k], k)
    self.when.setText("When: " + self._trigger(k)[2])
    self._undo_state()
    self._set_dirty(True)


def _often_for_group(self):
    k = self.current()
    v = self.often_box.currentData()
    if k is None or v is None or self.group.currentData() != "trigger":
        return
    step = self._trigger(k)[0]
    lines = [x for kind, x in self.rows if kind == "msg" and x.isdigit() and int(x) in self.base
             and self._trigger(x)[0] == step]
    title = talk_triggers.STEPS[talk_triggers.STEP_ORDER[step]][1]
    if QMessageBox.question(self, "How often", f"Make all {len(lines)} lines of “{title}” "
                            f"{OFTEN[[o[1] for o in OFTEN].index(v)][0].lower()}?\n\nThis applies to these line "
                            "numbers in every villager's talk file.") != QMessageBox.Yes:
        return
    for x in lines:
        self._set_often(x, v)
        self._fill_row(self.row_of[x], x)
    self.when.setText("When: " + self._trigger(k)[2])
    self._undo_state()
    self._set_dirty(True)


def _show_rules(self, k):
    self.rule_list.clear()
    for i, r in self._rules_for(k):
        it = QListWidgetItem(rules_mod.describe(r))
        it.setData(Qt.UserRole, i)
        self.rule_list.addItem(it)
    self.rules_box.setEnabled(k.isdigit() and int(k) in self.base)


def _rule_dialog(self, rule):
    from .talk_rules import RuleDialog
    k = self.current()
    v = self._villager()
    name = self.data.villagers().get(v) or f"villager {v}"
    dlg = RuleDialog(self.data, rule, v, name, int(k), self)
    if dlg.exec() != QDialog.Accepted:
        return None
    r = dlg.result_rule()
    if r.get("how_often") == "once" and not r.get("flag"):
        taken = set(self.mod.doc.get("flags", [])) | set(self.new_flags)
        base = f"talk_{v}_{k}"
        name, n = base, 2
        while name in taken:
            name, n = f"{base}_{n}", n + 1
        self.new_flags.append(name)
        r["flag"] = "@" + name
    elif r.get("how_often") != "once":
        r.pop("flag", None)
    return r


def _rules_changed(self, k):
    self._fill_msgs()                      # (the line may move to or from the "Your rules" group)
    self.table.selectRow(self.row_of[k])
    self._show_rules(k)
    trig = self._trigger(k)
    self.when.setText(("When: " + trig[2]) if trig else "")
    self._set_dirty(True)


def _add_rule(self):
    k = self.current()
    if k is None or not k.isdigit():
        return
    r = self._rule_dialog({"who": self._villager(), "line": int(k), "chance": 100, "how_often": "day"})
    if r is not None:
        self.rules.append(r)
        self._rules_changed(k)


def _edit_rule(self):
    k = self.current()
    it = self.rule_list.currentItem() or (self.rule_list.item(0) if self.rule_list.count() == 1 else None)
    if k is None or it is None:
        return
    i = it.data(Qt.UserRole)
    r = self._rule_dialog(self.rules[i])
    if r is not None:
        self.rules[i] = r
        self._rules_changed(k)


def _remove_rule(self):
    k = self.current()
    it = self.rule_list.currentItem()
    if k is None or it is None:
        return
    del self.rules[it.data(Qt.UserRole)]
    self._rules_changed(k)


for _f in (_show_rules, _rule_dialog, _rules_changed, _add_rule, _edit_rule, _remove_rule):
    setattr(DialogueEditor, _f.__name__, _f)

DialogueEditor._show_often = _show_often
DialogueEditor._set_often = _set_often
DialogueEditor._often_edited = _often_edited
DialogueEditor._often_for_group = _often_for_group


# ---- expressions (talk lines' emote presets)

def _cur_emote(self, k):
    v = self.exprs.get(self.file, {}).get(k)
    if v is not None:
        return int(v)
    if self.base_emotes is not None and k.isdigit() and int(k) < len(self.base_emotes):
        return self.base_emotes[int(k)]
    return None


def _show_expr(self, k):
    if self.emote_presets is None:
        return
    loading, self._loading = self._loading, True
    self.expr.clear()
    cur = self._cur_emote(k)
    ok = cur is not None and k.isdigit() and int(k) < len(self.base_emotes)
    self.expr.setEnabled(ok)
    if ok:
        base = self.base_emotes[int(k)]
        for n, p in enumerate(self.emote_presets):
            if n and n != cur and all(p.get(f, -1) < 0 for f in ("face", "motion", "effect", "sound")):
                continue   # empty preset
            label = f"{n}: {motions.emote_text(p)}" + ("  (the game's)" if n == base else "")
            self.expr.addItem(label, n)
        self.expr.setCurrentIndex(max(self.expr.findData(cur), 0))
    self._loading = loading
    self._show_face()


def _show_face(self):
    """The face of the chosen preset beside the Expression box."""
    self.face.clear()
    n = self.expr.currentData()
    if n is None or self.emote_presets is None or not 0 <= n < len(self.emote_presets):
        return
    f = self.emote_presets[n].get("face", -1)
    if f < 0:
        self.face.setText("(face\nunchanged)")
        return
    pm = self.files.face(self.file, f)
    if pm is None:
        self.face.setText("(no face\npreview)")
        return
    self.face.setPixmap(pm.scaled(self.face.width(), self.face.height(), Qt.KeepAspectRatio, Qt.SmoothTransformation))


def _expr_edited(self, _i=None):
    if self._loading:
        return
    self._show_face()
    k = self.current()
    if k is None or self.emote_presets is None or not k.isdigit():
        return
    v = self.expr.currentData()
    if v is None:
        return
    ex = self.exprs.setdefault(self.file, {})
    if v == self.base_emotes[int(k)]:
        ex.pop(k, None)
    else:
        ex[k] = v
    if not ex:
        self.exprs.pop(self.file, None)
    self._fill_row(self.row_of[k], k)
    self._undo_state()
    self._mark_file()
    self._set_dirty(True)


for _f in (_cur_emote, _show_expr, _show_face, _expr_edited):
    setattr(DialogueEditor, _f.__name__, _f)
