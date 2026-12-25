"""Where things are: the extracted disc, the mods folder, the builder and the game.

Read from the native port's config.toml ([mods] and the disc folder) when it can be found, then
from the GUI's own settings (~/.config/nwii-animal-parade/modding-gui.json), which the Settings
dialog writes. Nothing here is required: every path can be chosen in the GUI.

The standalone Mod Manager (a file named "standalone" beside apmod.py, or APMOD_STANDALONE=1) is for
Dolphin and knows nothing of the port: its settings, mods folder and unpacked disc are in data_folder().
"""

import json
import os
from dataclasses import dataclass, asdict, field
from pathlib import Path

try:
    import tomllib
except ImportError:  # Python < 3.11
    tomllib = None

HERE = Path(__file__).resolve().parent.parent          # the Animal Parade Modding folder
SETTINGS = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config")) / "nwii-animal-parade" / "modding-gui.json"
STANDALONE = (HERE / "standalone").is_file() or os.environ.get("APMOD_STANDALONE") == "1"
PORT_SETTINGS = SETTINGS.parent / "settings.toml"      # the game's own settings (a chosen mods folder)


def data_folder():
    """The standalone Mod Manager's own folder (APMOD_HOME: another)."""
    if os.environ.get("APMOD_HOME"):
        return Path(os.environ["APMOD_HOME"])
    if os.name == "nt":
        return Path(os.environ.get("LOCALAPPDATA", Path.home() / "AppData/Local")) / "Animal Parade Mod Manager"
    return Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share") / "animal-parade-mod-manager"


if STANDALONE:
    SETTINGS = data_folder() / "settings.json"


def _home(p, base=None):
    """p with ~ expanded; a relative p is taken from base (the config's folder, as the game does)."""
    if not p:
        return ""
    p = Path(p).expanduser()
    return str(base / p if base is not None and not p.is_absolute() else p)


@dataclass
class Env:
    game_files: str = ""     # the extracted disc's files/ folder (holds param_la/)
    mods: str = ""           # the mods folder
    builder: str = ""        # apmod.py
    dolphin: str = ""        # the folder above Load/Riivolution (where build writes the patch)
    game_binary: str = ""    # the port's executable (optional: "Play" button)
    game_config: str = ""    # the port's config.toml
    dolphin_program: str = ""   # Dolphin itself, and the player's disc image (standalone)
    disc_image: str = ""
    recent: list = field(default_factory=list)

    def save(self):
        """Keeps only what differs from what's found automatically, so a later change to the
        port's config (or the game's Mods tab) still shows through."""
        auto = asdict(load(saved=False))
        mine = {k: v for k, v in asdict(self).items() if v and v != auto.get(k)}
        SETTINGS.parent.mkdir(parents=True, exist_ok=True)
        SETTINGS.write_text(json.dumps(mine, indent=1) + "\n", encoding="utf-8")

    def problems(self):
        out = []
        if not (Path(self.game_files) / "param_la").is_dir():
            out.append("The game files folder isn't set (the extracted disc's files/ folder, holding param_la/).")
        if not Path(self.mods).is_dir():
            out.append("The mods folder doesn't exist.")
        if not Path(self.builder).is_file():
            out.append("apmod.py wasn't found.")
        return out


def _port_config():
    """The port's config.toml: the one NWII_GAME_CONFIG names (the release's launcher sets it), else the
    one tools/setup.py wrote beside this folder (game-config.toml), else the port's own."""
    named = os.environ.get("NWII_GAME_CONFIG")
    for p in ([Path(named)] if named else []) + [
              HERE.parent / "game-config.toml", HERE.parent / "animal-parade-config.toml",
              HERE.parent / "recomp-tools" / "animal-parade-config.toml",
              HERE.parent / "animal-parade-deck" / "config.toml"]:
        if p.is_file() and tomllib:
            try:
                return p, tomllib.loads(p.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                pass
    return None, {}


def _load_standalone(saved):
    from . import dolphin
    env = Env(builder=str(HERE / "apmod.py"), mods=str(data_folder() / "mods"))
    if saved and SETTINGS.is_file():
        try:
            for k, v in json.loads(SETTINGS.read_text(encoding="utf-8")).items():
                if hasattr(env, k) and k != "builder" and v:
                    setattr(env, k, v)
        except (OSError, ValueError, AttributeError):
            pass
    if saved and not env.dolphin_program:
        env.dolphin_program = next(iter(dolphin.find_programs()), "")
    if saved and not env.dolphin:
        env.dolphin = str(dolphin.user_folder(env.dolphin_program))
    return env


def load(saved=True):
    if STANDALONE:
        return _load_standalone(saved)
    env = Env()
    cfg_path, cfg = _port_config()
    if cfg_path:
        env.game_config = str(cfg_path)
        base = cfg_path.resolve().parent
        mods = cfg.get("mods", {})
        env.mods = _home(mods.get("folder", ""), base)
        env.builder = _home(mods.get("builder", ""), base)
        xml = _home(mods.get("riivolution", ""), base)
        if xml:   # <dolphin>/Load/Riivolution/riivolution/apmod.xml
            env.dolphin = str(Path(xml).parent.parent.parent.parent)
        disc = cfg.get("input_game_dir", "")
        if disc:
            env.game_files = str(Path(disc) / "files")
        out = _home(cfg.get("output_dir", ""), base)
        for build in ("build-kit", "build"):
            if out and (Path(out) / build / "AnimalParade").is_file():
                env.game_binary = str(Path(out) / build / "AnimalParade")
                break
    # the game's Mods tab can pick another mods folder; follow it
    if PORT_SETTINGS.is_file() and tomllib:
        try:
            folder = tomllib.loads(PORT_SETTINGS.read_text(encoding="utf-8")).get("mods", {}).get("folder")
            if folder:
                env.mods = _home(folder)
        except (OSError, ValueError):
            pass
    defaults = {"builder": str(HERE / "apmod.py"), "mods": str(HERE / "mods"),
                "dolphin": str(Path.home() / ".local/share/dolphin-emu"),
                "game_files": str(HERE.parent / "Animal Parade Files" / "DATA" / "files")}
    for k, v in defaults.items():
        if not getattr(env, k):
            setattr(env, k, v)
    if saved and SETTINGS.is_file():
        try:
            saved = json.loads(SETTINGS.read_text(encoding="utf-8"))
            for k, v in saved.items():
                if hasattr(env, k) and v:
                    setattr(env, k, v)
        except (OSError, ValueError):
            pass
    return env
