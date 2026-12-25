"""Dolphin and the disc, for the standalone Mod Manager: where Dolphin and its folder are, reading a
disc image, and the small file that starts the game with the mods on. No windows here.

A Dolphin program is a path, or FLATPAK for the one from Flathub.
"""

import hashlib
import json
import os
import re
import shutil
from pathlib import Path

WINDOWS = os.name == "nt"
FLATPAK_ID = "org.DolphinEmu.dolphin-emu"
FLATPAK = f"flatpak:{FLATPAK_ID}"

GAME_ID = "RBIEE9"
DOL_SHA256 = "eb6a7be2cedc51a8ac8b0cd02bca71799d575fc2c84afd453f08da7f6f6dd38f"
EXTRACTED_SIZE = 2_300_000_000   # what an extracted copy needs, with some room
IMAGES = (".iso", ".wbfs", ".rvz", ".wia", ".gcz", ".ciso", ".wdf")
ONLY_DOLPHIN = (".rvz", ".gcz")   # wit can't read these

SECTION, OPTION = "Animal Parade mods", "apmod"   # as apmod.py writes them in the patch


# ---- where Dolphin is

def _registry(key, name):
    import winreg
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key) as k:
            return winreg.QueryValueEx(k, name)[0]
    except OSError:
        return None


def _windows_folder(name, fallback):
    """One of the player's own folders (Documents, Desktop...), which may have been moved."""
    p = _registry(r"Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders", name)
    return Path(os.path.expandvars(p)) if p else Path.home() / fallback


def is_flatpak(program):
    return program == FLATPAK


def user_folder(program=""):
    """Dolphin's user folder (the one holding Load/), found in the order Dolphin itself looks."""
    home = Path.home()
    if is_flatpak(program):
        return home / ".var/app" / FLATPAK_ID / "data/dolphin-emu"
    beside = Path(program).resolve().parent if program else None
    if beside and (beside / "portable.txt").is_file():
        return beside / "User"
    if WINDOWS:
        key = r"Software\Dolphin Emulator"
        if beside and str(_registry(key, "LocalUserConfig") or "0") not in ("0", ""):
            return beside / "User"
        chosen = _registry(key, "UserConfigPath")
        if chosen:
            return Path(chosen)
        old = _windows_folder("Personal", "Documents") / "Dolphin Emulator"
        if old.is_dir():
            return old
        return Path(os.environ.get("APPDATA", home / "AppData/Roaming")) / "Dolphin Emulator"
    if os.environ.get("DOLPHIN_EMU_USERPATH"):
        return Path(os.environ["DOLPHIN_EMU_USERPATH"])
    if (home / ".dolphin-emu").is_dir():
        return home / ".dolphin-emu"
    return Path(os.environ.get("XDG_DATA_HOME") or home / ".local/share") / "dolphin-emu"


def find_programs():
    """The Dolphins found on this computer, likeliest first."""
    found = []
    home = Path.home()
    if WINDOWS:
        places = [Path(os.environ[v]) for v in ("ProgramFiles", "ProgramW6432", "ProgramFiles(x86)") if os.environ.get(v)]
        if os.environ.get("LOCALAPPDATA"):
            places.append(Path(os.environ["LOCALAPPDATA"]) / "Programs")
        places += [_windows_folder("Desktop", "Desktop"), home / "Downloads",
                   _windows_folder("Personal", "Documents"), home, Path(os.environ.get("SystemDrive", "C:") + "\\")]
        for place in places:
            for pattern in ("Dolphin*/Dolphin.exe", "Dolphin*/*/Dolphin.exe"):
                try:
                    found += [str(p) for p in sorted(place.glob(pattern))]
                except OSError:
                    pass   # (a folder that can't be read)
    else:
        exe = shutil.which("dolphin-emu") or shutil.which("dolphin-emu-qt")
        if exe:
            found.append(exe)
        if any((base / "app" / FLATPAK_ID).is_dir() for base in
               (Path("/var/lib/flatpak"), home / ".local/share/flatpak")):
            found.append(FLATPAK)
    return list(dict.fromkeys(found))


def describe(program):
    return "Dolphin from Flathub" if is_flatpak(program) else program


def program_exists(program):
    return bool(program) and (is_flatpak(program) or Path(program).is_file())


def play_command(program, start_file):
    if is_flatpak(program):
        return ["flatpak", "run", FLATPAK_ID, "-e", str(start_file)]
    return [program, "-e", str(start_file)]


def tool_command(program):
    """Dolphin's own command-line tool, which reads every kind of image Dolphin does, or None."""
    if is_flatpak(program):
        return ["flatpak", "run", "--command=dolphin-tool", "--filesystem=host", FLATPAK_ID]
    if program:
        tool = Path(program).resolve().with_name("DolphinTool.exe" if WINDOWS else "dolphin-tool")
        if tool.is_file():
            return [str(tool)]
    tool = shutil.which("dolphin-tool")
    return [tool] if tool else None


# ---- the disc

def find_game_folder(path):
    """The folder holding files/ and sys/ for an extracted copy (path, its DATA/, or the folder above
    a files/ folder), or None."""
    path = Path(path)
    for cand in (path, path / "DATA", path.parent):
        if (cand / "sys/boot.bin").is_file() and (cand / "files/param_la").is_dir():
            return cand
    return None


def image_id(path):
    """The game ID written in a disc image, or None where it can't be read without unpacking."""
    where = {".iso": 0, ".wbfs": 0x200, ".rvz": 0x58, ".wia": 0x58, ".ciso": 0x8000}.get(Path(path).suffix.lower())
    if where is None:
        return None
    try:
        with open(path, "rb") as f:
            f.seek(where)
            got = f.read(6)
    except OSError:
        return None
    return got.decode("ascii") if re.fullmatch(rb"[A-Z0-9]{6}", got) else None


def wrong_game(game_id):
    return (f"This is another game or version ({game_id}). The mods need the USA disc of "
            f"Harvest Moon: Animal Parade ({GAME_ID}).")


def check_folder(folder):
    """What's wrong with an extracted copy ("" if nothing)."""
    folder = Path(folder)
    try:
        game_id = (folder / "sys/boot.bin").read_bytes()[:6].decode("ascii", "replace")
        if game_id != GAME_ID:
            return wrong_game(game_id)
        if hashlib.sha256((folder / "sys/main.dol").read_bytes()).hexdigest() != DOL_SHA256:
            return ("This copy's program (main.dol) isn't the USA disc's own. The mods need an unmodified disc: "
                    "one that already has a mod or cheat built in won't work.")
    except OSError as e:
        return f"The game's files can't be read: {e}"
    return ""


def find_wit(app):
    """wit (Wiimms ISO Tools): the release's own, else an installed one."""
    own = Path(app).parent / "bin" / ("wit.exe" if WINDOWS else "wit")
    return str(own) if own.is_file() else shutil.which("wit")


def extract_command(image, dest, wit, tool):
    """The command that unpacks image into dest, or None when nothing here can read it."""
    if wit and Path(image).suffix.lower() not in ONLY_DOLPHIN:
        return [wit, "extract", str(image), "--psel", "data", "-D", str(dest), "-o", "-P"]
    if tool:
        return tool + ["extract", "-i", str(image), "-o", str(dest), "-p", "DATA"]
    return None


# ---- playing

def write_start_file(path, base, dolphin, title="Animal Parade with mods"):
    """The file Dolphin starts the game from with the built mods on (its "game mod descriptor"). base
    is the disc image, or an extracted copy's folder; dolphin the folder the patch was built into."""
    base = Path(base)
    if base.is_dir():
        base = base / "sys/main.dol"
    root = Path(dolphin) / "Load/Riivolution"
    doc = {"type": "dolphin-game-mod-descriptor", "version": 1, "base-file": base.as_posix(), "display-name": title,
           "riivolution": {"patches": [{
               "xml": (root / "riivolution/apmod.xml").as_posix(), "root": root.as_posix(),
               "options": [{"section-name": SECTION, "option-id": OPTION, "option-name": "", "choice": 1}]}]}}
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(doc, ensure_ascii=False, indent=1) + "\n", encoding="utf-8")
    return path
