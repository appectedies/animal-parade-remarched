"""Reading and writing mod.json files.

A mod.json can hold many sections the GUI has no editor for (events, models, code...), so the
GUI always loads the whole document and writes every section back; editors only replace their own.
Switching a mod on or off, or changing its priority, edits that one value in place (as the game's
Mods tab does) so the rest of the file keeps its layout.
"""

import json
import re
import shutil
import tempfile
import zipfile
from datetime import datetime
from pathlib import Path, PurePosixPath


class Mod:
    def __init__(self, folder):
        self.folder = Path(folder)
        self.file = self.folder / "mod.json"
        self.error = ""
        self.doc = {}
        self.reload()

    def reload(self):
        self.error = ""
        try:
            self.doc = json.loads(self.file.read_text(encoding="utf-8"))
            if not isinstance(self.doc, dict):
                raise ValueError("the file isn't a JSON object")
        except (OSError, ValueError) as e:
            self.doc, self.error = {}, str(e)

    @property
    def name(self):
        return self.doc.get("name") or self.folder.name

    @property
    def enabled(self):
        return bool(self.doc.get("enabled", True))

    @property
    def priority(self):
        try:
            return int(self.doc.get("priority", 0))
        except (TypeError, ValueError):
            return 0

    def set_key(self, key, value):
        """Changes one top-level value in place (adds it after the opening brace if missing)."""
        text = self.file.read_text(encoding="utf-8")
        new = set_top_level(text, key, json.dumps(value, ensure_ascii=False))
        self.file.write_text(new, encoding="utf-8")
        self.doc[key] = value

    def save(self):
        self.file.write_text(dumps(self.doc) + "\n", encoding="utf-8")


def zip_mods(path):
    """The mods in a zip: {folder name: where it is in the zip ("" at the top)}."""
    out = {}
    with zipfile.ZipFile(path) as z:
        for name in z.namelist():
            p = PurePosixPath(name.replace("\\", "/"))
            if p.name != "mod.json" or p.is_absolute() or ".." in p.parts:
                continue
            inside = p.parent.as_posix() if p.parent.parts else ""
            folder = re.sub(r'[<>:"/\\|?*\x00-\x1f]', "-", p.parent.name or Path(path).stem).strip(" .") or "mod"
            if folder in out:
                raise ValueError(f"two mods in the zip are both in a folder named {folder}")
            out[folder] = inside
    if not out:
        raise ValueError("there is no mod.json in it, so it isn't a mod for this tool")
    return out


def install_zip(path, mods_folder):
    """Puts a zip's mods in the mods folder. One already there is moved to "<mods folder>-replaced"
    first, and the new one keeps its on/off switch and priority. Returns the folder names."""
    mods_folder = Path(mods_folder)
    mods_folder.mkdir(parents=True, exist_ok=True)
    found = zip_mods(path)
    with tempfile.TemporaryDirectory(dir=mods_folder.parent) as tmp, zipfile.ZipFile(path) as z:
        for folder, inside in found.items():
            for info in z.infolist():
                p = PurePosixPath(info.filename.replace("\\", "/"))
                if info.is_dir() or p.is_absolute() or ".." in p.parts or ":" in info.filename:
                    continue
                if inside and not p.is_relative_to(inside):
                    continue
                dst = Path(tmp) / folder / (p.relative_to(inside) if inside else p)
                dst.parent.mkdir(parents=True, exist_ok=True)
                with z.open(info) as src, open(dst, "wb") as out:
                    shutil.copyfileobj(src, out)
            new = Mod(Path(tmp) / folder)
            if new.error:
                raise ValueError(f"{folder}'s mod.json can't be read: {new.error}")
        for folder in found:
            dst = mods_folder / folder
            if dst.exists():
                old = Mod(dst)
                kept = mods_folder.with_name(mods_folder.name + "-replaced")
                kept.mkdir(exist_ok=True)
                shutil.move(dst, kept / f"{folder} {datetime.now():%Y-%m-%d %H%M%S}")
                if not old.error:
                    new = Mod(Path(tmp) / folder)
                    for key, value in (("enabled", old.enabled), ("priority", old.priority)):
                        new.set_key(key, value)
            shutil.move(Path(tmp) / folder, dst)
    return list(found)


def list_mods(folder):
    folder = Path(folder)
    if not folder.is_dir():
        return []
    mods = [Mod(d) for d in sorted(folder.iterdir()) if (d / "mod.json").is_file()]
    mods.sort(key=lambda m: m.priority)   # stable: folder order within a priority, as apmod.py builds
    return mods


def set_top_level(text, key, value_text):
    depth, in_str, i, first_brace = 0, False, 0, None
    quoted = json.dumps(key)
    while i < len(text):
        c = text[i]
        if in_str:
            if c == "\\":
                i += 1
            elif c == '"':
                in_str = False
        elif c in "{[":
            if depth == 0 and c == "{":
                first_brace = i
            depth += 1
        elif c in "}]":
            depth -= 1
        elif c == '"':
            if depth == 1 and text.startswith(quoted, i):
                m = re.compile(r'\s*:\s*').match(text, i + len(quoted))
                if m:
                    start = m.end()
                    end = _value_end(text, start)
                    return text[:start] + value_text + text[end:]
            in_str = True
        i += 1
    if first_brace is None:
        raise ValueError("not a JSON object")
    return text[:first_brace + 1] + f"\n {quoted}: {value_text}," + text[first_brace + 1:]


def _value_end(text, i):
    """End of the JSON value starting at i."""
    _, end = json.JSONDecoder().raw_decode(text, i)
    return end


def dumps(obj, indent=1, width=100):
    """JSON like apmod's own files (one-space indent), but short lists and objects stay on one line."""
    def fmt(o, level):
        flat = json.dumps(o, ensure_ascii=False)
        if not isinstance(o, (dict, list)) or len(flat) + level * indent <= width and "\n" not in flat:
            if isinstance(o, dict) and any(isinstance(v, (dict, list)) and v for v in o.values()) and len(o) > 2:
                pass   # objects of objects read better expanded
            else:
                return flat
        pad, inner = " " * (indent * level), " " * (indent * (level + 1))
        if isinstance(o, dict):
            if not o:
                return "{}"
            parts = [f"{inner}{json.dumps(k, ensure_ascii=False)}: {fmt(v, level + 1)}" for k, v in o.items()]
            return "{\n" + ",\n".join(parts) + "\n" + pad + "}"
        if not o:
            return "[]"
        return "[\n" + ",\n".join(inner + fmt(v, level + 1) for v in o) + "\n" + pad + "]"
    return fmt(obj, 0)


def new_mod(mods_folder, folder_name, name, description=""):
    folder = Path(mods_folder) / folder_name
    if folder.exists():
        raise FileExistsError(f"{folder} already exists")
    folder.mkdir(parents=True)
    m = Mod.__new__(Mod)
    m.folder, m.file, m.error = folder, folder / "mod.json", ""
    m.doc = {"name": name, "description": description, "enabled": True}
    m.save()
    return m
