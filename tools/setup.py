#!/usr/bin/env python3
"""Set up Animal Parade Remarched from your own copy of the game:

    python3 tools/setup.py GAME      (or --game=GAME)

GAME is your disc image (.iso, .wbfs, .ciso, .wia, ...) or an already extracted copy (a folder
holding files/ and sys/, or one holding DATA/ with those inside). The setup checks that it is the
USA release (RBIEE9) with the exact main.dol the port was made from, extracts it if it is an image
(with Wiimms ISO Tools, `wit`: bin/wit in a release, else an installed one), translates the game, builds it, and writes play.sh. Run it again
after updating the port: it redoes only what changed (and then GAME may be left out: the copy
extracted to game/ the first time is used).

It builds in one of two ways:
- with the prebuilt kit (kit/, made by tools/build-kit.sh) and the bundled Zig compiler (zig/):
  nothing else needs installing. Used when both are there (or --kit / --zig name them).
- otherwise from source with CMake and the system's C++ compiler (for developers).

Nothing of the game is downloaded or shared: everything is made from your copy, on this computer.

Options:
  --work DIR        where everything the setup makes goes: the extracted game, the translated and
                    built game, logs, the game's config, play.sh and (when it isn't this folder) the
                    mods folder. Default: this folder. A read-only install (an AppImage) uses another.
  --dest DIR        where an image is extracted (default: game/ in the work folder)
  --jobs N          compile jobs (default: all cores)
  --kit DIR         the prebuilt kit (default: kit/)
  --zig PATH        the Zig compiler (default: zig/zig)
  --recompiler PATH the recompiler (default: bin/nwiirecomp, else NWiiRecomp's own build)
  --cmake           build from source with CMake even when a kit is there
  --check           only check GAME and say what setup would do
  --launcher        progress as "progress <0-1> <text>" lines and wrong copies as
                    "wrong-input game <reason>" (for launchers such as RecompLauncher)
  --moved           the work folder was moved: write the paths in its files again, build nothing

Exit codes: 0 done, 2 wrong game copy, 1 anything else (the message says what).
"""
import sys

# this folder holds helper scripts: keep them from shadowing standard modules
sys.path = [p for p in sys.path if p and __import__("os").path.abspath(p) != __import__("os").path.dirname(__import__("os").path.abspath(__file__))]

import argparse
import filecmp
import hashlib
import json
import os
import re
import shutil
import subprocess
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
GAME_ID = "RBIEE9"
DOL_SIZE = 5078016
DOL_SHA256 = "eb6a7be2cedc51a8ac8b0cd02bca71799d575fc2c84afd453f08da7f6f6dd38f"
BASE_CONFIG = ROOT / "animal-parade-config.toml"
# where the setup writes (set_work): everything it makes, apart from the program files in ROOT
WORK = ROOT
GAME_CONFIG = WORK / "game-config.toml"     # the base config with your game folder filled in
OUT = WORK / "out-nwii"
STAGING = WORK / "out-nwii.staging"
LOGS = WORK / "logs"


def set_work(folder):
    global WORK, GAME_CONFIG, OUT, STAGING, LOGS
    WORK = folder
    GAME_CONFIG, OUT, STAGING, LOGS = (WORK / "game-config.toml", WORK / "out-nwii", WORK / "out-nwii.staging",
                                       WORK / "logs")
WINDOWS = os.name == "nt"
EXE = ".exe" if WINDOWS else ""   # (programs' names on Windows: wit.exe, zig.exe, AnimalParade.exe)
IMAGE_TYPES = {".iso", ".wbfs", ".ciso", ".wia", ".wdf", ".gcz", ".wbi"}
KIT_TARGET = ["-target", "x86_64-linux-gnu.2.31"]   # what tools/build-kit.sh builds the kit for

# share of the whole setup each step takes (roughly, on a desktop PC)
STEPS = [("check", 0.01), ("extract", 0.07), ("recompiler", 0.12), ("translate", 0.05),
         ("configure", 0.08), ("build", 0.67)]


class WrongInput(Exception):
    pass


class Failed(Exception):
    pass


class Progress:
    def __init__(self, launcher):
        self.launcher = launcher
        self.step = None
        self.lock = threading.Lock()

    def begin(self, step, text):
        self.step = step
        self.say(0.0, text)

    def say(self, frac, text):
        """frac: how far the current step is (0-1)."""
        names = [s for s, _ in STEPS]
        before = sum(w for _, w in STEPS[:names.index(self.step)])
        total = min(1.0, before + dict(STEPS)[self.step] * max(0.0, min(1.0, frac)))
        with self.lock:
            if self.launcher:
                print(f"progress {total:.3f} {text}", flush=True)
            else:
                print(f"[{total * 100:3.0f}%] {text}", flush=True)

    def note(self, text):
        if not self.launcher:
            print(f"       {text}", flush=True)


def need(program, why):
    path = shutil.which(program)
    if not path:
        raise Failed(f"{program} is needed ({why}) but wasn't found. Install it and run the setup again.")
    return path


def find_wit():
    """The release's own copy of wit (bin/wit, Wiimms ISO Tools, unmodified), else one installed."""
    bundled = ROOT / f"bin/wit{EXE}"
    if bundled.is_file() and (WINDOWS or os.access(bundled, os.X_OK)):
        return str(bundled)
    if shutil.which("wit"):
        return shutil.which("wit")
    raise Failed("wit (Wiimms ISO Tools, https://wit.wiimm.de) is needed to read a disc image but wasn't "
                 "found. Install it, or extract the disc with Dolphin instead (right-click the game, "
                 "Properties, Filesystem, right-click the disc, Extract Entire Disc) and give the setup "
                 "that folder.")


def run(cmd, log, cwd=ROOT, on_line=None):
    """Runs cmd, writing its output to log; on_line(line) sees each line. Raises Failed with the
    log's last lines when it fails."""
    log.parent.mkdir(parents=True, exist_ok=True)
    with open(log, "w") as out:
        p = subprocess.Popen([str(c) for c in cmd], cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, errors="replace")
        for line in p.stdout:
            out.write(line)
            if on_line:
                on_line(line)
        p.wait()
    if p.returncode:
        tail = "".join(open(log, errors="replace").readlines()[-15:])
        raise Failed(f"{Path(str(cmd[0])).name} failed (exit {p.returncode}); the end of {log}:\n{tail}")


# ---- the game copy

def find_game_folder(path):
    """The folder holding files/ and sys/ for an extracted copy, or None."""
    for cand in (path, path / "DATA"):
        if (cand / "sys/boot.bin").is_file() and (cand / "files").is_dir():
            return cand
    return None


def last_game_folder():
    """The extracted copy the last setup used (the config's input_game_dir), if it is still there:
    a copy extracted elsewhere (Dolphin's) isn't in the work folder's game/."""
    if not GAME_CONFIG.is_file():
        return None
    m = re.search(r'(?m)^input_game_dir = "([^"]*)"', GAME_CONFIG.read_text())
    return Path(m.group(1)) if m and find_game_folder(Path(m.group(1))) else None


def check_folder(folder):
    game_id = (folder / "sys/boot.bin").read_bytes()[:6].decode("ascii", "replace")
    if game_id != GAME_ID:
        raise WrongInput(f"this is another game or version ({game_id}): the port needs the USA disc of "
                         f"Harvest Moon: Animal Parade ({GAME_ID})")
    dol = folder / "sys/main.dol"
    if not dol.is_file() or dol.stat().st_size != DOL_SIZE or \
            hashlib.sha256(dol.read_bytes()).hexdigest() != DOL_SHA256:
        raise WrongInput("this copy's main.dol isn't the one the port was made from (another revision, or "
                         "a modified copy): the port needs an unmodified USA disc")


def image_id(image, wit):
    r = subprocess.run([wit, "id6", str(image)], capture_output=True, text=True)
    ids = re.findall(r"\b[A-Z0-9]{6}\b", r.stdout)
    return ids[0] if r.returncode == 0 and ids else None


def extract(image, dest, wit, progress):
    """wit extracts the game partition, so dest gets files/ and sys/ (plus wit's own small files)."""
    tmp = dest.with_name(dest.name + ".partial")
    if tmp.exists():
        shutil.rmtree(tmp)

    def line(text):
        m = re.search(r"(\d+)%", text)
        if m:
            progress.say(int(m.group(1)) / 100, "Extracting the game")
    run([wit, "extract", str(image), "--psel", "data", "-D", str(tmp), "-o", "-P"],
        LOGS / "setup-extract.log", on_line=line)
    if not find_game_folder(tmp):
        raise Failed(f"wit didn't produce files/ and sys/ in {tmp}: see {LOGS / 'setup-extract.log'}")
    if dest.exists():
        shutil.rmtree(dest)
    tmp.rename(dest)
    return find_game_folder(dest)


# ---- translating

def on_steam_deck():
    """A Steam Deck (APR_DECK=1 or 0 says so instead)."""
    if os.environ.get("APR_DECK") in ("0", "1"):
        return os.environ["APR_DECK"] == "1"
    dmi = Path("/sys/devices/virtual/dmi/id")
    try:
        return ((dmi / "sys_vendor").read_text().strip() == "Valve"
                and (dmi / "product_name").read_text().strip() in ("Jupiter", "Galileo"))
    except OSError:
        return False


# the Steam Deck's settings in place of the base config's (a desktop PC's): its GPU draws 2x in time
# (not 3x), and its CPU can't draw the scene twice a tick in town
DECK_SETTINGS = [
    (r"^internal_resolution = .*$",
     "internal_resolution = 2   # Steam Deck: 2x the Wii's 640x480 (1280x960, about its screen) (set by tools/setup.py)"),
    (r"^# fullscreen = true .*$", "fullscreen = true         # Steam Deck (set by tools/setup.py)"),
    (r'^# smoothing_method = "renderer"$', 'smoothing_method = "renderer"   # Steam Deck (set by tools/setup.py)'),
]


# The bundled mods as earlier releases (v0.1.5, v0.1.6) put them in a work folder, before the setup kept
# its own record (bundled-mods.json there): {mod: {file: [digests]}}. A copy that still matches wasn't edited.
OLD_BUNDLED = {
    "hd-textures": {"mod.json": ["48a8e6f8b26ea73e"]},
    "same-sex-romance": {"make.py": ["fd05be371d43a0ca", "31e8d45cabd9858e"],
        "mod.json": ["8dd174e80e45ae91", "7cb09fe50faca94e"],
        "romance.lua": ["d498d36ec2dc77f3", "9f97cf77edf2da8d"]},
    "tot-heights": {"mod.json": ["60efc4219961178a", "b206dc718332e5cd"], "heights.lua": ["b5578d1f6d2f39f3"]},
    "unlimited-barn-types": {"mod.json": ["5b1406fb9b41776f"]},
    "test-same-sex-proposal": {"mod.json": ["b8ecf4536e37a8c7"], "test.lua": ["37553c950a55e448"]},
}


def mod_digest(path):
    """What a mod's file holds; for mod.json, apart from the player's own on/off switch and order."""
    data = path.read_bytes()
    if path.name == "mod.json":
        try:
            doc = json.loads(data)
            data = json.dumps({k: v for k, v in doc.items() if k not in ("enabled", "priority")}, sort_keys=True).encode()
        except ValueError:
            pass
    return hashlib.sha256(data).hexdigest()[:16]


def keep_choices(text, old):
    """A new mod.json's text with the old one's "enabled" and "priority"."""
    new = json.loads(text)
    for key in ("enabled", "priority"):
        if key not in old or old[key] == new.get(key):
            continue
        value = json.dumps(old[key])
        text, n = re.subn(rf'(?m)^( *"{key}": *)[^,\n]+', rf'\g<1>{value}', text, count=1)
        if not n:
            text = text.replace("{", "{\n \"" + key + "\": " + value + ",", 1)
    return text


def update_bundled_mods(source, mods, record):
    """The bundled mods into the player's mods folder: all of them the first time; after an update, the
    ones the player hasn't edited are brought up to date. Their on/off switch and order, files added to
    them (a texture pack) and edited or removed mods stay as they are."""
    shipped = {d.name: {f.relative_to(d).as_posix(): f for f in sorted(d.rglob("*"))
                        if f.is_file() and "__pycache__" not in f.parts} for d in sorted(source.iterdir()) if d.is_dir()}
    try:
        had = json.loads(record.read_text())
    except (OSError, ValueError):
        had = {}
    mods.mkdir(parents=True, exist_ok=True)
    now = dict(had)
    for name, files in shipped.items():
        dest = mods / name
        if not dest.exists() and name in had:
            continue   # the player removed it
        known = {f: list(d) for f, d in OLD_BUNDLED.get(name, {}).items()}
        for f, d in had.get(name, {}).items():
            known.setdefault(f, []).append(d)
        digests = {f: mod_digest(p) for f, p in files.items()}
        there = {f: mod_digest(dest / f) for f in {*known, *files} if (dest / f).is_file()}
        if any(d != digests.get(f) and d not in known.get(f, []) for f, d in there.items()):
            print(f"mods: {name} was edited, so it stays as it is (this version's: {source / name})")
            continue
        for f, p in files.items():
            if there.get(f) == digests[f]:
                continue
            to = dest / f
            to.parent.mkdir(parents=True, exist_ok=True)
            if f == "mod.json" and f in there:
                text = keep_choices(p.read_text(encoding="utf-8"), json.loads(to.read_text(encoding="utf-8")))
                to.write_text(text, encoding="utf-8", newline="\n")
            else:
                shutil.copy2(p, to)
        for f in there.keys() - files.keys():
            (dest / f).unlink()
        now[name] = digests
    # the numbers this version gives named events, flags and messages, where the player's own mods leave them free
    ours, theirs = source / "allocations.json", mods / "allocations.json"
    if ours.is_file():
        book = json.loads(theirs.read_text()) if theirs.is_file() else {}
        merged = {k: dict(v) for k, v in book.items()}
        for kind, numbers in json.loads(ours.read_text()).items():
            into = merged.setdefault(kind, {})
            for name, number in numbers.items():
                if name not in into and number not in into.values():
                    into[name] = number
        if merged != book:
            theirs.write_text(json.dumps(merged, indent=1, sort_keys=True) + "\n")
    if now != had:
        record.write_text(json.dumps(now, indent=1, sort_keys=True) + "\n")


def write_config(game_folder):
    text = BASE_CONFIG.read_text()
    if on_steam_deck():
        for pattern, line in DECK_SETTINGS:
            text, n = re.subn(pattern, line, text, count=1, flags=re.M)
            if n != 1:
                raise Failed(f"{BASE_CONFIG.name} has no line matching {pattern}")
    new, n = re.subn(r'(?m)^input_game_dir = .*$',
                     f'input_game_dir = "{game_folder.resolve().as_posix()}"   # set by tools/setup.py', text)
    if n != 1:
        raise Failed(f"{BASE_CONFIG.name} has no input_game_dir line")
    if WORK != ROOT:   # the config is in the work folder: point it at the mod builder here, and mods there
        mods = WORK / "mods"
        # the bundled mods (all switched off to begin with); examples stay in modding/examples
        update_bundled_mods(ROOT / "modding/mods", mods, WORK / "bundled-mods.json")
        for key, value in (("builder", ROOT / "modding/apmod.py"), ("folder", mods)):
            new, n = re.subn(rf'(?m)^{key} = "[^"]*"', f'{key} = "{value.as_posix()}"', new)
            if n != 1:
                raise Failed(f"{BASE_CONFIG.name} has no {key} line in [mods]")
    if not GAME_CONFIG.exists() or GAME_CONFIG.read_text() != new:
        GAME_CONFIG.write_text(new)


def translate(recompiler, kit_mode):
    """The recompiler writes into a staging folder; only files whose contents changed are copied over
    to out-nwii/, so unchanged files keep their times and aren't compiled again (like tools/regen.sh,
    without needing sh or rsync)."""
    text = GAME_CONFIG.read_text()
    text = re.sub(r'(?m)^output_dir = .*$', f'output_dir = "{STAGING.as_posix()}"', text)
    if kit_mode:   # the kit already holds the runtime: it is copied from an empty folder instead
        empty = LOGS / "empty-runtime"
        empty.mkdir(parents=True, exist_ok=True)
        text = re.sub(r'(?m)^runtime_source_dir = .*$', f'runtime_source_dir = "{empty.as_posix()}"', text)
    # the mods' patch (code changes are translated in): from the config's folder; none until mods are built
    m = re.search(r'(?m)^code_patches = "([^"]*)"', text)
    if m and m.group(1):
        xml = Path(m.group(1)).expanduser()
        xml = xml if xml.is_absolute() else WORK / xml
        text = text.replace(m.group(0), f'code_patches = "{xml.as_posix() if xml.is_file() else ""}"')
    tmp = LOGS / "translate-config.toml"
    tmp.parent.mkdir(parents=True, exist_ok=True)
    tmp.write_text(text)
    STAGING.mkdir(exist_ok=True)
    run([recompiler, tmp], LOGS / "setup-translate.log")
    changed = 0
    for src in STAGING.rglob("*"):
        rel = src.relative_to(STAGING)
        if not src.is_file() or rel.parts[0].startswith("build"):
            continue
        dest = OUT / rel
        if dest.is_file() and dest.stat().st_size == src.stat().st_size and filecmp.cmp(src, dest, shallow=False):
            continue
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dest)
        changed += 1
    return changed


# ---- building with the kit

built = [False]   # whether this run compiled or linked anything
RETRY_WAITS = (2, 5, 15)   # seconds before each new try of a step another program got in the way of


def held(error):
    """Whether a compiler's message says that a file was in use or refused, not that the code is wrong."""
    return re.search(r"permission ?denied|access ?(is )?denied|being used by another process|sharing violation"
                     r"|unable to open|WinError (5|32)\b", error, re.I) is not None


def kit_build(zig, kit, jobs, progress):
    """Compiles the translated files with Zig against the kit, then links them with it."""
    k = json.loads((kit / "kit.json").read_text())
    if k.get("format") != 1:
        raise Failed(f"{kit / 'kit.json'} is of another format: update the port")
    includes = [x for kind, rel in k["includes"] for x in (kind, str(kit / rel))]
    # (the kit says what it was built for: a Windows kit, tools/build-win.sh, says x86_64-windows-gnu)
    target = ["-target", k["target"]] if k.get("target") else KIT_TARGET
    windows = "windows" in target[1]
    flags = [*target, *k["cxx_flags"], *k["defines"], *includes]
    if k.get("profile"):   # profile-guided optimisation: the counts of training runs (tools/kit/pgo-train.sh)
        flags += [f"-fprofile-instr-use={kit / k['profile']}", "-Wno-profile-instr-unprofiled",
                  "-Wno-profile-instr-out-of-date"]
    build = OUT / "build-kit"
    objs = build / "obj"
    objs.mkdir(parents=True, exist_ok=True)
    # a change of compiler flags or kit recompiles everything
    stamp = build / "flags.json"
    # (not their paths: a mounted AppImage is somewhere else each time it runs)
    zstat = zig.stat()
    signature = json.dumps({"zig": [zstat.st_size, zstat.st_mtime_ns],
                            "flags": [f.replace(str(kit), "<kit>") for f in flags],
                            "kit": (kit / "kit.json").stat().st_mtime_ns}, sort_keys=True)
    if not stamp.is_file() or stamp.read_text() != signature:
        for o in objs.glob("*.o"):
            o.unlink()
    sources = sorted(OUT.glob("output_*.cpp"), key=lambda p: int(p.stem.split("_")[1])) + [OUT / "main_output.cpp"]
    missing = [s for s in sources if not s.is_file()]
    if missing:
        raise Failed(f"{missing[0]} is missing: the translation didn't finish")
    todo = [s for s in sources
            if not (objs / (s.stem + ".o")).is_file() or (objs / (s.stem + ".o")).stat().st_mtime < s.stat().st_mtime]
    done, failures, retried = [0], [], []

    def compile_one(src):
        obj = objs / (src.stem + ".o")
        # (tried again after a failure: on Windows a virus scanner can hold one of the compiler's
        # freshly unpacked files for a moment, and every compile that wanted it then is refused)
        for wait in (*RETRY_WAITS, None):
            error = ""
            try:
                r = subprocess.run([str(zig), "c++", *flags, "-c", str(src), "-o", str(obj) + ".tmp"],
                                   capture_output=True, text=True, errors="replace")
                if r.returncode == 0:
                    os.replace(str(obj) + ".tmp", obj)
                    break
                error = r.stderr
            except OSError as e:   # (the compiler itself, or the finished file, held the same way)
                error = str(e)
            if wait is None or not held(error):
                failures.append((src.name, error))
                break
            retried.append((src.name, error))
            time.sleep(wait)
        with progress.lock:
            done[0] += 1
            n = done[0]
        progress.say(n / max(1, len(todo)), f"Building the game ({n} of {len(todo)} files)")

    if todo:
        built[0] = True
        with ThreadPoolExecutor(max(1, jobs)) as pool:
            list(pool.map(compile_one, todo))
    if failures or retried:
        log = LOGS / "setup-build.log"
        log.parent.mkdir(parents=True, exist_ok=True)
        log.write_text("".join(f"== {name}\n{err}\n" for name, err in failures)
                       + "".join(f"== {name} (tried again)\n{err}\n" for name, err in retried), encoding="utf-8")
    if failures:
        # (the first line that says "error": the end of the output is often only a pointer to a column)
        lines = failures[0][1].strip().splitlines()
        why = next((x for x in lines if "error:" in x), lines[-1] if lines else "no message")
        if held(failures[0][1]):
            why += ("\n\nAnother program, often a virus scanner, kept a file in use. Running the setup again "
                    "usually works: it goes on from here.")
        raise Failed(f"{len(failures)} of {len(todo)} files didn't compile. The first was {failures[0][0]}:\n{why}"
                     f"\n\nAll the messages are in {log}")
    stamp.write_text(signature)
    program = build / ("AnimalParade.exe" if windows else "AnimalParade")
    kit_objs = sorted([*(kit / "obj").glob("*.o"), *(kit / "obj").glob("*.obj"),
                       *(kit / "obj").glob("*.res")])   # (main, divti3; Windows: the manifest)
    inputs = [*kit_objs, *[objs / (s.stem + ".o") for s in sources]]
    libs = [kit / lib for lib in k["libs"]]
    if todo or not program.is_file() or any(p.stat().st_mtime > program.stat().st_mtime for p in inputs + libs):
        built[0] = True
        progress.say(1, "Linking the game")
        # (the .tmp name: Windows wants a program to end in .exe, so the name goes last there)
        tmp = program.with_name("new-" + program.name) if windows else Path(str(program) + ".tmp")
        for wait in (*RETRY_WAITS, None):   # (as above)
            try:
                run([zig, "c++", *target, *inputs, *libs, *k["link_options"], "-o", str(tmp)],
                    LOGS / "setup-link.log")
                os.replace(tmp, program)
                break
            except (Failed, OSError) as e:
                if wait is None or not held(str(e)):
                    raise
                time.sleep(wait)
    return program


# ---- building from source (CMake)

def cmake_progress(progress, text):
    def line(s):
        m = re.match(r"\[\s*(\d+)%\]", s)
        if m:
            progress.say(int(m.group(1)) / 100, text)
    return line


def cmake_build(jobs, progress):
    if not (OUT / "build/CMakeCache.txt").exists():
        run(["cmake", "-S", OUT, "-B", OUT / "build", "-DCMAKE_BUILD_TYPE=Release"], LOGS / "setup-configure.log")
    progress.begin("build", "Building the game")
    run(["cmake", "--build", OUT / "build", "-j", str(jobs)], LOGS / "setup-build.log",
        on_line=cmake_progress(progress, "Building the game"))
    return OUT / f"build/AnimalParade{EXE}"


def write_play_script(game_folder, program):
    if WINDOWS:   # play.cmd: the same, for Windows (the launcher starts the game itself)
        play = WORK / "play.cmd"
        rel = program.relative_to(WORK)
        play.write_text("@echo off\r\nrem Starts Animal Parade Remarched (written by tools/setup.py)\r\n"
                        f'cd /d "%~dp0" && "{rel}" "{game_folder.resolve()}" game-config.toml %*\r\n')
        return play
    play = WORK / "play.sh"
    rel = program.relative_to(WORK).as_posix()
    # (on a Steam Deck, the camera's view at 2x is off unless the menu's Photos checkbox turns it on)
    deck = 'export NWII_CAMBOOST="${NWII_CAMBOOST:-0}"   # Steam Deck\n' if on_steam_deck() else ""
    play.write_text("#!/bin/sh\n# Starts Animal Parade Remarched (written by tools/setup.py)\n" + deck +
                    f'cd "$(dirname "$0")" && exec ./{rel} "{game_folder.resolve().as_posix()}" '
                    'game-config.toml "$@"\n')
    play.chmod(0o755)
    return play


def write_settings():
    """RecompLauncher shows the game's settings on its page, from the game's settings.toml: the first one
    is made here, with what this computer's config starts with (a Steam Deck's differs from a PC's)."""
    data = os.environ.get("RECOMPLAUNCHER_DATA")
    if not data or (Path(data) / "nwii-animal-parade/settings.toml").exists():
        return
    import tomllib
    g = tomllib.loads(GAME_CONFIG.read_text(encoding="utf-8")).get("graphics", {})
    smooth = g.get("frame_interpolation", False)
    smooth = smooth if isinstance(smooth, str) else "auto" if smooth else "off"
    yes = {True: "true", False: "false"}
    path = Path(data) / "nwii-animal-parade/settings.toml"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("# Animal Parade (native port): settings changed in the game, read on top of config.toml\n[graphics]\n"
                    f"frame_interpolation = \"{smooth}\"\nfullscreen = {yes[bool(g.get('fullscreen', False))]}\n"
                    f"internal_resolution = {int(g.get('internal_resolution', 1))}\nmsaa = 0\n"
                    f"smoothing_method = \"{g.get('smoothing_method', 'game')}\"\n"
                    f"widescreen = {yes[bool(g.get('widescreen', False))]}\n", encoding="utf-8")


def moved(dest):
    """The work folder was moved (RecompLauncher can move a game to another drive): the config and the play
    script hold full paths, so they are written again. Nothing is built."""
    folder = find_game_folder(dest) or last_game_folder()
    program = OUT / f"build-kit/AnimalParade{EXE}"
    if folder is None or not program.is_file():
        return 1
    write_config(folder)
    write_play_script(folder, program)
    (WORK / "built-at").write_text(str(WORK), encoding="utf-8")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("game", type=Path, nargs="?")
    ap.add_argument("--game", type=Path, dest="game_opt", help="the same as GAME (for launchers)")
    ap.add_argument("--work", type=Path, default=ROOT)
    ap.add_argument("--dest", type=Path)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--kit", type=Path, default=ROOT / "kit")
    ap.add_argument("--zig", type=Path, default=ROOT / f"zig/zig{EXE}")
    ap.add_argument("--recompiler", type=Path)
    ap.add_argument("--cmake", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--launcher", action="store_true")
    ap.add_argument("--moved", action="store_true", help="the work folder was moved: only write its paths again")
    args = ap.parse_args()
    set_work(args.work.expanduser().resolve())
    WORK.mkdir(parents=True, exist_ok=True)
    if args.dest is None:
        args.dest = WORK / "game"
    if args.moved:
        return moved(args.dest)
    if os.environ.get("RECOMPLAUNCHER_DATA"):   # (everything stays in the folder it gives: Zig's cache too)
        os.environ.setdefault("ZIG_GLOBAL_CACHE_DIR", str(Path(os.environ["RECOMPLAUNCHER_DATA"]) / "cache/zig"))
    progress = Progress(args.launcher)
    kit, zig = args.kit.expanduser().resolve(), args.zig.expanduser().resolve()
    kit_mode = not args.cmake and (kit / "kit.json").is_file() and zig.is_file()
    prebuilt = ROOT / f"bin/nwiirecomp{EXE}"
    recompiler = (args.recompiler.expanduser().resolve() if args.recompiler
                  else prebuilt if prebuilt.is_file() else ROOT / f"NWiiRecomp/build/nWiiRecomp/nwiirecomp{EXE}")
    try:
        # 1. the copy
        progress.begin("check", "Checking your copy of the game")
        given = args.game or args.game_opt
        if given is None:   # a rerun (e.g. a launcher after an update): the copy used before
            given = args.dest if find_game_folder(args.dest) else last_game_folder()
            if given is None:
                raise WrongInput("no copy of the game given, and none was used before: give your disc "
                                 "image or extracted folder")
        game = given.expanduser().resolve()
        if not game.exists():
            raise WrongInput(f"{game} doesn't exist")
        folder = find_game_folder(game) if game.is_dir() else None
        wit = None
        if folder is None:
            if game.is_dir():
                raise WrongInput(f"{game} holds neither files/ and sys/ nor DATA/: pick the disc image or "
                                 "the extracted folder")
            if game.suffix.lower() not in IMAGE_TYPES:
                raise WrongInput(f"{game.name} isn't a disc image this setup can read "
                                 f"({', '.join(sorted(IMAGE_TYPES))}); RVZ images can be converted to ISO with Dolphin")
            wit = find_wit()
            gid = image_id(game, wit)
            if gid != GAME_ID:
                raise WrongInput(f"this is another game or version ({gid or 'unreadable'}): the port needs the "
                                 f"USA disc of Harvest Moon: Animal Parade ({GAME_ID})")
            progress.note(f"disc image {game.name}: {gid}")
        else:
            check_folder(folder)
            progress.note(f"extracted copy in {folder}: {GAME_ID}, main.dol matches")
        progress.note("building with the prebuilt kit and Zig" if kit_mode else "building from source with CMake")
        if not kit_mode or not recompiler.is_file():
            for prog, why in (("cmake", "to build"), ("git", "to fetch libraries the build uses")):
                need(prog, why)
            if not (shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")):
                raise Failed("a C++ compiler is needed to build (g++ or clang++). Install one and run the setup "
                             "again.")
        if args.check:
            print("The copy is fine." + (" It would be extracted to " + str(args.dest) if folder is None else ""))
            return 0

        # (the launcher programs write built-from when all is done: until then the game counts as not built)
        (WORK / "built-from").unlink(missing_ok=True)

        # 2. extract an image
        progress.begin("extract", "Extracting the game" if folder is None else "Using the extracted copy")
        if folder is None:
            existing = find_game_folder(args.dest)
            if existing:
                try:
                    check_folder(existing)
                    folder = existing
                    progress.note(f"already extracted in {existing}")
                except WrongInput:
                    pass
            if folder is None:
                folder = extract(game, args.dest.resolve(), wit, progress)
                check_folder(folder)
        progress.say(1, "Game files ready")

        # 3. the recompiler
        progress.begin("recompiler", "Preparing the recompiler")
        if not recompiler.is_file():
            run(["cmake", "-S", "NWiiRecomp", "-B", "NWiiRecomp/build", "-DCMAKE_BUILD_TYPE=Release"],
                LOGS / "setup-recompiler-configure.log")
            run(["cmake", "--build", "NWiiRecomp/build", "--target", "nwiirecomp", "-j", str(args.jobs)],
                LOGS / "setup-recompiler-build.log", on_line=cmake_progress(progress, "Building the recompiler"))
        progress.say(1, "Recompiler ready")

        # 4. translate
        progress.begin("translate", "Translating the game's code")
        write_config(folder)
        had_program = (OUT / f"build-kit/AnimalParade{EXE}").is_file() if kit_mode else (OUT / f"build/AnimalParade{EXE}").is_file()
        changed = translate(recompiler, kit_mode)
        progress.note(f"{changed} generated file(s) changed")
        progress.say(1, "Translated")

        # 5. build
        if kit_mode:
            progress.begin("build", "Building the game")
            program = kit_build(zig, kit, args.jobs, progress)
        else:
            progress.begin("configure", "Preparing the build (the first time, libraries are downloaded)")
            program = cmake_build(args.jobs, progress)
        if not program.is_file():
            raise Failed(f"the build finished but {program} is missing")
        write_play_script(folder, program)
        write_settings()
        (WORK / "built-at").write_text(str(WORK), encoding="utf-8")
        progress.say(1, "Already built" if had_program and not changed and not built[0] else "Done")
        if not args.launcher:
            print(f"\nAll set. To play, run {os.environ.get('APR_PLAY_HINT') or WORK / ('play.cmd' if WINDOWS else 'play.sh')}")
        return 0
    except WrongInput as e:
        if args.launcher:
            print(f"wrong-input game {e}", flush=True)
        else:
            print(f"\nThis copy can't be used: {e}.", file=sys.stderr)
        return 2
    except Failed as e:
        if args.launcher:   # a launcher shows the last lines printed: the details, then the reason last
            lines = str(e).splitlines()
            print("\n".join(lines[1:] + [f"Setup stopped: {lines[0] if lines else 'unknown error'}"]), flush=True)
        else:
            print(f"\nSetup stopped: {e}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nSetup interrupted; run it again to continue.", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
