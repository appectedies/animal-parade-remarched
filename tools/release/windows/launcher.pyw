"""Animal Parade Remarched (unofficial native port of Harvest Moon: Animal Parade) for Windows: what
"Animal Parade Remarched.exe" starts (with the release's own python/pythonw.exe). The same steps as the
Linux launcher (tools/release/animal-parade-remarched), with Windows' own dialogs (tkinter):

    Animal Parade Remarched.exe                        plays (the first time: asks for your copy of
                                                       the game and builds it)
    Animal Parade Remarched.exe --setup DISC_IMAGE     builds the game from your copy
    Animal Parade Remarched.exe --mods                 the Mod Manager (needs PySide6)

--work=DIR (first) chooses where the built game, its config, logs and mods go. Without it: this
folder, unless it can't be written to (Program Files), then %LOCALAPPDATA%\\Animal Parade Remarched.

Everything it uses comes with this folder: Python with numpy and Pillow (python/), the prebuilt
runtime (kit/), the Zig compiler (zig/), the recompiler and wit (bin/).
"""
import os
import re
import subprocess
import sys
import threading
import time
from pathlib import Path

# the release's folder: the first one up holding tools/setup.py (a release: tools/launcher.pyw)
HERE = next(p for p in Path(__file__).resolve().parents if (p / "tools/setup.py").is_file())
NAME = "Animal Parade Remarched"
PYTHON = HERE / "python/python.exe"
NO_WINDOW = 0x08000000   # CREATE_NO_WINDOW: the console programs run (setup, Zig) show no console


def writable(folder):
    try:
        probe = folder / ".write-test"
        probe.write_text("")
        probe.unlink()
        return True
    except OSError:
        return False


def pick_work(args):
    if args and args[0].startswith("--work="):
        return Path(args.pop(0)[len("--work="):]).expanduser(), args
    if writable(HERE):
        return HERE, args
    base = Path(os.environ.get("LOCALAPPDATA") or Path.home() / "AppData/Local")
    return base / NAME, args


WORK, ARGS = pick_work(sys.argv[1:])
WORK.mkdir(parents=True, exist_ok=True)
LOGS = WORK / "logs"
os.environ["APR_PLAY_HINT"] = str(HERE / f"{NAME}.exe")
# (the log tells every 5 s how the 60 or 120 pictures a second are doing: for finding what's slow)
os.environ.setdefault("NWII_SMOOTHLOG", "1")
os.environ["NWII_PYTHON"] = str(PYTHON if PYTHON.is_file() else Path(sys.executable).with_name("python.exe"))

# a short trace of each start, in one fixed place (whatever folder was chosen)
# (RecompLauncher keeps everything a game writes in the folder it gives)
if os.environ.get("RECOMPLAUNCHER_DATA"):
    TRACE = Path(os.environ["RECOMPLAUNCHER_DATA"]) / "logs/launcher.log"
    TRACE.parent.mkdir(parents=True, exist_ok=True)
else:
    TRACE = Path(os.environ.get("LOCALAPPDATA") or Path.home()) / "animal-parade-remarched-launcher.log"


def note(text):
    try:
        if TRACE.is_file() and TRACE.stat().st_size > 200000:
            TRACE.replace(TRACE.with_suffix(".log.old"))
        with open(TRACE, "a", encoding="utf-8") as f:
            f.write(time.strftime("%Y-%m-%d %H:%M:%S ") + text + "\n")
    except OSError:
        pass


note(f"start ({' '.join(sys.argv[1:])}): folder {HERE}, work {WORK}")

# ---- dialogs (tkinter; one hidden root window)
_root = None


def root():
    global _root
    if _root is None:
        import tkinter
        _root = tkinter.Tk()
        _root.withdraw()
        _root.title(NAME)
    return _root


def say(text, error=False):
    from tkinter import messagebox
    (messagebox.showerror if error else messagebox.showinfo)(NAME, text, parent=root())


def python_cmd():
    return [os.environ["NWII_PYTHON"]]


def run_quiet(cmd, **kw):
    return subprocess.run(cmd, creationflags=NO_WINDOW, **kw)


# ---- which release the game was built with: a newer one builds it again
def release_id():
    parts = []
    for rel in ("kit/kit.json", "bin/nwiirecomp.exe", "tools/setup.py"):
        try:
            st = (HERE / rel).stat()
            parts.append(f"{st.st_size} {int(st.st_mtime)}")
        except OSError:
            parts.append("-")
    return " ".join(parts)


def mark_built():
    (WORK / "built-from").write_text(release_id())


def built_from():
    try:
        return (WORK / "built-from").read_text()
    except OSError:
        return ""


def program():
    exe = WORK / "out-nwii/build-kit/AnimalParade.exe"
    return exe if exe.is_file() and (WORK / "play.cmd").is_file() else None


def game_folder():
    """The extracted copy play.cmd starts the game with."""
    m = re.search(r'" "([^"]+)" game-config\.toml', (WORK / "play.cmd").read_text())
    return m.group(1) if m else ""


def game_cmd(extra=()):
    return [str(program()), game_folder(), "game-config.toml", *extra]


# ---- the first start: ask for the disc
def pick_game():
    from tkinter import filedialog, messagebox
    if not messagebox.askokcancel(NAME, "Pick your copy of Harvest Moon: Animal Parade (USA): a disc image "
                                  "(ISO, WBFS, ...). The game is built from it on this computer; it takes a "
                                  "few minutes.", parent=root()):
        sys.exit(0)
    game = filedialog.askopenfilename(parent=root(), title=f"{NAME}: your game copy", initialdir=str(Path.home()),
                                      filetypes=[("Wii disc images", "*.iso *.wbfs *.ciso *.wia *.wdf *.gcz *.wbi"),
                                                 ("All files", "*.*")])
    if not game:
        sys.exit(0)
    return game


# ---- a window with a progress bar while a command runs; its lines go to log, parse(line) turns
# a line into (fraction 0-1, text) or None. Returns the exit status.
def with_progress(title, cmd, log, parse, env=None, busy=False):
    """busy: there is no telling how far it is: the bar only moves."""
    import tkinter
    from tkinter import ttk
    LOGS.mkdir(parents=True, exist_ok=True)
    win = tkinter.Toplevel(root())
    win.title(NAME)
    win.resizable(False, False)
    label = tkinter.Label(win, text=title, width=60, anchor="w", padx=12, pady=10)
    label.pack(fill="x")
    bar = ttk.Progressbar(win, length=420, maximum=1000, mode="indeterminate" if busy else "determinate")
    if busy:
        bar.start(15)
    bar.pack(padx=12, pady=(0, 14))
    win.protocol("WM_DELETE_WINDOW", lambda: None)   # (closing it doesn't stop the work)
    state = {"rc": None, "frac": 0.0, "text": title}

    def work():
        with open(log, "w", encoding="utf-8", errors="replace") as out:
            p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                 errors="replace", cwd=str(WORK), env=env, creationflags=NO_WINDOW)
            for line in p.stdout:
                out.write(line)
                r = parse(line)
                if r:
                    state["frac"], state["text"] = r
            state["rc"] = p.wait()

    threading.Thread(target=work, daemon=True).start()

    def tick():
        if not busy:
            bar["value"] = int(min(0.99, state["frac"]) * 1000)
        label["text"] = state["text"]
        if state["rc"] is None:
            win.after(150, tick)
        else:
            win.destroy()
    tick()
    win.wait_window()
    return state["rc"]


def setup_progress(line):
    m = re.match(r"progress ([0-9.]+) (.*)", line)
    return (float(m.group(1)), m.group(2).strip()) if m else None


def setup_gui(*extra):
    log = LOGS / "setup.log"
    rc = with_progress("Setting up", [*python_cmd(), str(HERE / "tools/setup.py"), "--launcher", f"--work={WORK}", *extra],
                       log, setup_progress)
    note(f"setup ended: status {rc}")
    if rc != 0:
        text = log.read_text(errors="replace") if log.is_file() else ""
        why = [l.split(" ", 2)[2] for l in text.splitlines() if l.startswith("wrong-input ")]
        why = why[-1] if why else "\n".join(text.strip().splitlines()[-3:])
        say(f"Setup didn't finish: {why}\n\nThe details are in {LOGS}.", error=True)
        sys.exit(1)
    mark_built()


# a short run of the game that only answers a question, behind a window (it can take half a minute
# the first time: with nothing on the screen the game seemed not to have started); returns its output
def check_run(title, env):
    log = LOGS / "check.log"
    with_progress(title, game_cmd(), log, lambda line: None, env=env, busy=True)
    return log.read_text(encoding="utf-8", errors="replace") if log.is_file() else ""


# one copy of the game at a time in this folder (two would write the same logs, and share the computer)
_lock = None


def only_one():
    global _lock
    import msvcrt
    try:
        _lock = open(WORK / "running.lock", "a+")
        _lock.seek(0)
        msvcrt.locking(_lock.fileno(), msvcrt.LK_NBLCK, 1)   # (Windows lets go of it when this ends)
    except OSError:
        note("already running: not started again")
        say("The game is already running, or still getting ready.")
        sys.exit(0)


# ---- the mods' code changes are translated into the game: when the built game's differ from the mods'
# (a mod with code changes was switched on or off), the game is translated and built again with them
def mods_check():
    env = dict(os.environ, NWII_HEADLESS="1", NWII_MODS_CHECK="1")
    out = check_run("Getting the game and its mods ready...", env)
    answers = re.findall(r"(?m)^\[Mods\] code patches: (\S+)", out)
    answer = answers[-1] if answers else ""
    note(f"the mods' code changes: {answer or 'no answer'}")
    if answer != "differ":
        return
    folder = WORK / "mods-build/Load/Riivolution/riivolution"
    tried = repr(sorted((f.name, f.stat().st_mtime) for f in folder.glob("*"))) if folder.is_dir() else ""
    stamp = LOGS / "code-patches-tried"
    if stamp.is_file() and stamp.read_text() == tried:
        return
    LOGS.mkdir(parents=True, exist_ok=True)
    stamp.write_text(tried)
    setup_gui()


# ---- HD textures from PNG packs are compressed once into a cache, behind a progress window
def precompress():
    env = dict(os.environ, NWII_HEADLESS="1", NWII_TEXCACHE_BUILD="count")
    out = check_run("Looking through the HD textures...", env)
    counts = re.findall(r"(?m)^\[HiresTex\] to compress: (\d+)", out)
    n = int(counts[-1]) if counts else 0
    if n <= 0:
        return
    note(f"compressing {n} HD textures")

    def parse(line):
        m = re.match(r"\[HiresTex\] (\d+) / (\d+)", line)
        if m:
            done, total = int(m.group(1)), max(1, int(m.group(2)))
            return done / total, f"Compressing the HD textures (once): {done} of {total}"
        return None
    with_progress(f"Compressing {n} HD textures (once)", game_cmd(), LOGS / "textures.log", parse,
                  env=dict(os.environ, NWII_HEADLESS="1", NWII_TEXCACHE_BUILD="1"))
    note("textures done")


def main():
    args = ARGS
    if args and args[0] == "--setup":
        # its lines are passed on to whoever started this (RecompLauncher reads them), in UTF-8; there is
        # nowhere to pass them when it was started by hand, so they go to the log as well
        LOGS.mkdir(parents=True, exist_ok=True)
        p = subprocess.Popen([*python_cmd(), str(HERE / "tools/setup.py"), f"--work={WORK}", *args[1:]],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                             env=dict(os.environ, PYTHONIOENCODING="utf-8"), creationflags=NO_WINDOW)
        out = getattr(sys.stdout, "buffer", None)
        with open(LOGS / "setup.log", "wb") as log:
            for line in p.stdout:
                log.write(line)
                if out:
                    try:
                        out.write(line)
                        out.flush()
                    except OSError:   # (nobody reads any more: the setup goes on)
                        out = None
        rc = p.wait()
        note(f"setup ended: status {rc}")
        if rc == 0:
            mark_built()
        return rc
    if args and args[0] == "--mods":
        # (the Mod Manager needs PySide6, which isn't bundled: the release's Python if it has it, else
        # a Python installed on this computer)
        gui = os.environ["NWII_PYTHON"]
        if run_quiet([gui, "-c", "import PySide6"], capture_output=True).returncode != 0:
            for other in ("pythonw", "python", "py"):
                if run_quiet([other, "-c", "import PySide6"], capture_output=True).returncode == 0:
                    gui = other
                    break
        env = dict(os.environ, NWII_GAME_CONFIG=str(WORK / "game-config.toml"))
        return subprocess.call([gui, str(HERE / "modding/apmod-gui.py"), *args[1:]], env=env,
                               creationflags=NO_WINDOW)

    only_one()
    if program() is None:
        note("not set up: asking for the disc")
        game = pick_game()
        note(f"setting up from {game}")
        setup_gui(f"--game={game}")
    elif built_from() != release_id():
        note(f"a new release (built from: {built_from()}; now: {release_id()}): building again")
        setup_gui()
    try:
        built_at = (WORK / "built-at").read_text(encoding="utf-8")
    except OSError:
        built_at = ""
    if built_at != str(WORK.resolve()):   # moved since: the config and play.cmd hold full paths
        note("in another place than before: writing the paths again")
        run_quiet([*python_cmd(), str(HERE / "tools/setup.py"), f"--work={WORK}", "--moved"])
    mods_check()
    precompress()
    # (the game's menu shows which release this is and, if the player agrees, looks for a newer one)
    version = HERE / "VERSION"
    if version.is_file():
        os.environ["NWII_VERSION"] = version.read_text().strip()
        if not os.environ.get("RECOMPLAUNCHER"):   # (RecompLauncher looks for newer releases itself)
            os.environ["NWII_UPDATE_REPO"] = "appectedies/animal-parade-remarched"
    note("playing")
    # the game's output goes to logs/last-run.log; if it stops with an error, a dialog shows the end of it
    LOGS.mkdir(parents=True, exist_ok=True)
    log = LOGS / "last-run.log"
    with open(log, "w", encoding="utf-8", errors="replace") as out:
        code = subprocess.call(game_cmd(args), cwd=str(WORK), stdout=out, stderr=subprocess.STDOUT)
    note(f"the game ended: exit code {code}")
    if code != 0:
        tail = "\n".join(log.read_text(errors="replace").splitlines()[-12:])
        say(f"The game stopped with an error (exit code {code}). The end of its log, {log}:\n\n{tail}", error=True)
    return code


if __name__ == "__main__":
    try:
        sys.exit(main())
    except SystemExit:
        raise
    except BaseException as e:   # (pythonw has no console: an error would otherwise vanish)
        import traceback
        note("launcher error: " + "".join(traceback.format_exception(e)))
        try:
            say(f"The launcher stopped with an error:\n\n{e}\n\nDetails: {TRACE}", error=True)
        except Exception:
            pass
        sys.exit(1)
