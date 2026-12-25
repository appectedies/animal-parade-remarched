"""The standalone Mod Manager's setup window: your disc, your Dolphin. It also is its Settings."""

import re
import shutil
from pathlib import Path

from PySide6.QtCore import QProcess
from PySide6.QtWidgets import (QComboBox, QDialog, QFileDialog, QFormLayout, QHBoxLayout, QLabel, QLineEdit,
                               QMessageBox, QProgressBar, QPushButton, QVBoxLayout)

from . import dolphin
from .env import HERE, data_folder

RVZ_HELP = ("This kind of image can only be read with Dolphin's own tool, which wasn't found beside your Dolphin.\n\n"
            "In Dolphin, right-click the game and choose Convert File… to make an ISO, then pick that here. Or choose "
            "Properties > Filesystem, right-click the disc, Extract Entire Disc…, and pick that folder.")


class SetupDialog(QDialog):
    def __init__(self, env, parent=None):
        super().__init__(parent)
        self.env, self.proc, self._tail = env, None, ""
        self.setWindowTitle("Animal Parade Mod Manager: setup")
        self.resize(760, 0)
        lay = QVBoxLayout(self)
        intro = QLabel("The Mod Manager needs your own copy of <b>Harvest Moon: Animal Parade</b> (USA), as a disc image "
                       "or a folder extracted with Dolphin. It only reads it: your copy is never changed.")
        intro.setWordWrap(True)
        lay.addWidget(intro)
        form = QFormLayout()
        lay.addLayout(form)

        self.game = QLineEdit(env.disc_image or (str(Path(env.game_files).parent) if env.game_files else ""))
        self.game.setPlaceholderText("Your disc image (ISO, WBFS, RVZ…) or extracted folder")
        self.b_image, self.b_folder = QPushButton("Disc image…"), QPushButton("Folder…")
        self.b_image.clicked.connect(self._pick_image)
        self.b_folder.clicked.connect(self._pick_folder)
        form.addRow("Game", self._row(self.game, self.b_image, self.b_folder))

        self.program = QComboBox()
        self.program.setEditable(True)
        self.program.setInsertPolicy(QComboBox.NoInsert)
        programs = dolphin.find_programs()
        if env.dolphin_program and env.dolphin_program not in programs:
            programs.insert(0, env.dolphin_program)
        for p in programs:
            self.program.addItem(dolphin.describe(p), p)
        self.program.setCurrentIndex(programs.index(env.dolphin_program) if env.dolphin_program in programs else
                                     0 if programs else -1)
        self.program.lineEdit().setPlaceholderText("Dolphin's program (Dolphin.exe on Windows)")
        self.b_program = QPushButton("Browse…")
        self.b_program.clicked.connect(self._pick_program)
        form.addRow("Dolphin", self._row(self.program, self.b_program))

        self.user = QLineEdit(env.dolphin or str(dolphin.user_folder(self.chosen_program())))
        self.user.setToolTip("Where the built mods go (its Load folder). In Dolphin: File > Open User Folder")
        self.b_user = QPushButton("Browse…")
        self.b_user.clicked.connect(lambda: self._pick_dir(self.user, "Dolphin's user folder"))
        form.addRow("Dolphin's folder", self._row(self.user, self.b_user))
        self.program.currentTextChanged.connect(
            lambda: self.user.setText(str(dolphin.user_folder(self.chosen_program()))))

        self.mods = QLineEdit(env.mods)
        self.b_mods = QPushButton("Browse…")
        self.b_mods.clicked.connect(lambda: self._pick_dir(self.mods, "Mods folder"))
        form.addRow("Mods folder", self._row(self.mods, self.b_mods))

        self.note = QLabel("A disc image is unpacked once, which takes about 2 GB and a minute or two.")
        self.note.setWordWrap(True)
        lay.addWidget(self.note)
        self.bar = QProgressBar()
        self.bar.setVisible(False)
        lay.addWidget(self.bar)
        row = QHBoxLayout()
        row.addStretch(1)
        self.b_cancel, self.b_ok = QPushButton("Cancel"), QPushButton("OK")
        self.b_ok.setDefault(True)
        self.b_cancel.clicked.connect(self.reject)
        self.b_ok.clicked.connect(self.start)
        row.addWidget(self.b_cancel)
        row.addWidget(self.b_ok)
        lay.addLayout(row)
        self.inputs = [self.game, self.b_image, self.b_folder, self.program, self.b_program, self.user, self.b_user,
                       self.mods, self.b_mods, self.b_ok]

    @staticmethod
    def _row(*widgets):
        row = QHBoxLayout()
        for i, w in enumerate(widgets):
            row.addWidget(w, 0 if i else 1)
        return row

    def chosen_program(self):
        i = self.program.findText(self.program.currentText())
        return self.program.itemData(i) if i >= 0 else self.program.currentText().strip()

    # ---- choosing
    def _pick_image(self):
        types = " ".join(f"*{e} *{e.upper()}" for e in dolphin.IMAGES)
        p, _ = QFileDialog.getOpenFileName(self, "Your disc image", str(Path(self.game.text() or Path.home()).parent),
                                           f"Wii disc images ({types});;All files (*)")
        if p:
            self.game.setText(p)

    def _pick_folder(self):
        self._pick_dir(self.game, "The extracted disc (the folder holding files and sys)")

    def _pick_dir(self, edit, title):
        p = QFileDialog.getExistingDirectory(self, title, edit.text())
        if p:
            edit.setText(p)

    def _pick_program(self):
        p, _ = QFileDialog.getOpenFileName(self, "Dolphin's program", "",
                                           "Dolphin (Dolphin.exe)" if dolphin.WINDOWS else "All files (*)")
        if p:
            self.program.setEditText(p)

    # ---- doing it
    def problem(self, text):
        QMessageBox.warning(self, "Setup", text)

    def start(self):
        text = self.game.text().strip()
        if not text:
            return self.problem("Choose your game first: a disc image, or a folder extracted with Dolphin.")
        path = Path(text).expanduser()
        if not path.exists():
            return self.problem(f"{path} doesn't exist.")
        program = self.chosen_program()
        if program and not dolphin.program_exists(program):
            return self.problem(f"{program} doesn't exist. Choose Dolphin's program, or leave it empty: you can still "
                                "make mods, and start them from Dolphin yourself.")
        if not self.user.text().strip():
            return self.problem("Choose Dolphin's folder: the mods are built into it.")
        if path.is_dir():
            folder = dolphin.find_game_folder(path)
            if folder is None:
                return self.problem("That folder isn't an extracted disc: it should hold the folders files and sys "
                                    "(or a DATA folder with those inside).")
            return self.finish(folder, "")
        # an image that was unpacked before
        own = data_folder() / "game"
        if str(path) == self.env.disc_image and dolphin.find_game_folder(own) and not dolphin.check_folder(own):
            return self.finish(own, str(path))
        found = dolphin.image_id(path)
        if found and found != dolphin.GAME_ID:
            return self.problem(dolphin.wrong_game(found))
        self.tmp = data_folder() / "game.partial"
        cmd = dolphin.extract_command(path, self.tmp, dolphin.find_wit(HERE), dolphin.tool_command(program))
        if cmd is None:
            return self.problem(RVZ_HELP)
        data_folder().mkdir(parents=True, exist_ok=True)
        if self.tmp.exists():
            shutil.rmtree(self.tmp)   # (left by a setup that was stopped)
        free = shutil.disk_usage(data_folder()).free
        if free < dolphin.EXTRACTED_SIZE:
            return self.problem(f"Unpacking the disc needs about 2.3 GB in {data_folder()}, and {free / 1e9:.1f} GB is "
                                "free there.")
        self.image = str(path)
        self._busy(True)
        self.proc = QProcess(self)
        self.proc.setProcessChannelMode(QProcess.MergedChannels)
        self.proc.readyReadStandardOutput.connect(self._output)
        self.proc.finished.connect(self._extracted)
        self.proc.errorOccurred.connect(self._not_started)
        self.proc.start(cmd[0], cmd[1:])

    def _busy(self, on):
        for w in self.inputs:
            w.setEnabled(not on)
        self.bar.setRange(0, 0)   # (moving, until the program says how far it is)
        self.bar.setVisible(on)
        self.note.setText("Unpacking your disc…" if on else "")

    def _output(self):
        self._tail = (self._tail + bytes(self.proc.readAllStandardOutput()).decode("utf-8", "replace"))[-3000:]
        m = re.findall(r"(\d+)%", self._tail)
        if m:
            self.bar.setRange(0, 100)
            self.bar.setValue(min(100, int(m[-1])))

    def _not_started(self, error):
        if error == QProcess.FailedToStart:
            why, self.proc = self.proc.errorString(), None
            self._busy(False)
            self.problem(f"The disc couldn't be unpacked: {why}")

    def _extracted(self, code, status):
        self._output()
        self.proc = None
        self._busy(False)
        folder = dolphin.find_game_folder(self.tmp)
        if status != QProcess.NormalExit or code or folder is None:
            shutil.rmtree(self.tmp, ignore_errors=True)
            return self.problem("The disc couldn't be unpacked.\n\n" + self._tail.strip()[-800:])
        wrong = dolphin.check_folder(folder)
        if wrong:
            shutil.rmtree(self.tmp, ignore_errors=True)
            return self.problem(wrong)
        own = data_folder() / "game"
        try:
            if own.exists():
                shutil.rmtree(own)   # (the copy made by an earlier setup)
            folder.rename(own)
        except OSError as e:
            return self.problem(f"The unpacked game couldn't be put in place: {e}")
        if self.tmp.exists():
            shutil.rmtree(self.tmp, ignore_errors=True)
        self.finish(own, self.image)

    def finish(self, folder, image):
        wrong = dolphin.check_folder(folder)
        if wrong:
            return self.problem(wrong)
        e = self.env
        e.game_files, e.disc_image = str(folder / "files"), image
        e.dolphin_program, e.dolphin = self.chosen_program(), self.user.text().strip()
        e.mods = self.mods.text().strip() or e.mods
        try:
            Path(e.mods).mkdir(parents=True, exist_ok=True)
            e.save()
        except OSError as err:
            return self.problem(f"The settings couldn't be saved: {err}")
        self.accept()

    def reject(self):
        if self.proc is not None:
            proc, self.proc = self.proc, None
            proc.finished.disconnect()
            proc.errorOccurred.disconnect()
            proc.kill()
            proc.waitForFinished(3000)
            shutil.rmtree(self.tmp, ignore_errors=True)
        super().reject()
